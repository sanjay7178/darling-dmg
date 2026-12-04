/*
 * An APFS container must be reported as an APFS container — not as a damaged file.
 *
 * The images here are synthesised, so the test needs no mkapfs, no macOS and no
 * fixture in the repository: a protective MBR, one GPT entry carrying the APFS type
 * GUID, and the "NXSB" superblock magic where APFS puts it.
 */
#include "DiskImage.h"
#include "exceptions.h"
#include "gpt.h"
#include "be.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <stdlib.h>

static int g_failures = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
		g_failures++; \
	} \
} while (0)

static const size_t kSector = 512;
static const size_t kPartFirstLBA = 2048;
static const size_t kImageBytes = 2 * 1024 * 1024;

static void putNXSB(std::vector<uint8_t>& image, size_t at)
{
	memcpy(image.data() + at + 32, "NXSB", 4);
}

// A GPT disk whose first entry is typed `typeGUID`.
static std::vector<uint8_t> gptImage(const GPT_GUID& typeGUID, bool withContainer)
{
	std::vector<uint8_t> image(kImageBytes, 0);

	ProtectiveMBR mbr;
	memset(&mbr, 0, sizeof(mbr));
	mbr.partitions[0].type = MPT_GPT_FAKE_TYPE;
	mbr.signature = MBR_SIGNATURE;
	memcpy(image.data(), &mbr, sizeof(mbr));

	GPTPartition entry;
	memset(&entry, 0, sizeof(entry));
	entry.typeGUID = typeGUID;
	entry.firstLBA = kPartFirstLBA;
	entry.lastLBA = kPartFirstLBA + 64;
	const char name[] = "disk image";
	for (size_t i = 0; i < sizeof(name) - 1; i++)
		entry.name[i] = uint16_t(name[i]);
	memcpy(image.data() + 2 * kSector, &entry, sizeof(entry));

	if (withContainer)
		putNXSB(image, kPartFirstLBA * kSector);

	return image;
}

static GPT_GUID apfsTypeGUID()
{
	GPT_GUID guid;
	guid.data1 = 0x7C3457EF;
	guid.data2 = 0x0000;
	guid.data3 = 0x11AA;
	const uint8_t rest[8] = { 0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC };
	memcpy(guid.data4, rest, sizeof(rest));
	return guid;
}

static GPT_GUID unknownTypeGUID()
{
	GPT_GUID guid;
	guid.data1 = 0x12345678;
	guid.data2 = 0x9ABC;
	guid.data3 = 0xDEF0;
	memset(guid.data4, 0x42, sizeof(guid.data4));
	return guid;
}

// openDiskImage() takes a path, so the synthesised image goes through a temp file.
static std::string writeTemp(const std::vector<uint8_t>& bytes)
{
	char path[] = "/tmp/darling-dmg-apfs-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0)
	{
		perror("mkstemp");
		exit(2);
	}
	if (write(fd, bytes.data(), bytes.size()) != ssize_t(bytes.size()))
	{
		perror("write");
		exit(2);
	}
	close(fd);
	return path;
}

struct Outcome
{
	bool threw = false;
	std::string message;
};

static Outcome openImage(const std::vector<uint8_t>& bytes)
{
	std::string path = writeTemp(bytes);
	Outcome outcome;
	try
	{
		DiskImage image;
		openDiskImage(path.c_str(), image);
	}
	catch (const std::exception& e)
	{
		outcome.threw = true;
		outcome.message = e.what();
	}
	unlink(path.c_str());
	return outcome;
}

static bool contains(const std::string& haystack, const char* needle)
{
	return haystack.find(needle) != std::string::npos;
}

// A GPT entry typed APFS is an APFS container, whatever its contents look like.
static void testGPTTypedAPFS()
{
	Outcome outcome = openImage(gptImage(apfsTypeGUID(), true));
	CHECK(outcome.threw);
#ifdef WITH_APFS
	// A build that reads APFS gets a real (invalid) container back from libfsapfs instead of
	// refusing it: the image is still not reported as damage or as "no partition".
	CHECK(!contains(outcome.message, "No suitable partition found"));
	CHECK(!contains(outcome.message, "corrupt"));
#else
	CHECK(contains(outcome.message, "APFS volumes are not supported"));
	CHECK(contains(outcome.message, "disk image"));
	// The old wording sent people looking for a broken download.
	CHECK(!contains(outcome.message, "No suitable partition found"));
	CHECK(!contains(outcome.message, "corrupt"));
#endif
}

// A raw APFS image has no partition map at all: the superblock is the only evidence.
static void testBareAPFSContainer()
{
	std::vector<uint8_t> image(kImageBytes, 0);
	putNXSB(image, 0);

	Outcome outcome = openImage(image);
	CHECK(outcome.threw);
#ifdef WITH_APFS
	CHECK(!contains(outcome.message, "Unsupported file format"));
#else
	CHECK(contains(outcome.message, "APFS volumes are not supported"));
	CHECK(!contains(outcome.message, "Unsupported file format"));
#endif
}

// A GPT disk this code simply cannot read keeps the generic message: the APFS wording
// must not become a catch-all for every unknown image.
static void testUnknownPartitionIsNotCalledAPFS()
{
	Outcome outcome = openImage(gptImage(unknownTypeGUID(), false));
	CHECK(outcome.threw);
	CHECK(contains(outcome.message, "No suitable partition found in file"));
	CHECK(!contains(outcome.message, "APFS"));
}

int main()
{
	testGPTTypedAPFS();
	testBareAPFSContainer();
	testUnknownPartitionIsNotCalledAPFS();

	if (g_failures)
	{
		fprintf(stderr, "%d check(s) failed\n", g_failures);
		return 1;
	}
	printf("ok\n");
	return 0;
}
