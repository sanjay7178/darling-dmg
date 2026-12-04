#ifndef HIGHLEVELVOLUME_H
#define HIGHLEVELVOLUME_H
#include <map>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <vector>
#include <stdint.h>
#include "Reader.h"

// What a mounted volume has to provide, and nothing else.
//
// Everything above this line - FUSE, hdiutil, the partition and DMG layers - works on
// these five calls, so adding a filesystem means implementing them, not touching a
// front-end. HFSHighLevelVolume (HFS+/HFSX) and APFSHighLevelVolume implement it.
class HighLevelVolume
{
public:
	virtual ~HighLevelVolume() {}

	// See exceptions.h for the list of possible exceptions.
	virtual std::map<std::string, struct stat> listDirectory(const std::string& path) = 0;
	virtual std::shared_ptr<Reader> openFile(const std::string& path) = 0;
	virtual struct stat stat(const std::string& path) = 0;
	virtual std::vector<std::string> listXattr(const std::string& path) = 0;
	virtual std::vector<uint8_t> getXattr(const std::string& path, const std::string& xattrName) = 0;
};

#endif
