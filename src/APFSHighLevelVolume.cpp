// memfd_create and MFD_CLOEXEC.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "APFSHighLevelVolume.h"
#include "exceptions.h"
#include "libfsapfs.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// libfsapfs opens a container by path, so the container's bytes have to be reachable as
// a file. An anonymous memfd gives it a path (/proc/self/fd/N) without writing anything
// to disk and without a temp file to clean up. Limitation: the container is held in
// memory, so this suits the disk images a .dmg carries, not multi-gigabyte captures.
// Feeding libfsapfs a libbfio handle instead would lift that; it is not done here.
static int spoolToMemfd(std::shared_ptr<Reader> reader, uint64_t size)
{
	int fd = memfd_create("darling-apfs", MFD_CLOEXEC);
	if (fd < 0)
		return -1;

	const int32_t chunkSize = 4 * 1024 * 1024;
	std::vector<char> buffer(chunkSize);
	uint64_t offset = 0;

	while (offset < size)
	{
		int32_t want = int32_t(std::min<uint64_t>(chunkSize, size - offset));
		int32_t got = reader->read(buffer.data(), want, offset);
		if (got <= 0)
		{
			close(fd);
			errno = EIO;
			return -1;
		}

		int32_t written = 0;
		while (written < got)
		{
			ssize_t n = write(fd, buffer.data() + written, size_t(got - written));
			if (n <= 0)
			{
				close(fd);
				return -1;
			}
			written += int32_t(n);
		}

		offset += uint64_t(got);
	}

	return fd;
}

static std::string takeError(libfsapfs_error_t** error, const std::string& what)
{
	std::string message = what;
	if (error && *error)
	{
		char text[512] = { 0 };
		if (libfsapfs_error_sprint(*error, text, sizeof(text)) > 0 && text[0])
			message += std::string(": ") + text;
		libfsapfs_error_free(error);
		*error = nullptr;
	}
	return message;
}

// The bytes of one file, read through the file entry that owns its extents.
class APFSFileReader : public Reader
{
public:
	APFSFileReader(libfsapfs_file_entry_t* entry, uint64_t size)
		: m_entry(entry), m_size(size)
	{
	}

	~APFSFileReader() override
	{
		libfsapfs_error_t* error = nullptr;
		libfsapfs_file_entry_free(&m_entry, &error);
		if (error)
			libfsapfs_error_free(&error);
	}

	int32_t read(void* buf, int32_t count, uint64_t offset) override
	{
		libfsapfs_error_t* error = nullptr;
		ssize_t rd = libfsapfs_file_entry_read_buffer_at_offset(m_entry, static_cast<uint8_t*>(buf),
			size_t(count), off64_t(offset), &error);
		if (rd < 0)
		{
			libfsapfs_error_free(&error);
			return -1;
		}
		return int32_t(rd);
	}

	uint64_t length() override { return m_size; }

private:
	libfsapfs_file_entry_t* m_entry;
	uint64_t m_size;
};

struct APFSHighLevelVolume::Impl
{
	int spoolFd = -1;
	std::string path;
	libfsapfs_container_t* container = nullptr;
	libfsapfs_volume_t* volume = nullptr;

	~Impl()
	{
		libfsapfs_error_t* error = nullptr;
		if (volume)
			libfsapfs_volume_free(&volume, &error);
		if (error)
			libfsapfs_error_free(&error);
		error = nullptr;
		if (container)
			libfsapfs_container_free(&container, &error);
		if (error)
			libfsapfs_error_free(&error);
		if (spoolFd >= 0)
			close(spoolFd);
	}

	// Path -> entry. libfsapfs resolves paths itself, so there is no walk here.
	libfsapfs_file_entry_t* entryForPath(const std::string& path)
	{
		libfsapfs_error_t* error = nullptr;
		libfsapfs_file_entry_t* entry = nullptr;
		int result;

		if (path.empty() || path == "/")
			result = libfsapfs_volume_get_root_directory(volume, &entry, &error);
		else
			result = libfsapfs_volume_get_file_entry_by_utf8_path(volume,
				reinterpret_cast<const uint8_t*>(path.c_str()), path.size(), &entry, &error);

		if (result != 1 || !entry)
		{
			libfsapfs_error_free(&error);
			throw file_not_found_error("No such file or directory: " + path);
		}

		return entry;
	}

	void statEntry(libfsapfs_file_entry_t* entry, const std::string& path, struct stat* st)
	{
		libfsapfs_error_t* error = nullptr;
		uint16_t mode = 0;
		uint64_t size = 0;
		int64_t accessTime = 0, modTime = 0;

		if (libfsapfs_file_entry_get_file_mode(entry, &mode, &error) != 1)
			throw io_error(takeError(&error, "Cannot read file mode of " + path));
		if (libfsapfs_file_entry_get_size(entry, &size, &error) != 1)
			throw io_error(takeError(&error, "Cannot read size of " + path));
		if (libfsapfs_file_entry_get_modification_time(entry, &modTime, &error) != 1)
			throw io_error(takeError(&error, "Cannot read modification time of " + path));
		if (libfsapfs_file_entry_get_access_time(entry, &accessTime, &error) != 1)
			throw io_error(takeError(&error, "Cannot read access time of " + path));

		memset(st, 0, sizeof(*st));
		st->st_mode = mode;
		st->st_size = off_t(size);
		st->st_nlink = 1;
		st->st_blocks = (size + 511) / 512;
		// APFS keeps nanoseconds; struct stat and everything above it expects seconds.
		const int64_t kNanosPerSecond = 1000000000;
		st->st_atime = time_t(accessTime / kNanosPerSecond);
		st->st_mtime = time_t(modTime / kNanosPerSecond);
		st->st_ctime = st->st_mtime;
		// APFS records ownership, but the mount is read-only and unprivileged here: reporting
		// root keeps it usable without pretending to know the host's uid mapping.
		st->st_uid = 0;
		st->st_gid = 0;
		st->st_blksize = 4096;
	}
};

