// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- lwext4 as a VFS driver. See ext4_vfs.hpp.
//
// Only compiled in `make EXT4=1` builds. The lwext4 library itself stays
// BSD-3-Clause (src/fs/ext4/); this adapter is original to Zanop.

#include "ext4_vfs.hpp"
#include "ext4/zanop_ext4_shim.h"
#include "ext4/ext4.h"
#include "ext4/ext4_blockdev.h"
#include "ext4/ext4_mkfs.h"
#include "ext4/ext4_inode.h"
#include "ext4/ext4_super.h"
#include "ext4/zanop_ext4_xattr.h"

namespace FS {
namespace Ext4Vfs {

namespace {

using VFS::Error;

static_assert(MAX_VOLUMES == CONFIG_EXT4_MOUNTPOINTS_COUNT && MAX_VOLUMES == CONFIG_EXT4_BLOCKDEVS_COUNT,
              "lwext4's mount and device tables must hold exactly MAX_VOLUMES entries");
static_assert(static_cast<size_t>(MAX_VOLUMES) < VFS::MAX_MOUNTS, "the VFS mount table must fit every ext4 volume plus a root");
static_assert(MAX_VOLUMES <= 100, "slot names \"zdNN\" / \"/zNN/\" have room for two digits");
constexpr uint32_t MAX_SECTOR = 4096;
constexpr uint32_t ZERO_CHUNK = 512;
constexpr uint16_t NEW_FILE_MODE = 0644;
constexpr uint32_t SUPERBLOCK_OFFSET = 1024;   // bytes from the start of the volume
constexpr uint32_t SUPERBLOCK_SIZE = 1024;
constexpr uint32_t MAGIC_OFFSET = 56;          // s_magic inside the superblock
constexpr uint16_t EXT_MAGIC = 0xEF53;
constexpr uint16_t TYPE_MASK = 0xF000;
constexpr uint16_t TYPE_DIRECTORY = 0x4000;
constexpr size_t MP_LEN = 8;                   // "/z0/" .. "/z99/" (and "zd0" .. "zd99")
constexpr size_t EXT_PATH = VFS::PATH_MAX_LEN + MP_LEN;

struct Volume {
	bool used;
	int device_id;
	bool journal;                              // ext4_journal_start() succeeded
	bool read_only;
	char dev_name[MP_LEN];                     // "zd0": registered with lwext4 once, never renamed
	char mount_point[MP_LEN];                  // "/z0/"
	struct ext4_blockdev bdev;
	struct ext4_blockdev_iface iface;
	uint8_t window[MAX_SECTOR];                // lwext4's physical-block bounce buffer

