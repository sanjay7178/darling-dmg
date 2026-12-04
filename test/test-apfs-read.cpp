/*
 * Reads a real APFS container through the library (no mount, no FUSE).
 *
 * Two fixtures, both optional so the test can run anywhere:
 *   - mkapfs (apfsprogs) on PATH: an empty APFS volume, made here, exercises opening a
 *     bare container and walking its root;
 *   - DARLING_TEST_APFS_DMG=/path/to/x.dmg: a DMG whose APFS partition holds real files,
 *     which is the case this work exists for.
 * With neither, the test says so and passes: it is not a substitute for the fixtures CI
 * installs, and pretending otherwise would hide the gap.
 */
#include "DiskImage.h"
#include "HighLevelVolume.h"
#include "exceptions.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;
static int g_ran = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
		g_failures++; \
	} \
} while (0)

static bool haveMkapfs()
{
	return system("command -v mkapfs >/dev/null 2>&1") == 0;
}

// An empty APFS volume, made on the spot: opening it proves the container is read, and
// its root proves the tree is walked.
static void testEmptyVolume()
{
	char path[] = "/tmp/darling-apfs-read-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0)
	{
		perror("mkstemp");
		g_failures++;
		return;
	}
	// mkapfs writes into an existing file, so give it a size first.
	if (ftruncate(fd, 32 * 1024 * 1024) != 0)
	{
		perror("ftruncate");
		g_failures++;
		close(fd);
		unlink(path);
		return;
	}
	close(fd);

	std::string command = std::string("mkapfs ") + path + " >/dev/null 2>&1";
	if (system(command.c_str()) != 0)
	{
		fprintf(stderr, "mkapfs failed on %s, skipping this fixture\n", path);
		unlink(path);
		return;
	}

	try
	{
		DiskImage image;
		openDiskImage(path, image);
		g_ran++;

		CHECK(image.highLevelVolume != nullptr);
		// A bare APFS image has no HFSVolume; the interface is what carries it.
		CHECK(image.volume == nullptr);

		struct stat st = image.highLevelVolume->stat("/");
		CHECK(S_ISDIR(st.st_mode));

		// mkapfs writes a volume with one (private) directory: the listing must not throw.
		image.highLevelVolume->listDirectory("/");
	}
	catch (const std::exception& e)
	{
		fprintf(stderr, "opening the mkapfs image failed: %s\n", e.what());
		g_failures++;
	}

	unlink(path);
}

// A real .dmg: the APFS partition is found, read, and its files listed.
static void testRealDMG(const char* path)
{
	try
	{
		DiskImage image;
		openDiskImage(path, image);
		g_ran++;

		CHECK(image.highLevelVolume != nullptr);

		struct stat st = image.highLevelVolume->stat("/");
		CHECK(S_ISDIR(st.st_mode));

		std::map<std::string, struct stat> entries = image.highLevelVolume->listDirectory("/");
		printf("root of %s holds %zu entries\n", path, entries.size());
		for (std::map<std::string, struct stat>::const_iterator it = entries.begin(); it != entries.end(); ++it)
			printf("  %-24s %s\n", it->first.c_str(), S_ISDIR(it->second.st_mode) ? "dir" : "file");

		CHECK(!entries.empty());

		// DARLING_TEST_APFS_LIST lets anyone point the test at a path in the image: nested
		// listings are where a path resolver usually breaks.
		const char* listPath = getenv("DARLING_TEST_APFS_LIST");
		if (listPath && *listPath)
		{
			std::map<std::string, struct stat> nested = image.highLevelVolume->listDirectory(listPath);
			printf("%s holds %zu entries\n", listPath, nested.size());
			for (std::map<std::string, struct stat>::const_iterator it = nested.begin(); it != nested.end(); ++it)
				printf("  %-24s %s\n", it->first.c_str(), S_ISDIR(it->second.st_mode) ? "dir" : "file");
			CHECK(!nested.empty());
		}

		// Read a file back if the image carries one: the reader is the point of the adapter.
		for (std::map<std::string, struct stat>::const_iterator it = entries.begin(); it != entries.end(); ++it)
		{
			if (S_ISDIR(it->second.st_mode))
				continue;

			std::shared_ptr<Reader> reader = image.highLevelVolume->openFile("/" + it->first);
			CHECK(reader != nullptr);
			CHECK(reader->length() == uint64_t(it->second.st_size));
			std::vector<char> buffer(4096);
			int32_t rd = reader->read(buffer.data(), int32_t(buffer.size()), 0);
			CHECK(rd >= 0);
			break;
		}
	}
	catch (const std::exception& e)
	{
		fprintf(stderr, "reading %s failed: %s\n", path, e.what());
		g_failures++;
	}
}

int main()
{
	if (haveMkapfs())
		testEmptyVolume();
	else
		printf("mkapfs not installed, skipping the empty-volume fixture\n");

	const char* dmg = getenv("DARLING_TEST_APFS_DMG");
	if (dmg && *dmg)
		testRealDMG(dmg);
	else
		printf("DARLING_TEST_APFS_DMG not set, skipping the real-image fixture\n");

	if (g_failures)
	{
		fprintf(stderr, "%d check(s) failed\n", g_failures);
		return 1;
	}

	printf("ok (%d fixture(s) read)\n", g_ran);
	return 0;
}
