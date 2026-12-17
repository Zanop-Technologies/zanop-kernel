// Filesystem front-end for Zanop OS: a thin wrapper over the VFS (vfs.hpp).
//
// The public FS:: API from fs.hpp is unchanged, so the shell, POSIX layer,
// installer and auth storage keep working. Storage is registered with the VFS
// as block devices (blockdev.cpp) and the root volume is mounted through the
// FatFs driver (fatfs_vfs.cpp): FAT16 with its boot sector at LBA 1 of the
// first disk that carries one, or of the RAM disk when there is none.
//
// What stays here, on purpose:
//   - Bastion's checks (root immutability, sealed paths) -- see bastion.hpp
//   - the protected /system tree
//   - the 47-character path limit the FS:: API has always had
// Everything else is a one-to-one mapping onto VFS calls.
//
// FatFs limitations that still apply: no permissions model on disk
// (chmod/chown live in memory), and a single mounted FAT volume.

#include "fs.hpp"
#include "bastion.hpp"
#include "blockdev.hpp"
#include "fatfs_vfs.hpp"
#include "vfs.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/vga.hpp"
#include "../memory/allocator.hpp"

// ---- ext4 (opt-in, `make EXT4=1`) ------------------------------------------
// The lwext4 port is unfinished and not part of the default build. With it
// enabled, FS::init() still tries to bring ext4 up first; the file operations
// below do not use it yet (a follow-up turns lwext4 into a VFS driver).
#ifndef ZANOP_EXT4_ENABLED
#define ZANOP_EXT4_ENABLED 0
#endif
#if ZANOP_EXT4_ENABLED
#include "ext4_adapter.hpp"
#include "ext4/zanop_ext4_shim.h"
#include "ext4/ext4.h"
#include "ext4/ext4_mkfs.h"
#include "ext4/ext4_blockdev.h"
#include "ext4/ext4_bcache.h"
#endif

namespace {

constexpr size_t NAME_SIZE = 48;                       // longest FS:: path + NUL
constexpr size_t RAM_DEVICE = FS::BlockDevices::RAM_DEVICE;

#if ZANOP_EXT4_ENABLED
constexpr uint32_t EXT4_START_LBA = 2048;   // 1 MiB in, classic partition align
constexpr const char* EXT4_DEVICE_NAME = "zanopda1";
constexpr const char* EXT4_MOUNT_POINT = "/";
struct ext4_bcache ext4_bcache_obj;
bool ext4_tried = false;
#endif
bool ext4_active = false;

size_t active_device = 0;                              // legacy id: ATA index or RAM_DEVICE

bool root_mounted() {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.target[0] == '/' && info.target[1] == '\0') return true;
	}
	return false;
}

// VFS block-device id behind the "/" mount, or -1.
int root_volume() {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.target[0] == '/' && info.target[1] == '\0') return info.device_id;
	}
	return -1;
}

void copy_string(char* destination, size_t capacity, const char* source) {
	if (capacity == 0) return;
	size_t index = 0;
	while (index + 1 < capacity && source[index] != '\0') {
		destination[index] = source[index];
		++index;
	}
	destination[index] = '\0';
}

size_t string_length(const char* text) {
	size_t length = 0;
	while (text[length] != '\0') ++length;
	return length;
}

bool equal_name(const char* left, const char* right) {
	return strcmp(left, right) == 0;
}

// Turns an FS:: path into the absolute path the VFS wants. A missing leading
// slash is added (reads have always accepted "name" for "/name"); paths of
// NAME_SIZE characters or more and paths containing backslashes are refused.
bool vfs_path(const char* path, char* out, size_t capacity) {
	if (path == nullptr || capacity < NAME_SIZE + 1) return false;
	const size_t length = string_length(path);
	if (length >= NAME_SIZE) return false;
	size_t used = 0;
	if (path[0] != '/') out[used++] = '/';
	for (size_t index = 0; index < length; ++index) {
		if (path[index] == '\\') return false;
		out[used++] = path[index];
	}
	out[used] = '\0';
	return true;
}

bool is_root_path(const char* path) {
	return path[0] == '/' && path[1] == '\0';
}

// True for /system and everything below it, after the VFS has collapsed "//",
// "." and ".." so those spellings cannot step around the check.
bool is_system_path(const char* normalized) {
	if (equal_name(normalized, "/system")) return true;
	static const char prefix[] = "/system/";
	for (size_t index = 0; index < sizeof(prefix) - 1; ++index) {
		if (normalized[index] != prefix[index]) return false;
	}
	return true;
}

bool normalized(const char* path, char* out, size_t capacity) {
	char raw[NAME_SIZE + 1];
	if (!vfs_path(path, raw, sizeof(raw))) return false;
	return VFS::normalize_path(raw, out, capacity) == VFS::Error::Ok;
}