	// readdir cursor: asking for the next index continues, anything else restarts.
	bool cursor_open;
	ext4_dir dir;
	char cursor_path[VFS::PATH_MAX_LEN];
	size_t cursor_next;
};

Volume g_volumes[MAX_VOLUMES];
bool g_registered = false;
MountDiagnostic g_last_mount = {0, ""};

// Records why ext_mount() is about to fail and passes the error through.
Error mount_failed(const char* stage, int code, Error error) {
	g_last_mount.code = code;
	g_last_mount.stage = stage;
	return error;
}

// ---- helpers ---------------------------------------------------------------

Error map_errno(int code) {
	switch (code) {
	case EOK: return Error::Ok;
	case ENOENT: return Error::NotFound;
	case EEXIST: return Error::Exists;
	case ENOTDIR: return Error::NotDirectory;
	case EISDIR: return Error::IsDirectory;
	case ENOTEMPTY: return Error::NotEmpty;
	case ENOSPC:
	case EFBIG:
	case EMLINK:
	case ENOMEM: return Error::NoSpace;
	case EROFS: return Error::ReadOnly;
	case ENOTSUP: return Error::Unsupported;
	case ENODEV:
	case ENXIO: return Error::NoDevice;
	case EINVAL:
	case EFAULT:
	case ERANGE:
	case EPERM:
	case EACCES: return Error::Invalid;
	case EIO:
	default: return Error::Io;
	}
}

void copy_text(char* destination, size_t capacity, const char* source) {
	size_t index = 0;
	while (index + 1 < capacity && source[index] != '\0') {
		destination[index] = source[index];
		++index;
	}
	destination[index] = '\0';
}

bool is_root(const char* path) { return path[0] == '/' && path[1] == '\0'; }

// Each volume's lwext4 block cache keeps up to CONFIG_BLOCK_DEV_CACHE_SIZE
// blocks (32 KiB at 4 KiB blocks) after an operation, and the kernel heap is a
// fixed 100 KiB. So before a volume is used, the unreferenced (LRU) buffers of
// every other volume are dropped, the same way lwext4 evicts them when a cache
// is full: only the volume last used holds a cache, however many are mounted.
void trim_other_caches(const Volume* keep) {
	for (Volume& other : g_volumes) {
		if (!other.used || &other == keep) continue;
		struct ext4_bcache* bc = other.bdev.bc;
		if (bc == nullptr || bc->dont_shake) continue;
		while (!RB_EMPTY(&bc->lru_root)) {
			struct ext4_buf* buf = ext4_buf_lowest_lru(bc);
			if (buf == nullptr) break;
			if (ext4_bcache_test_flag(buf, BC_DIRTY) && ext4_block_flush_buf(&other.bdev, buf) != EOK) break;
			ext4_bcache_drop_buf(bc, buf);
		}
	}
}

// The mounted volume behind a VFS handle, or nullptr. Every operation starts
// here, so this is also where the other volumes' caches are trimmed.
Volume* volume_of(void* fs) {
	Volume* volume = static_cast<Volume*>(fs);
	for (Volume& slot : g_volumes) {
		if (&slot == volume && slot.used) {
			trim_other_caches(volume);
			return volume;
		}
	}
	return nullptr;
}

// Driver path "/a/b" -> lwext4 path "/z0/a/b" ("/" -> "/z0/").
bool to_ext_path(const Volume& volume, const char* path, char* out, size_t capacity) {
	if (path == nullptr || path[0] != '/') return false;
	size_t length = 0;
	for (const char* p = volume.mount_point; *p != '\0'; ++p) {
		if (length + 1 >= capacity) return false;
		out[length++] = *p;
	}
	for (const char* p = path + 1; *p != '\0'; ++p) {
		if (length + 1 >= capacity) return false;
		out[length++] = *p;
	}
	out[length] = '\0';
	return true;
}

void drop_cursor(Volume& volume) {
	if (volume.cursor_open) ext4_dir_close(&volume.dir);
	volume.cursor_open = false;
}

struct NodeInfo {
	uint64_t size;
	uint16_t mode;
	uint16_t uid;
	uint16_t gid;
	bool directory;
};

Error stat_node(Volume& volume, const char* path, NodeInfo& info) {
	char ext_path[EXT_PATH];
	if (!to_ext_path(volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	struct ext4_inode inode;
	uint32_t number = 0;
	const int result = ext4_fill_raw_inode(ext_path, &number, &inode);
	if (result != EOK) return map_errno(result);
	struct ext4_sblock* sb = nullptr;
	const int sb_result = ext4_get_sblock(volume.mount_point, &sb);
	if (sb_result != EOK) return map_errno(sb_result);

	const uint32_t mode = ext4_inode_get_mode(sb, &inode);
	const uint32_t uid = ext4_inode_get_uid(&inode);
	const uint32_t gid = ext4_inode_get_gid(&inode);
	info.directory = (mode & TYPE_MASK) == TYPE_DIRECTORY;
	info.size = info.directory ? 0 : ext4_inode_get_size(sb, &inode);
	info.mode = static_cast<uint16_t>(mode & 0777);
	info.uid = uid > 0xFFFFu ? 0xFFFFu : static_cast<uint16_t>(uid);
	info.gid = gid > 0xFFFFu ? 0xFFFFu : static_cast<uint16_t>(gid);
	return Error::Ok;
}

// lwext4 creates every missing directory on the way when it opens a path with
// O_CREAT (and fails with ENOSPC when that goes wrong), while the VFS contract
// is: a missing parent is NotFound, a parent that is a file is NotDirectory.
// Called before anything is created.
Error check_parent(Volume& volume, const char* path) {
	char parent[VFS::PATH_MAX_LEN];
	copy_text(parent, sizeof(parent), path);
	size_t cut = strlen(parent);
	while (cut > 1 && parent[cut - 1] != '/') --cut;   // keep the separator before the name
	if (cut > 1) --cut;                                // "/a/b" -> "/a"; "/a" -> "/"
	parent[cut] = '\0';
	NodeInfo info;
	const Error found = stat_node(volume, parent, info);
	if (found != Error::Ok) return found;
	return info.directory ? Error::Ok : Error::NotDirectory;
}

// Appends `count` zero bytes at the current position of an open file.
Error write_zeros(ext4_file* file, uint64_t count) {
	uint8_t zeros[ZERO_CHUNK];
	for (uint32_t i = 0; i < ZERO_CHUNK; ++i) zeros[i] = 0;
	while (count != 0) {
		const size_t chunk = count > ZERO_CHUNK ? ZERO_CHUNK : static_cast<size_t>(count);
		size_t written = 0;
		const int result = ext4_fwrite(file, zeros, chunk, &written);
		if (result != EOK) return map_errno(result);
		if (written != chunk) return Error::NoSpace;
		count -= chunk;
	}
	return Error::Ok;
}

// Sets `empty` when the directory holds nothing but "." and "..", whatever the
// length of the names in it.
Error dir_is_empty(const char* ext_path, bool& empty) {
	ext4_dir dir;
	const int opened = ext4_dir_open(&dir, ext_path);
	if (opened != EOK) return map_errno(opened);
	empty = true;
	for (const ext4_direntry* entry = ext4_dir_entry_next(&dir); entry != nullptr;
	     entry = ext4_dir_entry_next(&dir)) {
		if (entry->inode == 0) continue;
		const size_t length = entry->name_length;
		if (length == 1 && entry->name[0] == '.') continue;
		if (length == 2 && entry->name[0] == '.' && entry->name[1] == '.') continue;
		empty = false;
		break;
	}
	ext4_dir_close(&dir);
	return Error::Ok;
}

// ---- block device bridge ---------------------------------------------------
// lwext4 addresses its device in physical blocks == VFS sectors, relative to the
// start of the VFS device (which already applies the window's start_lba).

// "<prefix><slot><suffix>", e.g. "zd3" or "/z3/". Fits MP_LEN for slots < 100.
void slot_name(char* out, const char* prefix, int slot, const char* suffix) {
	size_t used = 0;
	while (*prefix != '\0') out[used++] = *prefix++;
	if (slot >= 10) out[used++] = static_cast<char>('0' + slot / 10);
	out[used++] = static_cast<char>('0' + slot % 10);
	while (*suffix != '\0') out[used++] = *suffix++;
	out[used] = '\0';
}

Volume* volume_of_bdev(struct ext4_blockdev* bdev) {
	for (Volume& slot : g_volumes) {
		if (&slot.bdev == bdev) return &slot;
	}
	return nullptr;
}

int bdev_open(struct ext4_blockdev* bdev) {
	// lwext4 starts with the logical block equal to the physical one; mount
	// raises it to the filesystem block size afterwards.
	bdev->lg_bsize = bdev->bdif->ph_bsize;
	bdev->lg_bcnt = bdev->part_size / bdev->lg_bsize;
	return EOK;
}

// lwext4 issues zero-sector transfers (a byte write shorter than one sector has
// no whole sectors to move); the VFS rejects count == 0, so they end here.
int bdev_read(struct ext4_blockdev* bdev, void* buffer, uint64_t block, uint32_t count) {
	if (count == 0) return EOK;
	Volume* volume = volume_of_bdev(bdev);
	if (volume == nullptr) return EIO;
	return VFS::device_read(volume->device_id, block, count, static_cast<uint8_t*>(buffer)) ? EOK : EIO;
}

int bdev_write(struct ext4_blockdev* bdev, const void* buffer, uint64_t block, uint32_t count) {
	if (count == 0) return EOK;
	Volume* volume = volume_of_bdev(bdev);
	if (volume == nullptr) return EIO;
	return VFS::device_write(volume->device_id, block, count, static_cast<const uint8_t*>(buffer)) ? EOK : EIO;
}

int bdev_close(struct ext4_blockdev*) { return EOK; }
int bdev_lock(struct ext4_blockdev*) { return EOK; }      // the kernel FS path is single-threaded
int bdev_unlock(struct ext4_blockdev*) { return EOK; }

// ---- probe / mount ---------------------------------------------------------

// Copies the 1 KiB superblock of the volume into `out`. Read-only.
bool read_superblock(int device_id, uint8_t* out) {
	const VFS::BlockDevice* device = VFS::block_device(device_id);
	if (device == nullptr || device->sector_size == 0 || device->sector_size > MAX_SECTOR) return false;
	uint8_t sector[MAX_SECTOR];
	uint32_t done = 0;
	while (done < SUPERBLOCK_SIZE) {
		const uint64_t byte = SUPERBLOCK_OFFSET + done;
		const uint64_t lba = byte / device->sector_size;
		const uint32_t offset = static_cast<uint32_t>(byte % device->sector_size);
		if (lba >= device->sector_count) return false;
		if (!VFS::device_read(device_id, lba, 1, sector)) return false;
		uint32_t take = device->sector_size - offset;
		if (take > SUPERBLOCK_SIZE - done) take = SUPERBLOCK_SIZE - done;
		for (uint32_t i = 0; i < take; ++i) out[done + i] = sector[offset + i];
		done += take;
	}
	return true;
}

uint32_t sb_le32(const uint8_t* sb, uint32_t offset) {
	return static_cast<uint32_t>(sb[offset]) | (static_cast<uint32_t>(sb[offset + 1]) << 8) |
	       (static_cast<uint32_t>(sb[offset + 2]) << 16) | (static_cast<uint32_t>(sb[offset + 3]) << 24);
}

// True when the superblock carries the ext2/3/4 magic AND its geometry fields
// are plausible. The magic alone is two bytes, which file data inside a FAT
// volume can match by accident; mounting replays the journal (a write), so the
// bar is higher than that. Read-only.
bool ext_probe(int device_id) {
	const VFS::BlockDevice* device = VFS::block_device(device_id);
	if (device == nullptr) return false;
	uint8_t sb[SUPERBLOCK_SIZE];
	if (!read_superblock(device_id, sb)) return false;
	if (static_cast<uint16_t>(sb[MAGIC_OFFSET] | (sb[MAGIC_OFFSET + 1] << 8)) != EXT_MAGIC) return false;
	const uint32_t inodes = sb_le32(sb, 0);                      // s_inodes_count
	const uint32_t features_incompat = sb_le32(sb, 96);
	const uint32_t features_ro = sb_le32(sb, 100);
	const bool wide = (features_incompat & 0x80u) != 0;          // 64bit: s_blocks_count_hi at 0x150
	const bool bigalloc = (features_ro & 0x200u) != 0;
	const uint64_t blocks64 = static_cast<uint64_t>(sb_le32(sb, 4)) |
	                          (wide ? static_cast<uint64_t>(sb_le32(sb, 336)) << 32 : 0);
	const uint32_t first_data = sb_le32(sb, 20);                 // s_first_data_block
	const uint32_t log_size = sb_le32(sb, 24);                   // s_log_block_size
	const uint32_t blocks_per_group = sb_le32(sb, 32);
	const uint32_t inodes_per_group = sb_le32(sb, 40);
	if (inodes == 0 || blocks64 == 0) return false;
	if (log_size > 6) return false;                              // 1 KiB..64 KiB
	if (blocks_per_group == 0 || inodes_per_group == 0) return false;
	if (sb_le32(sb, 76) > 1) return false;                       // s_rev_level
	const uint16_t state = static_cast<uint16_t>(sb[58] | (sb[59] << 8));
	if ((state & ~0x7u) != 0) return false;                      // valid | error | orphan only

	// The claimed geometry has to fit inside this window and agree with itself.
	const uint64_t block_size = 1024ull << log_size;
	if (first_data > 1) return false;
	if (!bigalloc && blocks_per_group > 8 * block_size) return false;   // one bitmap block per group
	if (blocks64 > device->sector_count * device->sector_size / block_size) return false;   // no overflow
	if (first_data >= blocks64) return false;
	const uint64_t groups = (blocks64 - first_data + blocks_per_group - 1) / blocks_per_group;
	return static_cast<uint64_t>(inodes_per_group) * groups == inodes;
}

Error ext_mount(int device_id, bool read_only, void** fs) {
	const VFS::BlockDevice* device = VFS::block_device(device_id);
	if (device == nullptr) return mount_failed("no such device", 0, Error::NoDevice);
	if (device->sector_size == 0 || device->sector_size > MAX_SECTOR ||
	    (device->sector_size & (device->sector_size - 1)) != 0)
		return mount_failed("unsupported sector size", 0, Error::Unsupported);
	if (device->read_only) read_only = true;

	int slot = -1;
	for (int i = 0; i < MAX_VOLUMES; ++i) {
		if (g_volumes[i].used) {
			if (g_volumes[i].device_id == device_id) return mount_failed("already mounted", 0, Error::Busy);
		} else if (slot < 0) {
			slot = i;
		}
	}
	if (slot < 0) return mount_failed("too many ext4 volumes", 0, Error::TooMany);

	Volume& volume = g_volumes[slot];
	// lwext4 remembers a device by name and keeps the first struct pointer it
	// saw (v1.0.0 has no unregister call), so the names and the struct
	// addresses stay fixed per slot. Everything lwext4 mutates while mounted
	// (refcount, block cache, back-pointer) is reset below before each mount,
	// and ext4_mount()/ext4_umount() release their mount-table entry on every
	// failure path (see the Zanop note in src/fs/ext4/ext4.c).
	slot_name(volume.dev_name, "zd", slot, "");
	slot_name(volume.mount_point, "/z", slot, "/");
	volume.device_id = device_id;
	volume.journal = false;
	volume.read_only = read_only;
	volume.cursor_open = false;
	volume.cursor_next = 0;

	volume.iface.open = bdev_open;
	volume.iface.bread = bdev_read;
	volume.iface.bwrite = bdev_write;
	volume.iface.close = bdev_close;
	volume.iface.lock = bdev_lock;
	volume.iface.unlock = bdev_unlock;
	volume.iface.ph_bsize = device->sector_size;
	volume.iface.ph_bcnt = device->sector_count;
	volume.iface.ph_bbuf = volume.window;
	volume.iface.ph_refctr = 0;
	volume.iface.bread_ctr = 0;
	volume.iface.bwrite_ctr = 0;

	volume.bdev.bdif = &volume.iface;
	volume.bdev.part_offset = 0;
	volume.bdev.part_size = device->sector_count * device->sector_size;
	volume.bdev.bc = nullptr;                  // lwext4 allocates the block cache itself
	volume.bdev.lg_bsize = device->sector_size;
	volume.bdev.lg_bcnt = device->sector_count;
	volume.bdev.cache_write_back = 0;
	volume.bdev.fs = nullptr;

	int result = ext4_device_register(&volume.bdev, nullptr, volume.dev_name);
	if (result != EOK) return mount_failed("device register", result, map_errno(result));
	result = ext4_mount(volume.dev_name, volume.mount_point, read_only);
	if (result != EOK) return mount_failed("mount", result, map_errno(result));

	if (read_only) {
		// Without a journal replay lwext4 would serve the pre-crash metadata
		// with no warning, so a volume that needs recovery is refused here.
		struct ext4_sblock* sb = nullptr;
		if (ext4_get_sblock(volume.mount_point, &sb) != EOK ||
		    ext4_sb_feature_incom(sb, EXT4_FINCOM_RECOVER)) {
			ext4_umount(volume.mount_point);
			return mount_failed("needs journal recovery (read-only)", 0, Error::ReadOnly);
		}
	} else {
		// Replay a dirty journal before touching the volume, then journal writes.
		// ext2 volumes and ext4 volumes made without a journal have none:
		// lwext4 answers ENOTSUP to ext4_recover() for them, which must not
		// stop the mount.
		struct ext4_sblock* sb = nullptr;
		const bool has_journal = ext4_get_sblock(volume.mount_point, &sb) == EOK &&
		                         ext4_sb_feature_com(sb, EXT4_FCOM_HAS_JOURNAL);
		if (has_journal) {
			result = ext4_recover(volume.mount_point);
			if (result != EOK) {
				ext4_umount(volume.mount_point);
				return mount_failed("journal recovery", result, map_errno(result));
			}
			result = ext4_journal_start(volume.mount_point);
			if (result != EOK) {
				ext4_umount(volume.mount_point);
				return mount_failed("journal start", result, map_errno(result));
			}
			volume.journal = true;
		}
	}
	volume.used = true;
	*fs = &volume;
	g_last_mount.code = 0;
	g_last_mount.stage = "";
	return Error::Ok;
}

Error ext_unmount(void* fs) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	// Flush, stop the journal (clears needs_recovery), then ext4_umount()
	// writes the superblock with its free counts and the clean state.
	Error first = Error::Ok;
	if (volume->bdev.bc != nullptr) first = map_errno(ext4_block_cache_flush(&volume->bdev));
	if (volume->journal) {
		const int stopped = ext4_journal_stop(volume->mount_point);
		if (stopped != EOK && first == Error::Ok) first = map_errno(stopped);
		volume->journal = false;
	}
	const int result = ext4_umount(volume->mount_point);
	volume->used = false;                      // the slot is reusable either way
	if (result != EOK && first == Error::Ok) first = map_errno(result);
	return first;
}

// ---- metadata and directories ---------------------------------------------

Error ext_stat(void* fs, const char* path, VFS::Stat& out) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found != Error::Ok) return found;
	out.size = info.size;
	out.mode = info.mode;
	out.uid = info.uid;
	out.gid = info.gid;
	out.is_directory = info.directory;
	return Error::Ok;
}

Error ext_readdir(void* fs, const char* path, size_t index, VFS::DirEntry& out) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;

