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

// ---- what is mounted at "/" (the shell's fsinfo) ---------------------------
enum class RootType { None, Fat, Ext4, RamDisk };

struct RootStatus {
    RootType type;
    std::size_t disk;              // ATA index, SD_DEVICE_BASE + card index, or RAM_DEVICE
    char device[64];               // VFS block device, e.g. "ata0e"
    std::uint64_t start_lba;       // where the volume starts on the disk
    std::uint32_t sector_size;
    std::uint64_t sector_count;
    bool read_only;
};
// False when nothing is mounted at "/".
bool root_status(RootStatus& out);
const char* root_type_name(RootType type);

struct VolumeUsage {
    std::uint64_t total_bytes;
    std::uint64_t free_bytes;
    bool has_blocks;               // ext4 only: block and inode counts below
    std::uint32_t block_size;
    std::uint64_t blocks_total;
    std::uint64_t blocks_free;
    std::uint64_t inodes_total;
    std::uint64_t inodes_free;
    std::uint32_t groups;
    bool journal;
    char label[17];
};
bool root_usage(VolumeUsage& out);

// ---- ext4 mount failures ------------------------------------------------------
// Kept from the moment a disk's ext4 volume could not be mounted (at boot or by
// `mount <disk>`) until an ext4 volume is mounted, so the reason can still be
// shown after the boot messages have scrolled away.
struct Ext4MountFailure {
    bool present;
    std::size_t disk;              // ATA index or SD_DEVICE_BASE + card index
    char device[64];               // e.g. "ata0e"
    std::uint64_t start_lba;
    const char* error;             // VFS error, in words
    int code;                      // lwext4 errno value; 0 when lwext4 did not run
    const char* stage;             // step that failed, e.g. "journal recovery"
};
const Ext4MountFailure& ext4_mount_failure();

enum class MountResult {
    Ok,
    AlreadyMounted,                // that volume is the root already
    NoDisk,                        // no such storage device
    NoExt4,                        // the disk has no ext4 volume at its ext4 window
    HoldsFat,                      // the disk carries a FAT volume (mounting ext4 there would write into it)
    Failed,                        // see ext4_mount_failure()
    NotBuilt,                      // kernel built with EXT4=0
};
// Mounts the ext4 volume of a disk (LBA 2048) or one of its Linux partitions
// as "/", replacing the current root; if it fails the previous root is restored.
// SD cards use BlockDevices::SD_DEVICE_BASE + their card index.
MountResult mount_ext4(std::size_t disk);

// VFS device of the ext4 window of storage device `disk` (for fcheck); -1 when
// the device does not exist or is too small. `mounted` tells whether that
// volume is mounted right now.
int ext4_device(std::size_t disk, bool& mounted);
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