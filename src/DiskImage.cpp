#include "DiskImage.h"
#include "HFSHighLevelVolume.h"
#ifdef WITH_APFS
#include "APFSHighLevelVolume.h"
#endif
#include "AppleDisk.h"
#include "GPTDisk.h"
#include "DMGDisk.h"
#include "FileReader.h"
#include "exceptions.h"
#include <string.h>

// An APFS container superblock: "NXSB" at byte 32 of the block device or the bare image.
static bool isAPFSContainer(std::shared_ptr<Reader> reader)
{
	char magic[4];
	return reader->read(magic, sizeof(magic), 32) == sizeof(magic) && memcmp(magic, "NXSB", 4) == 0;
}

// An APFS container this build cannot read is still not damaged data. When the build has
// libfsapfs the container is read; otherwise it is named and refused.
static void openAPFS(DiskImage& image, std::shared_ptr<Reader> container, uint64_t size,
	const std::string& partitionName)
{
#ifdef WITH_APFS
	(void)partitionName;
	image.highLevelVolume.reset(new APFSHighLevelVolume(container, size));
#else
	(void)image; (void)container; (void)size;
	std::string message = "APFS volumes are not supported by this build";
	if (!partitionName.empty())
		message += " (partition \"" + partitionName + "\")";
	throw function_not_implemented_error(message);
#endif
}

void openDiskImage(const char* path, DiskImage& image)
{
	image.file.reset(new FileReader(path));

	// Filled in by whichever scan finds an APFS container; read or refused at the end.
	std::string apfsPartition;
	std::shared_ptr<Reader> apfsReader;
	uint64_t apfsSize = 0;

	if (DMGDisk::isDMG(image.file))
		image.partitions.reset(new DMGDisk(image.file));
	else if (GPTDisk::isGPTDisk(image.file))
		image.partitions.reset(new GPTDisk(image.file));
	else if (AppleDisk::isAppleDisk(image.file))
		image.partitions.reset(new AppleDisk(image.file));
	else if (HFSVolume::isHFSPlus(image.file))
	{
		image.volume.reset(new HFSVolume(image.file));
		return;
	}
	else if (isAPFSContainer(image.file))
	{
		apfsReader = image.file;
		apfsSize = image.file->length();
		openAPFS(image, apfsReader, apfsSize, "");
		return;
	}
	else
		throw function_not_implemented_error("Unsupported file format");

	const std::vector<PartitionedDisk::Partition>& parts = image.partitions->partitions();
	for (size_t i = 0; i < parts.size(); i++)
	{
		if (parts[i].type == "Apple_HFS" || parts[i].type == "Apple_HFSX")
		{
			image.volume.reset(new HFSVolume(image.partitions->readerForPartition(i)));
			image.highLevelVolume.reset(new HFSHighLevelVolume(image.volume));
			return;
		}

		// Remembered rather than thrown: an image can carry an APFS container and an HFS+
		// volume, and the HFS+ one is what this code can open. The error below is only for
		// the case where the scan ends without a volume this build reads.
		if (apfsPartition.empty() && parts[i].type == "Apple_APFS")
		{
			apfsPartition = parts[i].name;
			apfsReader = image.partitions->readerForPartition(i);
			apfsSize = parts[i].size;
		}
	}

	// A partition whose name carries no type (a single "Whole_Disk" entry, say) is identified by its contents:
	// an HFS+/HFSX volume header at byte 1024 (TN1150), or an APFS container superblock ("NXSB" at byte 32).
	for (size_t i = 0; i < parts.size(); i++)
	{
		if (!parts[i].type.empty())
			continue;

		std::shared_ptr<Reader> reader = image.partitions->readerForPartition(i);
		if (HFSVolume::isHFSPlus(reader))
		{
			image.volume.reset(new HFSVolume(reader));
			image.highLevelVolume.reset(new HFSHighLevelVolume(image.volume));
			return;
		}

		if (isAPFSContainer(reader))
		{
			openAPFS(image, reader, parts[i].size, parts[i].name);
			return;
		}
	}

	if (!apfsPartition.empty())
	{
		openAPFS(image, apfsReader, apfsSize, apfsPartition);
		return;
	}

	// An APFS container is not damaged data and must not be reported as such: the image is
	// well-formed, this build just cannot read its filesystem.
	if (!apfsPartition.empty())
	{
		std::string message = "APFS volumes are not supported";
		message += " (partition \"" + apfsPartition + "\")";
		throw function_not_implemented_error(message);
	}

	throw function_not_implemented_error("No suitable partition found in file");
}

std::string partitionScheme(const DiskImage& image)
{
	if (!image.partitions)
		return "";
	if (dynamic_cast<const GPTDisk*>(image.partitions.get()) != nullptr)
		return "GUID_partition_scheme";
	if (dynamic_cast<const AppleDisk*>(image.partitions.get()) != nullptr)
		return "Apple_partition_scheme";

	// a UDIF image lists the parts of its map in its own partition table
	for (const PartitionedDisk::Partition& part : image.partitions->partitions())
	{
		if (part.type == "Apple_partition_map")
			return "Apple_partition_scheme";
		if (part.type == "Primary GPT Header")
			return "GUID_partition_scheme";
	}
	return "";
}
