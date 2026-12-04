#ifndef APFSHIGHLEVELVOLUME_H
#define APFSHIGHLEVELVOLUME_H
#include <memory>
#include <stdint.h>
#include "HighLevelVolume.h"

// Reads an APFS container through libfsapfs and presents it as a HighLevelVolume.
//
// Takes a Reader holding the container's bytes - the APFS partition of a DMG, or a bare
// image - so nothing above this needs to know where the container came from.
//
// Scope, deliberately: one volume, read-only, no snapshots, no encryption (a locked
// volume is a clear error rather than garbage), no xattrs yet.
class APFSHighLevelVolume : public HighLevelVolume
{
public:
	APFSHighLevelVolume(std::shared_ptr<Reader> container, uint64_t size);
	~APFSHighLevelVolume() override;

	std::map<std::string, struct stat> listDirectory(const std::string& path) override;
	std::shared_ptr<Reader> openFile(const std::string& path) override;
	struct stat stat(const std::string& path) override;
	std::vector<std::string> listXattr(const std::string& path) override;
	std::vector<uint8_t> getXattr(const std::string& path, const std::string& xattrName) override;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

#endif