	const bool resume = volume->cursor_open && volume->cursor_next == index &&
	                    strcmp(volume->cursor_path, path) == 0;
	if (!resume) {
		drop_cursor(*volume);
		NodeInfo info;
		const Error found = stat_node(*volume, path, info);
		if (found != Error::Ok) return found;
		if (!info.directory) return Error::NotDirectory;
		if (strlen(path) >= sizeof(volume->cursor_path)) return Error::Invalid;
		char ext_path[EXT_PATH];
		if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
		const int opened = ext4_dir_open(&volume->dir, ext_path);
		if (opened != EOK) return map_errno(opened);
		volume->cursor_open = true;
		copy_text(volume->cursor_path, sizeof(volume->cursor_path), path);
		volume->cursor_next = 0;
	}

	for (;;) {
		const ext4_direntry* entry = ext4_dir_entry_next(&volume->dir);
		if (entry == nullptr) { drop_cursor(*volume); return Error::NotFound; }   // past the end
		if (entry->inode == 0) continue;
		const size_t length = entry->name_length;
		if (length == 0) continue;
		if (length == 1 && entry->name[0] == '.') continue;
		if (length == 2 && entry->name[0] == '.' && entry->name[1] == '.') continue;
		if (length >= sizeof(out.name)) continue;   // never hand out a cut-off name

		for (size_t i = 0; i < length; ++i) out.name[i] = static_cast<char>(entry->name[i]);
		out.name[length] = '\0';
		if (entry->inode_type == EXT4_DE_DIR) {
			out.is_directory = true;
		} else if (entry->inode_type == EXT4_DE_UNKNOWN) {
			// Volumes without the filetype feature: ask the inode instead.
			out.is_directory = false;
			char child[VFS::PATH_MAX_LEN];
			const size_t base = strlen(path);
			const size_t separator = is_root(path) ? 0 : 1;
			if (base + separator + length < sizeof(child)) {
				copy_text(child, sizeof(child), path);
				if (separator != 0) child[base] = '/';
				for (size_t i = 0; i <= length; ++i) child[base + separator + i] = out.name[i];
				NodeInfo info;
				if (stat_node(*volume, child, info) == Error::Ok) out.is_directory = info.directory;
			}
		} else {
			out.is_directory = false;
		}
		volume->cursor_next = volume->cursor_next + 1;
		if (volume->cursor_next - 1 < index) continue;   // fresh scan: skip to the requested index
		return Error::Ok;
	}
}

// ---- file data -------------------------------------------------------------

Error ext_read(void* fs, const char* path, VFS::u64 offset, void* buffer, size_t length,
               size_t& transferred) {
	transferred = 0;
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found != Error::Ok) return found;
	if (info.directory) return Error::IsDirectory;
	if (offset >= info.size || length == 0) return Error::Ok;   // at or past EOF

	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	ext4_file file;
	int result = ext4_fopen2(&file, ext_path, O_RDONLY);
	if (result != EOK) return map_errno(result);
	result = ext4_fseek(&file, offset, SEEK_SET);
	if (result == EOK) {
		size_t got = 0;
		result = ext4_fread(&file, buffer, length, &got);
		transferred = got;
	}
	const int closed = ext4_fclose(&file);
	if (result != EOK) return map_errno(result);
	return map_errno(closed);
}

