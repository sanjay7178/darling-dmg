#include "DiskImage.h"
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

void openDiskImage(const char* path, DiskImage& image)
{
	image.file.reset(new FileReader(path));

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
		throw function_not_implemented_error("APFS volumes are not supported");
	else
		throw function_not_implemented_error("Unsupported file format");

	const std::vector<PartitionedDisk::Partition>& parts = image.partitions->partitions();
	std::string apfsPartition;
	for (size_t i = 0; i < parts.size(); i++)
	{
		if (parts[i].type == "Apple_HFS" || parts[i].type == "Apple_HFSX")
		{
			image.volume.reset(new HFSVolume(image.partitions->readerForPartition(i)));
			return;
		}

		// Remembered rather than thrown: an image can carry an APFS container and an HFS+
		// volume, and the HFS+ one is what this code can open. The error below is only for
		// the case where the scan ends without a volume this build reads.
		if (apfsPartition.empty() && parts[i].type == "Apple_APFS")
			apfsPartition = parts[i].name;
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
			return;
		}

		if (isAPFSContainer(reader))
			throw function_not_implemented_error("APFS volumes are not supported");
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
