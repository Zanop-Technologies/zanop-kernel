#ifndef FS_HPP
#define FS_HPP

#include "../types.hpp"

namespace FS {

struct File {
    char name[48];
    char content[256];
    bool used;
    bool is_directory;
    std::uint16_t uid;
    std::uint16_t gid;
    std::uint16_t mode;
};

struct DirectoryEntry {
    char name[48];
    bool is_directory;
};

void init();
bool ext4_mounted();
bool format(std::size_t device_id);
// Writes a fresh journalled ext4 volume into the ext4 window (LBA 2048 on) of
// ATA disk `device_id` and clears a FAT boot sector at LBA 1 (only a FAT one), so the disk
// mounts as ext4 from now on. When the root lived on this disk, or in RAM
// because there was no disk, the new volume becomes the root (system tree
// seeded); a root on another disk stays where it is. Everything that was on
// the disk is lost. Not available in `make EXT4=0` builds. On failure,
// last_format_error() says why.
bool format_ext4(std::size_t device_id);
const char* last_format_error();
// True when root was switched to the volume the last successful
// format_ext4() wrote.
bool format_ext4_mounted_root();
bool mount(std::size_t device_id);
// Flushes and unmounts every mounted volume (for ext4: cache flush, journal
// stop, superblock write-back), leaving the disks clean for e2fsck and the
// next boot. Called by `umount` and before shutdown. Returns false when a
// driver reported an error; the volumes are unmounted either way.
bool unmount();
bool is_mounted();
// True when the volume lives in RAM because there is no usable disk: files work
// like normal but are lost at power off.
bool is_ram_backed();
std::size_t mounted_device();
std::uint64_t free_bytes();
std::size_t file_count();
const char* file_name(std::size_t index);
bool create_directory(const char* path);
bool remove_directory(const char* path);
bool remove_file(const char* path);
bool remove_file_force(const char* path);
// Why the last remove_file/remove_file_force/remove_directory call on this
// thread of control refused, in words for a user ("protected by Bastion", "not
// found", ...). Empty after a call that succeeded.
const char* last_remove_error();
bool is_directory(const char* path);
std::size_t directory_entry_count(const char* path);
bool directory_entry(const char* path, std::size_t index, DirectoryEntry& entry);
bool create_file(const char* name, const char* content);
const char* read_file(const char* name);
bool read_file(const char* name, std::uint8_t* buffer, std::size_t capacity,
               std::size_t& bytes_read);
bool write_file(const char* name, const std::uint8_t* data, std::size_t size);
// Size in bytes of a regular file; false if it does not exist or is a directory.
bool file_size(const char* name, std::size_t& size);
bool stat_metadata(const char* path, std::uint16_t& uid, std::uint16_t& gid,
                   std::uint16_t& mode);
bool chmod(const char* path, std::uint16_t mode);
bool chown(const char* path, std::uint16_t uid, std::uint16_t gid);
void list_files();

} // namespace FS

#endif