Error write_file(Volume& volume, const char* path, VFS::u64 offset, const void* data, size_t length,
                 size_t& transferred);

// Creating a file takes several lwext4 calls (open with O_CREAT, chmod, the
// writes); committed one by one, a crash between them left an empty file
// behind. They go into one journal transaction instead, so the write appears
// whole or not at all.
Error ext_write(void* fs, const char* path, VFS::u64 offset, const void* data, size_t length,
                size_t& transferred) {
	transferred = 0;
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	ext4_trans_group_begin(volume->mount_point);
	const Error status = write_file(*volume, path, offset, data, length, transferred);
	const int committed = ext4_trans_group_end(volume->mount_point);
	if (status == Error::Ok && committed != EOK) return map_errno(committed);
	return status;
}

Error write_file(Volume& volume_ref, const char* path, VFS::u64 offset, const void* data, size_t length,
                 size_t& transferred) {
	Volume* volume = &volume_ref;

	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found == Error::Ok && info.directory) return Error::IsDirectory;
	if (found != Error::Ok && found != Error::NotFound) return found;
	if (found == Error::NotFound) {
		const Error parent = check_parent(*volume, path);
		if (parent != Error::Ok) return parent;
	}

	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	ext4_file file;
	int result = ext4_fopen2(&file, ext_path, O_RDWR | O_CREAT);
	if (result != EOK) return map_errno(result);
	if (found == Error::NotFound) ext4_chmod(ext_path, NEW_FILE_MODE);

	// ext4_fseek() cannot go past EOF, so a gap is filled with zeros first.
	const uint64_t size = ext4_fsize(&file);
	Error status = Error::Ok;
	if (offset > size) {
		result = ext4_fseek(&file, size, SEEK_SET);
		if (result == EOK) status = write_zeros(&file, offset - size);
		else status = map_errno(result);
	} else {
		result = ext4_fseek(&file, offset, SEEK_SET);
		if (result != EOK) status = map_errno(result);
	}
	if (status == Error::Ok && length != 0) {
		size_t written = 0;
		result = ext4_fwrite(&file, data, length, &written);
		transferred = written;
		if (result != EOK) status = map_errno(result);
		else if (written != length) status = Error::NoSpace;   // volume full
	}
	const int closed = ext4_fclose(&file);
	if (status != Error::Ok) {
		// Do not leave behind the empty file this call just created (the open
		// above is the only thing that can have created it). A partial write
		// to a file that already existed is not rolled back: lwext4 has no
		// transaction around fwrite, and the caller sees the error and the
		// short `transferred` count.
		// If the removal fails too, the original error is still the one to report.
		if (found == Error::NotFound) ext4_fremove(ext_path);
		return status;
	}
	return map_errno(closed);
}