APFSHighLevelVolume::APFSHighLevelVolume(std::shared_ptr<Reader> container, uint64_t size)
	: m_impl(new Impl)
{
	m_impl->spoolFd = spoolToMemfd(container, size);
	if (m_impl->spoolFd < 0)
		throw io_error(std::string("Cannot stage the APFS container: ") + strerror(errno));

	m_impl->path = "/proc/self/fd/" + std::to_string(m_impl->spoolFd);

	libfsapfs_error_t* error = nullptr;
	if (libfsapfs_container_initialize(&m_impl->container, &error) != 1)
		throw io_error(takeError(&error, "libfsapfs_container_initialize"));
	if (libfsapfs_container_open(m_impl->container, m_impl->path.c_str(), LIBFSAPFS_OPEN_READ, &error) != 1)
		throw io_error(takeError(&error, "Cannot open the APFS container"));
	if (libfsapfs_container_get_volume_by_index(m_impl->container, 0, &m_impl->volume, &error) != 1)
	{
		if (libfsapfs_container_is_locked(m_impl->container, &error) == 1)
			throw function_not_implemented_error("Encrypted APFS volumes are not supported");
		throw io_error(takeError(&error, "Cannot open the APFS volume"));
	}
	if (libfsapfs_volume_is_locked(m_impl->volume, &error) == 1)
		throw function_not_implemented_error("Encrypted APFS volumes are not supported");
}

APFSHighLevelVolume::~APFSHighLevelVolume() = default;

std::map<std::string, struct stat> APFSHighLevelVolume::listDirectory(const std::string& path)
{
	std::map<std::string, struct stat> entries;

	libfsapfs_file_entry_t* directory = m_impl->entryForPath(path);
	libfsapfs_error_t* error = nullptr;
	int count = 0;

	if (libfsapfs_file_entry_get_number_of_sub_file_entries(directory, &count, &error) != 1)
	{
		libfsapfs_file_entry_free(&directory, nullptr);
		throw io_error(takeError(&error, "Cannot list " + path));
	}

	for (int i = 0; i < count; i++)
	{
		libfsapfs_file_entry_t* child = nullptr;
		if (libfsapfs_file_entry_get_sub_file_entry_by_index(directory, i, &child, &error) != 1 || !child)
		{
			libfsapfs_error_free(&error);
			continue;
		}

		size_t nameSize = 0;
		if (libfsapfs_file_entry_get_utf8_name_size(child, &nameSize, &error) != 1 || nameSize == 0)
		{
			libfsapfs_error_free(&error);
			libfsapfs_file_entry_free(&child, nullptr);
			continue;
		}

		std::vector<uint8_t> name(nameSize);
		if (libfsapfs_file_entry_get_utf8_name(child, name.data(), name.size(), &error) != 1)
		{
			libfsapfs_error_free(&error);
			libfsapfs_file_entry_free(&child, nullptr);
			continue;
		}

		struct stat st;
		std::string childPath = path == "/" ? "/" + std::string(reinterpret_cast<char*>(name.data()))
			: path + "/" + std::string(reinterpret_cast<char*>(name.data()));
		try
		{
			m_impl->statEntry(child, childPath, &st);
			entries[std::string(reinterpret_cast<char*>(name.data()))] = st;
		}
		catch (const std::exception&)
		{
			// A name this adapter cannot describe must not hide the rest of the directory.
		}

		libfsapfs_file_entry_free(&child, nullptr);
	}

	libfsapfs_file_entry_free(&directory, nullptr);
	return entries;
}

struct stat APFSHighLevelVolume::stat(const std::string& path)
{
	libfsapfs_file_entry_t* entry = m_impl->entryForPath(path);
	struct stat st;
	try
	{
		m_impl->statEntry(entry, path, &st);
	}
	catch (...)
	{
		libfsapfs_file_entry_free(&entry, nullptr);
		throw;
	}
	libfsapfs_file_entry_free(&entry, nullptr);
	return st;
}

std::shared_ptr<Reader> APFSHighLevelVolume::openFile(const std::string& path)
{
	libfsapfs_file_entry_t* entry = m_impl->entryForPath(path);
	libfsapfs_error_t* error = nullptr;
	uint64_t size = 0;

	if (libfsapfs_file_entry_get_size(entry, &size, &error) != 1)
	{
		libfsapfs_file_entry_free(&entry, nullptr);
		throw io_error(takeError(&error, "Cannot read size of " + path));
	}

	return std::make_shared<APFSFileReader>(entry, size);
}

std::vector<std::string> APFSHighLevelVolume::listXattr(const std::string&)
{
	// APFS does carry xattrs; libfsapfs exposes them, but reporting the volume's own
	// "darling.volume.*" attributes and the guest's separately is not done here yet.
	return {};
}

std::vector<uint8_t> APFSHighLevelVolume::getXattr(const std::string&, const std::string&)
{
	throw no_data_error();
}
