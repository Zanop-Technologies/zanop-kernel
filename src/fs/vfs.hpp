// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- Virtual File System (VFS) core.
//
// The VFS sits between the kernel front-end (FS::, POSIX syscalls, shell) and
// the concrete filesystem drivers (FatFs, lwext4, and future ones). A driver
// describes itself with a FsOps table and registers it; the VFS probes block
// devices, keeps the mount table and routes every path to the owning mount.
//
// This header has no includes so it compiles both freestanding (kernel) and
// hosted (unit tests under tests/fs/). There is no heap use: every table is
// statically sized.
#pragma once

namespace VFS {

using u8 = __UINT8_TYPE__;
using u16 = __UINT16_TYPE__;
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
using usize = __SIZE_TYPE__;

constexpr usize PATH_MAX_LEN = 256;       // including the terminating NUL
constexpr usize NAME_MAX_LEN = 64;        // one path component / device name
constexpr usize MAX_BLOCK_DEVICES = 48;   // 4 ATA disks x (disk, FAT window, ext4 window or up to 8 partitions) + RAM disk
constexpr usize MAX_MOUNTS = 16;          // the root plus every ext4 volume (Ext4Vfs::MAX_VOLUMES)
constexpr usize MAX_FILESYSTEMS = 8;

enum class Error : int {
    Ok = 0,
    NotFound,        // path or device does not exist
    Exists,          // target already exists / mount point already used
    NotDirectory,
    IsDirectory,
    NotEmpty,
    Invalid,         // bad argument or malformed path
    Io,              // device read/write failed
    NoSpace,
    ReadOnly,
    Unsupported,     // driver does not implement this operation
    Busy,            // unmount blocked by a nested mount
    NameTooLong,
    NoDevice,        // no registered device / no driver recognises it
    TooMany,         // a static table is full
    NoAttribute,     // the extended attribute does not exist
    Range,           // the caller's buffer is too small for the result
};

// ---- block devices ---------------------------------------------------------

// A sector-addressed device (ATA disk, RAM disk, later AHCI/NVMe/virtio-blk).
// `start_lba` lets a volume live at an offset inside a disk (partition or the
// legacy FAT-at-LBA-1 layout); drivers always see LBAs relative to it.
struct BlockDevice {
    char name[NAME_MAX_LEN];
    u32 sector_size;                     // bytes, normally 512
    u64 sector_count;                    // sectors visible to drivers
    u64 start_lba;                       // offset added to every access
    bool read_only;
    void* ctx;                           // owned by the registering driver
    bool (*read)(void* ctx, u64 lba, u32 count, u8* buffer);
    bool (*write)(void* ctx, u64 lba, u32 count, const u8* buffer);
};

// Registers a copy of `device`. Returns its id (>= 0) or a negative value when
// the registry is full, the name is empty/too long/duplicate, or the geometry
// is invalid.
int register_block_device(const BlockDevice& device);
bool unregister_block_device(int id);   // false if unknown or still mounted
const BlockDevice* block_device(int id);
int find_block_device(const char* name);   // -1 when absent
usize block_device_count();

// Convenience wrappers that apply `start_lba`, bounds and read-only checks.
bool device_read(int id, u64 lba, u32 count, u8* buffer);
bool device_write(int id, u64 lba, u32 count, const u8* buffer);

// ---- file metadata ---------------------------------------------------------

struct Stat {
    u64 size;
    u16 mode;        // permission bits (0777)
    u16 uid;
    u16 gid;
    bool is_directory;
};

struct DirEntry {
    char name[NAME_MAX_LEN];
    bool is_directory;
};

struct FsInfo {
    u64 total_bytes;
    u64 free_bytes;
};

// ---- driver interface ------------------------------------------------------

// Every operation receives the driver's private state (`fs`) and a path that is
// already normalised and relative to the mount root ("/" is the root itself).
// Operations a driver cannot do stay nullptr and the VFS reports
// Error::Unsupported.
struct FsOps {
    const char* name;                                   // "fat", "ext4", ...

    // True when the device holds this filesystem (superblock magic check).
    // Must not modify the device.
    bool (*probe)(int device_id);

    Error (*mount)(int device_id, bool read_only, void** fs);
    // Releases the volume. It is gone even when an error comes back (the
    // error says a final write-back failed), and the VFS frees the mount.
    Error (*unmount)(void* fs);