Error ext_truncate(void* fs, const char* path, VFS::u64 size) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found != Error::Ok) return found;
	if (info.directory) return Error::IsDirectory;

	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	ext4_file file;
	int result = ext4_fopen2(&file, ext_path, O_RDWR);
	if (result != EOK) return map_errno(result);

	Error status = Error::Ok;
	const uint64_t current = ext4_fsize(&file);
	if (size < current) {
		result = ext4_ftruncate(&file, size);
		if (result != EOK) status = map_errno(result);
	} else if (size > current) {
		result = ext4_fseek(&file, current, SEEK_SET);
		if (result == EOK) status = write_zeros(&file, size - current);
		else status = map_errno(result);
	}
	const int closed = ext4_fclose(&file);
	if (status != Error::Ok) return status;
	return map_errno(closed);
}

Error ext_mkdir(void* fs, const char* path) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	if (is_root(path)) return Error::Exists;
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	// lwext4 reports an existing name through the open it does first; check
	// here so the result is Exists whatever the existing node is.
	NodeInfo info;
	if (stat_node(*volume, path, info) == Error::Ok) return Error::Exists;
	const Error parent = check_parent(*volume, path);
	if (parent != Error::Ok) return parent;
	return map_errno(ext4_dir_mk(ext_path));
}