bool seed_system_tree() {
	static const char* const directories[] = {
		"/system", "/system/bin", "/system/apps", "/system/icons",
		"/system/fonts", "/system/engine", "/etc", "/var", "/temp", "/mnt",
		"/external", "/home", "/home/Desktop", "/home/Documents", "/home/Downloads",
		"/home/Pictures", "/home/Videos", "/home/Music"
	};
	for (const char* directory : directories) {
		if (!FS::create_directory(directory)) return false;
	}
	return true;
}

// Names that do not fit FS::DirectoryEntry (NAME_SIZE) are skipped rather than
// handed out truncated, so every name returned really exists on the volume.
bool fits(const VFS::DirEntry& entry) { return string_length(entry.name) < NAME_SIZE; }

// The `wanted`-th entry of `path` whose name fits; files only when `files_only`.
bool nth_entry(const char* path, size_t wanted, bool files_only, VFS::DirEntry& entry) {
	for (size_t index = 0;; ++index) {
		if (VFS::readdir(path, index, entry) != VFS::Error::Ok) return false;
		if (!fits(entry) || (files_only && entry.is_directory)) continue;
		if (wanted == 0) return true;
		--wanted;
	}
}

// Replaces the "/" mount with `volume`. When the new mount fails the previous
// root is mounted again, so a failed switch never leaves the system without one.
bool switch_root(int volume, size_t device_id) {
	const int previous = root_volume();
	if (previous >= 0 && VFS::unmount("/") != VFS::Error::Ok) return false;
	if (VFS::mount(volume, "/") == VFS::Error::Ok) {
		active_device = device_id;
		return true;
	}
	if (previous >= 0) VFS::mount(previous, "/");
	return false;
}

} // namespace

namespace FS {

#if ZANOP_EXT4_ENABLED
bool try_mount_ext4(size_t device_id) {
	if (ext4_tried) return false;
	ext4_tried = true;

	struct ext4_blockdev* bd = Ext4::acquire(device_id, EXT4_START_LBA);
	if (bd == nullptr) return false;

	int r = ext4_device_register(bd, &ext4_bcache_obj, EXT4_DEVICE_NAME);
	if (r != EOK) {
		Ext4::release(device_id);
		return false;
	}
	r = ext4_mount(EXT4_DEVICE_NAME, EXT4_MOUNT_POINT, false);
	if (r != EOK) {
		Ext4::release(device_id);
		return false;
	}

	ext4_active = true;
	active_device = device_id;
	return true;
}
#else
static bool try_mount_ext4(size_t) { return false; }
#endif

bool ext4_mounted() { return ext4_active; }

/**
 * Boot-time filesystem bring-up. Registers the disks and the FAT driver with
 * the VFS, mounts the first ATA disk that carries a volume (falling back to
 * the RAM disk), seeds the system tree and engages Bastion (see bastion.hpp).
 */
void init() {
	if (root_mounted()) VFS::unmount("/");
	ext4_active = false;
#if ZANOP_EXT4_ENABLED
	ext4_tried = false;
#endif
	BlockDevices::register_all();
	FatVfs::register_driver();
	// ext4 first (opt-in build); FAT otherwise.
	for (size_t index = 0; index < Drivers::ATA::device_count(); ++index) {
		if (try_mount_ext4(index)) break;
	}
	for (size_t index = 0; index < Drivers::ATA::device_count() && !root_mounted(); ++index) {
		if (mount(index)) break;
	}
	// No usable disk (none attached, or not formatted yet): keep the files in
	// RAM so saving and the folder tree still work. The installer can still
	// format a real disk, which replaces this volume.
	if (!root_mounted()) {
		format(RAM_DEVICE);
		try_mount_ext4(RAM_DEVICE);
	}
	seed_system_tree();   // also adds any folder an older disk is missing
	Bastion::engage();
}

// Writes a fresh FAT16 volume onto the device (FatVfs::format derives the FAT
// and cluster size from the target) and mounts it as the root.
bool format(size_t device_id) {
	BlockDevices::register_all();
	FatVfs::register_driver();
	const int volume = BlockDevices::volume_device(device_id);
	if (volume < 0) return false;
	// A sealed gate protects an existing root. The RAM fallback used when no
	// disk is attached has no root until it is formatted here at boot, so
	// formatting it while nothing is mounted is allowed; without this a live
	// CD with no disk never gets a filesystem at all.
	const bool first_ram_volume = (device_id == RAM_DEVICE) && !is_mounted();
	if (Bastion::root_immutable() && !first_ram_volume) return false;   // sealed volume
	if (root_volume() == volume) {
		// Re-formatting the mounted volume itself: it has to be released first.
		// If the format or the remount fails, put the old volume back so the
		// system is never left without a root.
		const size_t previous_device = active_device;
		if (VFS::unmount("/") != VFS::Error::Ok) return false;
		if (!FatVfs::format(volume) || !switch_root(volume, device_id)) {
			if (VFS::mount(volume, "/") == VFS::Error::Ok) active_device = previous_device;
			return false;
		}
	} else {
		// Format the other device while the current root stays usable, then
		// switch; a failed format or mount leaves the old root in place.
		if (!FatVfs::format(volume) || !switch_root(volume, device_id)) return false;
	}
	return seed_system_tree();
}

// Mounts the legacy volume window of the device as "/", replacing whatever
// was mounted there (and restoring it if the new volume cannot be mounted).
bool mount(size_t device_id) {
	BlockDevices::register_all();
	FatVfs::register_driver();
	const int volume = BlockDevices::volume_device(device_id);
	if (volume < 0) return false;
	return switch_root(volume, device_id);   // probes every driver
}

bool is_mounted() { return root_mounted(); }

bool is_ram_backed() { return root_mounted() && active_device == RAM_DEVICE; }

size_t mounted_device() { return active_device; }

uint64_t free_bytes() {
	VFS::FsInfo info;
	if (VFS::statfs("/", info) != VFS::Error::Ok) return 0;
	return info.free_bytes;
}

size_t file_count() {
	size_t count = 0;
	VFS::DirEntry entry;
	for (size_t index = 0; VFS::readdir("/", index, entry) == VFS::Error::Ok; ++index) {
		if (!entry.is_directory && fits(entry)) ++count;
	}
	return count;
}

const char* file_name(size_t index) {
	static char return_buffer[NAME_SIZE];
	VFS::DirEntry entry;
	if (!nth_entry("/", index, true, entry)) return nullptr;
	copy_string(return_buffer, sizeof(return_buffer), entry.name);
	return return_buffer;
}

bool is_directory(const char* path) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs))) return false;
	if (is_root_path(vfs)) return true;                      // "/" is a directory
	VFS::Stat info;
	return VFS::stat(vfs, info) == VFS::Error::Ok && info.is_directory;
}