    Error (*stat)(void* fs, const char* path, Stat& out);
    Error (*readdir)(void* fs, const char* path, usize index, DirEntry& out);
    Error (*read)(void* fs, const char* path, u64 offset, void* buffer, usize length,
                  usize& transferred);
    // Writes at `offset`, creating the file when it does not exist.
    Error (*write)(void* fs, const char* path, u64 offset, const void* data, usize length,
                   usize& transferred);
    Error (*truncate)(void* fs, const char* path, u64 size);
    Error (*mkdir)(void* fs, const char* path);
    Error (*unlink)(void* fs, const char* path);        // files only
    Error (*rmdir)(void* fs, const char* path);         // empty directories only
    Error (*chmod)(void* fs, const char* path, u16 mode);
    Error (*chown)(void* fs, const char* path, u16 uid, u16 gid);
    Error (*statfs)(void* fs, FsInfo& out);
    Error (*sync)(void* fs);

    // Extended attributes (see getxattr() below for the contract).
    Error (*getxattr)(void* fs, const char* path, const char* name, void* buffer,
                      usize capacity, usize& size);
    Error (*setxattr)(void* fs, const char* path, const char* name, const void* value,
                      usize size, u32 flags);
    Error (*listxattr)(void* fs, const char* path, char* buffer, usize capacity, usize& size);
    Error (*removexattr)(void* fs, const char* path, const char* name);
};

// Registers a driver. `ops` must outlive the VFS (use a static table).
Error register_filesystem(const FsOps* ops);
const FsOps* find_filesystem(const char* name);
usize filesystem_count();
const FsOps* filesystem_at(usize index);

// ---- mounts ----------------------------------------------------------------

constexpr u32 MOUNT_READ_ONLY = 1u << 0;

// Mounts `device_id` at the absolute path `target`. `fstype` selects a driver
// by name; nullptr probes every registered driver in registration order and
// mounts with the first one whose probe accepts the device and whose mount
// succeeds. An explicit `fstype` skips probing. The first mount must be "/".
// Any other target must be an existing directory on an already-mounted volume.
Error mount(int device_id, const char* target, const char* fstype = nullptr, u32 flags = 0);
Error unmount(const char* target);
// Shutdown/umount helper: syncs and unmounts every mount, nested mounts before
// the one they sit on. Unlike unmount(), a mount whose driver fails to sync or
// unmount still gives up its slot, so this always ends with no mounts. Returns
// the first failure, or Ok.
Error unmount_all();
usize mount_count();

struct MountInfo {
    char target[PATH_MAX_LEN];
    char fstype[NAME_MAX_LEN];
    int device_id;
    bool read_only;
};
// Enumerates active mounts. The order is unspecified (slot order, not mount
// order) and may change after an unmount; do not rely on it.
bool mount_info(usize index, MountInfo& out);

// ---- path operations (routed to the owning mount) -------------------------

// Collapses "//", "." and ".." into an absolute path. Relative input is
// rejected. ".." above the root is clamped to the root, never an error.
Error normalize_path(const char* path, char* out, usize capacity);

Error stat(const char* path, Stat& out);
Error readdir(const char* path, usize index, DirEntry& out);
Error read(const char* path, u64 offset, void* buffer, usize length, usize& transferred);
Error write(const char* path, u64 offset, const void* data, usize length, usize& transferred);
Error truncate(const char* path, u64 size);
Error mkdir(const char* path);
Error unlink(const char* path);
Error rmdir(const char* path);
Error chmod(const char* path, u16 mode);
Error chown(const char* path, u16 uid, u16 gid);
Error statfs(const char* path, FsInfo& out);
Error sync_all();

// ---- extended attributes ---------------------------------------------------

// Names carry their namespace: "user.", "trusted." or "security." on ext4.
constexpr u32 XATTR_CREATE = 1u << 0;    // fail with Exists when the name is set
constexpr u32 XATTR_REPLACE = 1u << 1;   // fail with NoAttribute when it is not

// `size` receives the full value length. A null `buffer` or zero `capacity`
// only asks for that length; a smaller non-zero capacity is Error::Range.
// A missing attribute is NoAttribute (a missing file stays NotFound).
Error getxattr(const char* path, const char* name, void* buffer, usize capacity, usize& size);
Error setxattr(const char* path, const char* name, const void* value, usize size, u32 flags = 0);
// Writes the names as consecutive NUL-terminated strings; same size/capacity
// rules as getxattr().
Error listxattr(const char* path, char* buffer, usize capacity, usize& size);
Error removexattr(const char* path, const char* name);

// Name for logging/diagnostics.
const char* error_name(Error error);

#ifdef VFS_TESTING
// Test hook (host test builds only): drops every device, driver and mount
// without unmount/sync callbacks.
void reset_for_tests();
#endif

} // namespace VFS