Error ext_unlink(void* fs, const char* path) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found != Error::Ok) return found;
	if (info.directory) return Error::IsDirectory;
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	return map_errno(ext4_fremove(ext_path));
}

Error ext_rmdir(void* fs, const char* path) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	if (is_root(path)) return Error::Invalid;
	NodeInfo info;
	const Error found = stat_node(*volume, path, info);
	if (found != Error::Ok) return found;
	if (!info.directory) return Error::NotDirectory;

	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	// ext4_dir_rm() is recursive; the VFS contract is "empty directories only".
	// Count raw entries: readdir hides names too long for VFS::DirEntry, which
	// would make a directory holding only such names look empty.
	bool empty = false;
	const Error checked = dir_is_empty(ext_path, empty);
	if (checked != Error::Ok) return checked;
	if (!empty) return Error::NotEmpty;
	return map_errno(ext4_dir_rm(ext_path));
}

// ---- metadata, space, sync -------------------------------------------------

Error ext_chmod(void* fs, const char* path, uint16_t mode) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	return map_errno(ext4_chmod(ext_path, mode & 0777));
}

Error ext_chown(void* fs, const char* path, uint16_t uid, uint16_t gid) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	// lwext4 only reads and writes the low 16 bits of an owner id; the high
	// halves live in osd2 and are left untouched by ext4_chown(). A file whose
	// owner uses them cannot be represented through the 16-bit VFS, and a
	// chown would store a mix of old and new bits, so refuse it.
	struct ext4_inode inode;
	uint32_t number = 0;
	const int filled = ext4_fill_raw_inode(ext_path, &number, &inode);
	if (filled != EOK) return map_errno(filled);
	if (inode.osd2.linux2.uid_high != 0 || inode.osd2.linux2.gid_high != 0) return Error::Unsupported;
	return map_errno(ext4_chown(ext_path, uid, gid));
}