bool create_directory(const char* path) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs))) return false;
	if (is_root_path(vfs)) return true;                      // "/" always exists
	if (is_directory(vfs)) return true;
	const VFS::Error result = VFS::mkdir(vfs);
	return result == VFS::Error::Ok || result == VFS::Error::Exists;
}

size_t directory_entry_count(const char* path) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs)) || !is_directory(vfs)) return 0;
	size_t count = 0;
	VFS::DirEntry entry;
	for (size_t index = 0; VFS::readdir(vfs, index, entry) == VFS::Error::Ok; ++index) {
		if (fits(entry)) ++count;
	}
	return count;
}

bool directory_entry(const char* path, size_t requested_index, DirectoryEntry& entry) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs)) || !is_directory(vfs)) return false;
	VFS::DirEntry found;
	if (!nth_entry(vfs, requested_index, false, found)) return false;
	copy_string(entry.name, sizeof(entry.name), found.name);
	entry.is_directory = found.is_directory;
	return true;
}

static bool remove_file_internal(const char* path, bool allow_system) {
	if (path == nullptr) return false;
	if (Bastion::root_immutable() || Bastion::path_sealed(path)) return false;
	char vfs[NAME_SIZE + 1];
	if (!normalized(path, vfs, sizeof(vfs)) || is_root_path(vfs)) return false;
	// Bastion hashes the exact spelling, so also ask about the canonical one the
	// VFS will act on; "/a/../P", "//P" and "P" must not dodge a sealed "/P".
	if (Bastion::path_sealed(vfs)) return false;
	if (!allow_system && is_system_path(vfs)) return false;
	return VFS::unlink(vfs) == VFS::Error::Ok;
}

bool remove_file(const char* path) { return remove_file_internal(path, false); }
bool remove_file_force(const char* path) { return remove_file_internal(path, true); }

bool remove_directory(const char* path) {
	if (path == nullptr) return false;
	if (Bastion::root_immutable() || Bastion::path_sealed(path)) return false;
	char vfs[NAME_SIZE + 1];
	if (!normalized(path, vfs, sizeof(vfs)) || is_root_path(vfs)) return false;   // cannot remove "/"
	if (Bastion::path_sealed(vfs)) return false;             // canonical spelling, see remove_file
	if (is_system_path(vfs)) return false;
	return VFS::rmdir(vfs) == VFS::Error::Ok;                // refuses non-empty dirs
}

bool create_file(const char* name, const char* content) {
	if (name == nullptr || content == nullptr) return false;
	return write_file(name, reinterpret_cast<const uint8_t*>(content), string_length(content));
}

// Largest old file write_file() keeps a rollback copy of (the kernel heap is small).
static constexpr size_t MAX_BACKUP = 16 * 1024;