Error ext_statfs(void* fs, VFS::FsInfo& out) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	struct ext4_mount_stats stats;
	const int result = ext4_mount_point_stats(volume->mount_point, &stats);
	if (result != EOK) return map_errno(result);
	out.total_bytes = stats.blocks_count * stats.block_size;
	out.free_bytes = stats.free_blocks_count * stats.block_size;
	return Error::Ok;
}

// ---- extended attributes ---------------------------------------------------
// lwext4 resolves the path; zanop_ext4_xattr.c (via ext4.c) does the rest.

Error map_xattr_errno(int code) {
	switch (code) {
	case ENODATA: return Error::NoAttribute;
	case ERANGE: return Error::Range;
	default: return map_errno(code);
	}
}

size_t name_length(const char* name) {
	size_t length = 0;
	while (name[length] != '\0') ++length;
	return length;
}

Error ext_getxattr(void* fs, const char* path, const char* name, void* buffer, size_t capacity,
                   size_t& size) {
	size = 0;
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	size_t full = 0;
	const int result = ext4_getxattr(ext_path, name, name_length(name), buffer, capacity, &full);
	if (result == EOK || result == ERANGE) size = full;
	return map_xattr_errno(result);
}

Error ext_setxattr(void* fs, const char* path, const char* name, const void* value, size_t size,
                   uint32_t flags) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	int mode = 0;
	if (flags & VFS::XATTR_CREATE) mode = ZANOP_XATTR_CREATE;
	if (flags & VFS::XATTR_REPLACE) mode = ZANOP_XATTR_REPLACE;
	return map_xattr_errno(ext4_setxattr_flags(ext_path, name, name_length(name), value, size, mode));
}

Error ext_listxattr(void* fs, const char* path, char* buffer, size_t capacity, size_t& size) {
	size = 0;
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	size_t full = 0;
	const int result = ext4_listxattr(ext_path, buffer, capacity, &full);
	if (result == EOK || result == ERANGE) size = full;
	return map_xattr_errno(result);
}

Error ext_removexattr(void* fs, const char* path, const char* name) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	drop_cursor(*volume);
	char ext_path[EXT_PATH];
	if (!to_ext_path(*volume, path, ext_path, sizeof(ext_path))) return Error::Invalid;
	return map_xattr_errno(ext4_removexattr(ext_path, name, name_length(name)));
}

// The block cache runs write-through (cache_write_back stays 0) and every
// journalled operation commits before it returns, so normally nothing is
// dirty; flushing anyway keeps sync honest if write-back is ever switched on.
// The superblock (free counts, clean state) only reaches the disk at unmount.
Error ext_sync(void* fs) {
	Volume* volume = volume_of(fs);
	if (volume == nullptr) return Error::Invalid;
	if (volume->bdev.bc == nullptr) return Error::Ok;
	return map_errno(ext4_block_cache_flush(&volume->bdev));
}

// ---- format ------------------------------------------------------------------
// mkfs gets its own lwext4 block device: it is never registered with lwext4 by
// name and never mounted, so it does not take one of the two volume slots.

int g_format_device = -1;
uint8_t g_format_window[MAX_SECTOR];

int format_read(struct ext4_blockdev*, void* buffer, uint64_t block, uint32_t count) {
	if (count == 0) return EOK;
	return VFS::device_read(g_format_device, block, count, static_cast<uint8_t*>(buffer)) ? EOK : EIO;
}

int format_write(struct ext4_blockdev*, const void* buffer, uint64_t block, uint32_t count) {
	if (count == 0) return EOK;
	return VFS::device_write(g_format_device, block, count, static_cast<const uint8_t*>(buffer)) ? EOK : EIO;
}

} // namespace

Error format(int device_id, const VFS::u8* uuid, VFS::u64 size_bytes) {
	const VFS::BlockDevice* device = VFS::block_device(device_id);
	if (device == nullptr) return Error::NoDevice;
	if (device->read_only) return Error::ReadOnly;
	if (device->sector_size == 0 || device->sector_size > MAX_SECTOR ||
	    (device->sector_size & (device->sector_size - 1)) != 0) return Error::Unsupported;
	for (const Volume& volume : g_volumes) {
		if (volume.used && volume.device_id == device_id) return Error::Busy;
	}

	struct ext4_blockdev_iface iface;
	memset(&iface, 0, sizeof(iface));
	iface.open = bdev_open;
	iface.bread = format_read;
	iface.bwrite = format_write;
	iface.close = bdev_close;
	iface.lock = bdev_lock;
	iface.unlock = bdev_unlock;
	iface.ph_bsize = device->sector_size;
	iface.ph_bcnt = device->sector_count;
	iface.ph_bbuf = g_format_window;

	struct ext4_blockdev bdev;
	memset(&bdev, 0, sizeof(bdev));
	bdev.bdif = &iface;
	bdev.part_offset = 0;
	bdev.part_size = device->sector_count * device->sector_size;

	struct ext4_mkfs_info info;
	memset(&info, 0, sizeof(info));
	info.journal = 1;
	if (size_bytes != 0 && size_bytes < bdev.part_size) info.len = size_bytes;
	if (uuid != nullptr) {
		for (size_t i = 0; i < sizeof(info.uuid); ++i) info.uuid[i] = uuid[i];
	}
	g_format_device = device_id;
	// The ext4_fs argument is unused by the Zanop mkfs (and is several KiB).
	const int result = ext4_mkfs(nullptr, &bdev, &info, F_SET_EXT4);
	g_format_device = -1;
	return map_errno(result);
}

const VFS::FsOps ops = {
	"ext4",
	ext_probe,
	ext_mount,
	ext_unmount,
	ext_stat,
	ext_readdir,
	ext_read,
	ext_write,
	ext_truncate,
	ext_mkdir,
	ext_unlink,
	ext_rmdir,
	ext_chmod,
	ext_chown,
	ext_statfs,
	ext_sync,
	ext_getxattr,
	ext_setxattr,
	ext_listxattr,
	ext_removexattr,
};

Error volume_stats(int device_id, VolumeStats& out) {
	for (Volume& volume : g_volumes) {
		if (!volume.used || volume.device_id != device_id) continue;
		struct ext4_mount_stats stats;
		const int result = ext4_mount_point_stats(volume.mount_point, &stats);
		if (result != EOK) return map_errno(result);
		out.block_size = stats.block_size;
		out.blocks_total = stats.blocks_count;
		out.blocks_free = stats.free_blocks_count;
		out.inodes_total = stats.inodes_count;
		out.inodes_free = stats.free_inodes_count;
		out.group_count = stats.block_group_count;
		out.journal = volume.journal;
		out.read_only = volume.read_only;
		for (size_t i = 0; i < 16; ++i) out.volume_name[i] = stats.volume_name[i];
		out.volume_name[16] = '\0';
		return Error::Ok;
	}
	return Error::NotFound;
}

MountDiagnostic last_mount_diagnostic() { return g_last_mount; }

void register_driver() {
	if (g_registered) return;
	if (VFS::register_filesystem(&ops) == Error::Ok) g_registered = true;
}

} // namespace Ext4Vfs
} // namespace FS