// Replaces the whole file (creating it when needed).
bool write_file(const char* name, const uint8_t* data, size_t size) {
	if (!is_mounted() || name == nullptr || (data == nullptr && size != 0) ||
	    size > 0xFFFFFFFFu) return false;
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(name, vfs, sizeof(vfs)) || is_root_path(vfs)) return false;

	VFS::Stat info;
	const VFS::Error found = VFS::stat(vfs, info);
	if (found == VFS::Error::Ok && info.is_directory) return false;
	if (found != VFS::Error::Ok && found != VFS::Error::NotFound) return false;
	const bool existed = found == VFS::Error::Ok;

	// Keep a copy of the old content (when memory allows) so a write that fails
	// part-way -- including an overwrite that is not longer than the old file --
	// can put the file back exactly as it was.
	uint8_t* backup = nullptr;
	size_t backup_size = 0;
	if (existed && info.size > 0 && info.size <= MAX_BACKUP) {
		backup = static_cast<uint8_t*>(Memory::allocate(static_cast<size_t>(info.size), 1));
		size_t got = 0;
		if (backup != nullptr &&
		    VFS::read(vfs, 0, backup, static_cast<size_t>(info.size), got) == VFS::Error::Ok &&
		    got == info.size) {
			backup_size = got;
		} else if (backup != nullptr) {
			Memory::deallocate(backup);
			backup = nullptr;
		}
	}

	// Write first, cut the old tail afterwards: a failed write never empties a
	// file that was fine before.
	size_t written = 0;
	bool ok = VFS::write(vfs, 0, data, size, written) == VFS::Error::Ok && written == size;
	if (ok && existed && info.size > size) ok = VFS::truncate(vfs, size) == VFS::Error::Ok;
	if (!ok && existed) {
		// Restore: old bytes back, then cut anything the failed write appended.
		size_t restored = 0;
		if (backup != nullptr) VFS::write(vfs, 0, backup, backup_size, restored);
		if (size > info.size) VFS::truncate(vfs, info.size);
	}
	if (backup != nullptr) Memory::deallocate(backup);
	return ok;
}

const char* read_file(const char* name) {
	static char text_buffer[256];
	size_t bytes_read = 0;
	if (!read_file(name, reinterpret_cast<uint8_t*>(text_buffer), sizeof(text_buffer) - 1,
	               bytes_read)) {
		return nullptr;
	}
	text_buffer[bytes_read] = '\0';
	return text_buffer;
}

bool read_file(const char* name, uint8_t* buffer, size_t capacity, size_t& bytes_read) {
	bytes_read = 0;
	if (!is_mounted() || name == nullptr || buffer == nullptr) return false;
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(name, vfs, sizeof(vfs)) || is_root_path(vfs)) return false;
	VFS::Stat info;
	if (VFS::stat(vfs, info) != VFS::Error::Ok || info.is_directory || info.size > capacity) {
		return false;
	}
	size_t got = 0;
	if (VFS::read(vfs, 0, buffer, static_cast<size_t>(info.size), got) != VFS::Error::Ok ||
	    got != info.size) {
		return false;
	}
	bytes_read = got;
	return true;
}

bool file_size(const char* name, size_t& size) {
	size = 0;
	if (!is_mounted() || name == nullptr) return false;
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(name, vfs, sizeof(vfs)) || is_root_path(vfs)) return false;
	VFS::Stat info;
	if (VFS::stat(vfs, info) != VFS::Error::Ok || info.is_directory) return false;
	size = static_cast<size_t>(info.size);
	return true;
}

bool stat_metadata(const char* path, uint16_t& uid, uint16_t& gid, uint16_t& mode) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs))) return false;
	VFS::Stat info;
	if (VFS::stat(vfs, info) == VFS::Error::Ok) {
		uid = info.uid;
		gid = info.gid;
		mode = info.mode;
		return true;
	}
	uid = 0; gid = 0;                                        // default metadata
	mode = is_root_path(vfs) ? 0755 : 0644;
	return true;
}

bool chmod(const char* path, uint16_t mode) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs))) return false;
	return VFS::chmod(vfs, static_cast<uint16_t>(mode & 0777)) == VFS::Error::Ok;
}

bool chown(const char* path, uint16_t uid, uint16_t gid) {
	char vfs[NAME_SIZE + 1];
	if (!vfs_path(path, vfs, sizeof(vfs))) return false;
	return VFS::chown(vfs, uid, gid) == VFS::Error::Ok;
}

void list_files() {
	VFS::DirEntry entry;
	for (size_t index = 0; VFS::readdir("/", index, entry) == VFS::Error::Ok; ++index) {
		VGA::println(entry.is_directory ? "[dir] " : entry.name);
	}
}

} // namespace FS
