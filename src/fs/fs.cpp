// Filesystem front-end for Zanop OS, backed by FatFs (src/fs/fatfs/).
//
// The public FS:: API from fs.hpp is unchanged, so the shell, POSIX layer
// and installer keep working; the legacy ZANFS flat directory format is
// gone. FAT lives at LBA 1 of the first ATA disk (sector 0 stays free for
// the boot sector chain); f_mkfs is disabled, so format() fakes a volume
// by hand and mkfs is done on the host with mtools/mkfs.vfat.
//
// Limitations imposed by the FatFs configuration (ffconf.h): 8.3 names
// only, no permissions model on disk (chmod/chown affect the cached
// entries only), and single-volume.

#include "fs.hpp"
#include "bastion.hpp"
#include "ext4_adapter.hpp"
#include "ext4/zanop_ext4_shim.h"
#include "ext4/ext4.h"
#include "ext4/ext4_mkfs.h"
#include "ext4/ext4_blockdev.h"
#include "ext4/ext4_bcache.h"
#include "../drivers/vga.hpp"
#include "../drivers/ata.hpp"
#include "../memory/allocator.hpp"
// C++ headers first; the extern "C" FatFs block comes after so its
// declarations keep C linkage without touching the allocator's operator
// new/delete (same pattern as diskio.cpp).
#include "fatfs/ff.h"
#include "fatfs/diskio.h"
#include "file_io.hpp"

namespace {

constexpr size_t MAX_FILES = 64;
constexpr size_t NAME_SIZE = 48;
constexpr uint32_t FATFS_START_LBA = 1;

// ---- ext4 (default filesystem) state -------------------------------------
// ext4 is the primary volume format; FAT remains available as a fallback
// for existing images. The lwext4 device is registered once per boot and
// the single lwext4 mountpoint is "/".
constexpr uint32_t EXT4_START_LBA = 2048;   // 1 MiB in, classic partition align
constexpr const char* EXT4_DEVICE_NAME = "zanopda1";
constexpr const char* EXT4_MOUNT_POINT = "/";
struct ext4_bcache ext4_bcache_obj;
bool ext4_tried = false;
bool ext4_active = false;

FATFS fatfs_volume;              // FatFs work area (win[512] + bookkeeping)
char  name_cache[MAX_FILES][NAME_SIZE] = {};
bool  name_used[MAX_FILES] = {};
uint16_t meta_uid[MAX_FILES] = {};
uint16_t meta_gid[MAX_FILES] = {};
uint16_t meta_mode[MAX_FILES] = {};
bool  mounted = false;
size_t active_device = 0;
uint16_t root_uid = 0;
uint16_t root_gid = 0;
uint16_t root_mode = 0755;
constexpr size_t RAM_DEVICE = DISKIO_RAM_DEVICE;   // used when no disk can be mounted

// Size and sector access for a real ATA disk or the RAM volume.
uint64_t device_sectors(size_t device) {
	if (device == RAM_DEVICE) return DISKIO_RAM_SECTORS;
	const Drivers::ATA::DeviceInfo* info = Drivers::ATA::device_info(device);
	return info == nullptr ? 0 : info->sectors;
}

bool device_write(size_t device, uint32_t lba, const uint8_t* sector) {
	if (device == RAM_DEVICE) return ramdisk_write(lba, 1, sector) != 0;
	return Drivers::ATA::write_sectors(device, lba, 1, sector);
}

void clear_bytes(void* memory, size_t size) {
	uint8_t* bytes = static_cast<uint8_t*>(memory);
	for (size_t index = 0; index < size; ++index) bytes[index] = 0;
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

// FatFs with FF_FS_RPATH=0 takes absolute paths only; "" is the volume root.
bool to_fat_path(const char* path, char* out, size_t capacity) {
	if (path == nullptr) return false;
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) {
		// Root -- FatFs wants "" (no leading slash).
		out[0] = '\0';
		return true;
	}
	if (length - start >= capacity) return false;
	for (size_t index = start; index < length; ++index) {
		if (path[index] == '\\') return false;
	}
	copy_string(out, capacity, path + start);
	return true;
}

bool is_system_path(const char* path) {
	if (equal_name(path, "/system")) return true;
	static const char prefix[] = "/system/";
	for (size_t index = 0; index < sizeof(prefix) - 1; ++index) {
		if (path[index] != prefix[index]) return false;
	}
	return true;
}

// Split "/a/b/c" into parent "/a/b" and final segment "c" (both FatFs-style,
// i.e. no leading slash needed for FatFs but kept readable here).
bool split_parent(const char* path, char* parent, size_t parent_capacity,
                  char* child, size_t child_capacity) {
	const size_t length = string_length(path);
	if (length == 0 || path[0] != '/') return false;
	size_t last_slash = length;
	while (last_slash > 0 && path[last_slash - 1] != '/') --last_slash;
	if (last_slash == 0) {
		copy_string(parent, parent_capacity, "/");
	} else {
		if (last_slash >= parent_capacity) return false;
		for (size_t index = 0; index < last_slash; ++index) parent[index] = path[index];
		parent[last_slash] = '\0';
		if (last_slash == 1) copy_string(parent, parent_capacity, "/");
	}
	const char* tail = path + last_slash;
	if (*tail == '\0') return false;
	copy_string(child, child_capacity, tail);
	return true;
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

} // namespace

namespace FS {

/**
 * Boot-time filesystem bring-up. Mounts the first ATA disk that carries a
 * volume (falling back to the RAM device), seeds the system tree and
 * engages Bastion (see bastion.hpp).
 */
// ---- ext4 (default filesystem) helpers ------------------------------------
//
// lwext4 is TEMPORARILY excluded from the Makefile build. ZANOP_EXT4_ENABLED
// (set by the Makefile when lwext4 is re-enabled) gates the mount path; with
// it off, try_mount_ext4() declines and FAT takes over unchanged.
#ifndef ZANOP_EXT4_ENABLED
#define ZANOP_EXT4_ENABLED 0
#endif

bool try_mount_ext4(size_t device_id) {
#if ZANOP_EXT4_ENABLED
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
	mounted = true;
	return true;
#else
	(void)device_id;
	return false;
#endif
}

bool ext4_mounted() { return ext4_active; }

void init() {
	clear_bytes(name_cache, sizeof(name_cache));
	clear_bytes(name_used, sizeof(name_used));
	root_uid = 0;
	root_gid = 0;
	root_mode = 0755;
	mounted = false;
	ext4_tried = false;
	ext4_active = false;
	// ext4 first (default filesystem); FAT only as fallback for older images.
	for (size_t index = 0; index < Drivers::ATA::device_count(); ++index) {
		if (try_mount_ext4(index)) break;
	}
	for (size_t index = 0; index < Drivers::ATA::device_count() && !mounted; ++index) {
		if (mount(index)) break;
	}
	// No usable disk (none attached, or not formatted yet): keep the files in
	// RAM so saving and the folder tree still work. The installer can still
	// format a real disk, which replaces this volume.
	if (!mounted) {
		format(RAM_DEVICE);
		try_mount_ext4(RAM_DEVICE);
	}
	seed_system_tree();   // also adds any folder an older disk is missing
	Bastion::engage();
}

// f_mkfs is disabled (FF_USE_MKFS 0), so format() writes a FAT16 volume by
// hand: one reserved (boot) sector, one FAT, a fixed root directory and a
// data area. FatFs validates the BPB against the volume size, so the FAT and
// cluster size have to be derived from the target instead of hardcoded --
// with 1 sector/cluster and a 32-sector FAT any target large enough for the
// installer failed to mount (FR_NO_FILESYSTEM).
bool format(size_t device_id) {
	const uint64_t sectors = device_sectors(device_id);
	if (sectors <= FATFS_START_LBA + 8) return false;
	// A sealed gate protects an existing root. The RAM fallback used when no
	// disk is attached has no root until it is formatted here at boot, so
	// formatting it while nothing is mounted is allowed; without this a live
	// CD with no disk never gets a filesystem at all.
	const bool first_ram_volume = (device_id == RAM_DEVICE) && !mounted;
	if (Bastion::root_immutable() && !first_ram_volume) return false;   // sealed volume
	active_device = device_id;
	mounted = false;

	if (sectors - FATFS_START_LBA > 0xFFFFFFFFull) return false;
	const uint32_t total = static_cast<uint32_t>(sectors - FATFS_START_LBA);

	const uint32_t root_sectors = 8;                       // 128 entries
	const uint32_t root_entries = root_sectors * 16;

	// Keep the cluster count inside FAT16's range by growing the cluster
	// size (power of two, at most 128 sectors = 64 KiB) as the disk grows.
	uint32_t cluster_sectors = 1;
	while (total / cluster_sectors > 64000u) {
		if (cluster_sectors >= 128u) return false;     // too large for FAT16
		cluster_sectors *= 2u;
	}

	// FAT size depends on the cluster count, which depends on the FAT size;
	// a few iterations converge because the size only ever grows.
	uint32_t fat_sectors = 1;
	uint32_t clusters = 0;
	for (;;) {
		if (total <= 1u + fat_sectors + root_sectors) return false;
		const uint32_t data_sectors = total - 1u - fat_sectors - root_sectors;
		clusters = data_sectors / cluster_sectors;
		const uint32_t entries = clusters + 2u;
		const uint32_t needed = (entries * 2u + 511u) / 512u;
		if (needed <= fat_sectors) break;
		fat_sectors = needed;
		if (fat_sectors >= 0x200000u) return false;    // FatFs' own limit
	}
	// 4085..65525 is the range FatFs classifies as FAT16.
	if (clusters <= 4085u || clusters > 65525u) return false;
	if (fat_sectors > 0xFFFFu) return false;

	uint8_t sector[512];
	// Boot sector (BPB).
	clear_bytes(sector, sizeof(sector));
	sector[0] = 0xEB; sector[1] = 0x3C; sector[2] = 0x90;   // jmp
	copy_string(reinterpret_cast<char*>(sector + 3), 8, "MSDOS5.0");
	const uint16_t bytes_per_sector = 512;
	const uint16_t reserved = 1;
	sector[11] = static_cast<uint8_t>(bytes_per_sector);
	sector[12] = static_cast<uint8_t>(bytes_per_sector >> 8);
	sector[13] = static_cast<uint8_t>(cluster_sectors);
	sector[14] = static_cast<uint8_t>(reserved);
	sector[15] = static_cast<uint8_t>(reserved >> 8);
	sector[16] = 1;                                        // one FAT
	sector[17] = static_cast<uint8_t>(root_entries);
	sector[18] = static_cast<uint8_t>(root_entries >> 8);
	const uint16_t total16 = total <= 0xFFFFu ? static_cast<uint16_t>(total) : 0;
	sector[19] = static_cast<uint8_t>(total16 & 0xFF);
	sector[20] = static_cast<uint8_t>((total16 >> 8) & 0xFF);
	sector[21] = 0xF8;                                     // media descriptor
	sector[22] = static_cast<uint8_t>(fat_sectors);
	sector[23] = static_cast<uint8_t>(fat_sectors >> 8);
	sector[24] = 63; sector[25] = 0;                       // sectors/track
	sector[26] = 16; sector[27] = 0;                       // heads
	// hidden sectors = FATFS_START_LBA (BPB starts at offset 28)
	sector[28] = static_cast<uint8_t>(FATFS_START_LBA);
	sector[29] = static_cast<uint8_t>(FATFS_START_LBA >> 8);
	sector[30] = static_cast<uint8_t>(FATFS_START_LBA >> 16);
	sector[31] = static_cast<uint8_t>(FATFS_START_LBA >> 24);
	// 32-bit total is only used when the 16-bit field is zero.
	const uint32_t total32 = total16 == 0 ? total : 0;
	sector[32] = static_cast<uint8_t>(total32);
	sector[33] = static_cast<uint8_t>(total32 >> 8);
	sector[34] = static_cast<uint8_t>(total32 >> 16);
	sector[35] = static_cast<uint8_t>(total32 >> 24);
	sector[36] = 0x80;                                     // drive number
	sector[38] = 0x29;                                     // extended boot signature
	sector[39] = 0x5A; sector[40] = 0x4E;                  // volume id "ZN"
	sector[41] = 0x41; sector[42] = 0x4E;
	copy_string(reinterpret_cast<char*>(sector + 43), 12, "ZANOP   FAT16");
	sector[510] = 0x55; sector[511] = 0xAA;
	if (!device_write(device_id, FATFS_START_LBA, sector)) return false;

	// Zero the FAT and root directory, then seed FAT[0]/FAT[1].
	clear_bytes(sector, sizeof(sector));
	for (uint32_t lba = FATFS_START_LBA + reserved;
	     lba < FATFS_START_LBA + reserved + fat_sectors + root_sectors; ++lba) {
		if (!device_write(device_id, lba, sector)) return false;
	}
	sector[0] = 0xF8; sector[1] = 0xFF; sector[2] = 0xFF;
	sector[3] = 0xFF;
	if (!device_write(device_id, FATFS_START_LBA + reserved, sector)) return false;

	clear_bytes(name_cache, sizeof(name_cache));
	clear_bytes(name_used, sizeof(name_used));	root_uid = 0; root_gid = 0; root_mode = 0755;
	mounted = mount(device_id);
	if (!mounted) return false;
	return seed_system_tree();
}

bool mount(size_t device_id) {
	if (device_sectors(device_id) == 0) return false;
	active_device = device_id;
	diskio_bind(static_cast<uint32_t>(device_id), FATFS_START_LBA);
	diskio_reset();
	const FRESULT result = f_mount(&fatfs_volume, "", 0);   // 0 = mount on first access
	if (result != FR_OK) return false;
	FATFS* fs_ptr = &fatfs_volume;
	DWORD free_clusters = 0;
	// Probe that the volume is really FAT (mounts on first access).
	if (f_getfree("", &free_clusters, &fs_ptr) != FR_OK) {
		f_mount(nullptr, "", 0);
		return false;
	}
	mounted = true;
	clear_bytes(name_cache, sizeof(name_cache));
	clear_bytes(name_used, sizeof(name_used));	root_uid = 0; root_gid = 0; root_mode = 0755;
	return true;
}

bool is_mounted() { return mounted; }

bool is_ram_backed() { return mounted && active_device == RAM_DEVICE; }

size_t mounted_device() { return active_device; }

uint64_t free_bytes() {
	if (!mounted) return 0;
	FATFS* fs_ptr = &fatfs_volume;
	DWORD free_clusters = 0;
	if (f_getfree("", &free_clusters, &fs_ptr) != FR_OK) return 0;
	// Cluster size is chosen by format() from the volume size, so ask FatFs
	// instead of assuming 1 sector per cluster.
	return static_cast<uint64_t>(free_clusters) * fs_ptr->csize * 512u;
}

size_t file_count() {
	size_t count = 0;
	if (!mounted) return count;
	DIR dir;
	FILINFO info;
	if (f_opendir(&dir, "") != FR_OK) return count;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK || info.fname[0] == '\0') break;
		if ((info.fattrib & AM_DIR) == 0) ++count;
	}
	f_closedir(&dir);
	return count;
}

const char* file_name(size_t index) {
	static char return_buffer[NAME_SIZE];
	if (!mounted) return nullptr;
	DIR dir;
	FILINFO info;
	if (f_opendir(&dir, "") != FR_OK) return nullptr;
	size_t remaining = index;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK || info.fname[0] == '\0') {
			f_closedir(&dir);
			return nullptr;
		}
		if ((info.fattrib & AM_DIR) != 0) continue;
		if (remaining == 0) {
			copy_string(return_buffer, sizeof(return_buffer), info.fname);
			f_closedir(&dir);
			return return_buffer;
		}
		--remaining;
	}
}

bool is_directory(const char* path) {
	char fat_path[NAME_SIZE];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return false;
	if (fat_path[0] == '\0') return true;                    // "/" is a directory
	FILINFO info;
	return f_stat(fat_path, &info) == FR_OK && (info.fattrib & AM_DIR) != 0;
}

bool create_directory(const char* path) {
	char canonical[NAME_SIZE];
	if (path == nullptr) return false;
	size_t start = 0;
	const size_t length = string_length(path);
	while (start < length && path[start] == '/') ++start;
	if (start >= length) return true;                        // "/" always exists
	if (length >= sizeof(canonical)) return false;
	copy_string(canonical, sizeof(canonical), path);
	if (is_system_path(canonical) && is_directory(canonical)) return true;
	char fat_path[NAME_SIZE];
	if (!to_fat_path(canonical, fat_path, sizeof(fat_path))) return false;
	const FRESULT result = f_mkdir(fat_path);
	return result == FR_OK || result == FR_EXIST;
}

size_t directory_entry_count(const char* path) {
	char fat_path[NAME_SIZE];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return 0;
	if (!is_directory(path)) return 0;
	DIR dir;
	FILINFO info;
	if (f_opendir(&dir, fat_path[0] == '\0' ? "" : fat_path) != FR_OK) return 0;
	size_t count = 0;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK || info.fname[0] == '\0') break;
		++count;
	}
	f_closedir(&dir);
	return count;
}

bool directory_entry(const char* path, size_t requested_index, DirectoryEntry& entry) {
	char fat_path[NAME_SIZE];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return false;
	if (!is_directory(path)) return false;
	DIR dir;
	FILINFO info;
	if (f_opendir(&dir, fat_path[0] == '\0' ? "" : fat_path) != FR_OK) return false;
	bool found = false;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK || info.fname[0] == '\0') break;
		if (requested_index != 0) { --requested_index; continue; }
		copy_string(entry.name, sizeof(entry.name), info.fname);
		entry.is_directory = (info.fattrib & AM_DIR) != 0;
		found = true;
		break;
	}
	f_closedir(&dir);
	return found;
}

static bool remove_file_internal(const char* path, bool allow_system) {
	char canonical[NAME_SIZE];
	if (path == nullptr) return false;
	if (Bastion::root_immutable() || Bastion::path_sealed(path)) return false;
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) return false;
	if (length >= sizeof(canonical)) return false;
	copy_string(canonical, sizeof(canonical), path);
	if (!allow_system && is_system_path(canonical)) return false;
	char fat_path[NAME_SIZE];
	if (!to_fat_path(canonical, fat_path, sizeof(fat_path))) return false;
	if (f_unlink(fat_path) == FR_OK) {
		for (size_t index = 0; index < MAX_FILES; ++index) {
			if (name_used[index] && equal_name(name_cache[index], canonical)) {
				name_used[index] = false;
				name_cache[index][0] = '\0';
			}
		}
		return true;
	}
	return false;
}

bool remove_file(const char* path) { return remove_file_internal(path, false); }
bool remove_file_force(const char* path) { return remove_file_internal(path, true); }

bool remove_directory(const char* path) {
	char canonical[NAME_SIZE];
	if (path == nullptr) return false;
	if (Bastion::root_immutable() || Bastion::path_sealed(path)) return false;
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) return false;                       // cannot remove "/"
	if (length >= sizeof(canonical)) return false;
	copy_string(canonical, sizeof(canonical), path);
	if (is_system_path(canonical)) return false;
	char fat_path[NAME_SIZE];
	if (!to_fat_path(canonical, fat_path, sizeof(fat_path))) return false;
	return f_unlink(fat_path) == FR_OK;                      // FatFs refuses non-empty dirs
}

bool create_file(const char* name, const char* content) {
	if (name == nullptr || content == nullptr) return false;
	char canonical[NAME_SIZE];
	{
		char fat_path[NAME_SIZE];
		if (!to_fat_path(name, fat_path, sizeof(fat_path)) || fat_path[0] == '\0') return false;
		if (string_length(name) >= sizeof(canonical)) return false;
		copy_string(canonical, sizeof(canonical), name);
	}
	const size_t length = string_length(content);
	if (write_file(canonical, reinterpret_cast<const uint8_t*>(content), length)) {
		// Register metadata once; the data itself is stored by FatFs.
		char parent[NAME_SIZE];
		char child[NAME_SIZE];
		if (split_parent(canonical, parent, sizeof(parent), child, sizeof(child))) {
			for (size_t index = 0; index < MAX_FILES; ++index) {
				if (name_used[index] && equal_name(name_cache[index], canonical)) return true;
			}
			for (size_t index = 0; index < MAX_FILES; ++index) {
				if (!name_used[index]) {
					name_used[index] = true;
					copy_string(name_cache[index], NAME_SIZE, canonical);
					meta_mode[index] = 0644;
					break;
				}
			}
		}
		return true;
	}
	return false;
}

bool write_file(const char* name, const uint8_t* data, size_t size) {
	if (!mounted || name == nullptr || (data == nullptr && size != 0) ||
		size > 0xFFFFFFFFu) return false;
	char canonical[NAME_SIZE];
	{
		char fat_path[NAME_SIZE];
		if (!to_fat_path(name, fat_path, sizeof(fat_path)) || fat_path[0] == '\0') return false;
		if (string_length(name) >= sizeof(canonical)) return false;
		copy_string(canonical, sizeof(canonical), name);
	}
	char parent[NAME_SIZE];
	char child[NAME_SIZE];
	if (!split_parent(canonical, parent, sizeof(parent), child, sizeof(child))) return false;
	if (!is_directory(parent)) return false;

	char fat_path[NAME_SIZE];
	if (!to_fat_path(canonical, fat_path, sizeof(fat_path))) return false;

	return detail::write_all(fat_path, data, static_cast<UINT>(size));
}

const char* read_file(const char* name) {
	static char text_buffer[256];
	char canonical[NAME_SIZE];
	if (name == nullptr) return nullptr;
	{
		char fat_path[NAME_SIZE];
		if (!to_fat_path(name, fat_path, sizeof(fat_path)) || fat_path[0] == '\0') {
			return nullptr;
		}
		if (string_length(name) >= sizeof(canonical)) return nullptr;
		copy_string(canonical, sizeof(canonical), name);
	}
	size_t bytes_read = 0;
	if (!read_file(canonical, reinterpret_cast<uint8_t*>(text_buffer),
	               sizeof(text_buffer) - 1, bytes_read)) {
		return nullptr;
	}
	text_buffer[bytes_read] = '\0';
	return text_buffer;
}

bool read_file(const char* name, uint8_t* buffer, size_t capacity, size_t& bytes_read) {
	bytes_read = 0;
	if (!mounted || name == nullptr || buffer == nullptr) return false;
	char canonical[NAME_SIZE];
	{
		char fat_path[NAME_SIZE];
		if (!to_fat_path(name, fat_path, sizeof(fat_path)) || fat_path[0] == '\0') {
			return false;
		}
		if (string_length(name) >= sizeof(canonical)) return false;
		copy_string(canonical, sizeof(canonical), name);
	}
	char fat_path[NAME_SIZE];
	if (!to_fat_path(canonical, fat_path, sizeof(fat_path))) return false;
	FILINFO info;
	if (f_stat(fat_path, &info) != FR_OK || (info.fattrib & AM_DIR) != 0 ||
		info.fsize > capacity) return false;
	if (!detail::read_all(fat_path, buffer, static_cast<UINT>(info.fsize))) return false;
	bytes_read = info.fsize;
	return true;
}

bool file_size(const char* name, size_t& size) {
	size = 0;
	if (!mounted || name == nullptr) return false;
	char fat_path[NAME_SIZE];
	if (!to_fat_path(name, fat_path, sizeof(fat_path)) || fat_path[0] == '\0') return false;
	FILINFO info;
	if (f_stat(fat_path, &info) != FR_OK || (info.fattrib & AM_DIR) != 0) return false;
	size = static_cast<size_t>(info.fsize);
	return true;
}

bool stat_metadata(const char* path, uint16_t& uid, uint16_t& gid, uint16_t& mode) {
	if (path == nullptr) return false;
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) {                                   // root
		uid = root_uid; gid = root_gid; mode = root_mode;
		return true;
	}
	if (length >= NAME_SIZE) return false;
	char canonical[NAME_SIZE];
	copy_string(canonical, sizeof(canonical), path);
	for (size_t index = 0; index < MAX_FILES; ++index) {
		if (name_used[index] && equal_name(name_cache[index], canonical)) {
			uid = meta_uid[index];
			gid = meta_gid[index];
			mode = meta_mode[index];
			return true;
		}
	}
	uid = 0; gid = 0; mode = 0644;
	return true;                                             // default metadata
}

bool chmod(const char* path, uint16_t mode) {
	if (path == nullptr) return false;
	const uint16_t permissions = static_cast<uint16_t>(mode & 0777);
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) { root_mode = permissions; return true; }
	if (length >= NAME_SIZE) return false;
	char canonical[NAME_SIZE];
	copy_string(canonical, sizeof(canonical), path);
	for (size_t index = 0; index < MAX_FILES; ++index) {
		if (name_used[index] && equal_name(name_cache[index], canonical)) {
			meta_mode[index] = permissions;
			return true;
		}
	}
	for (size_t index = 0; index < MAX_FILES; ++index) {
		if (!name_used[index]) {
			name_used[index] = true;
			copy_string(name_cache[index], NAME_SIZE, canonical);
			meta_uid[index] = 0;
			meta_gid[index] = 0;
			meta_mode[index] = permissions;
			return true;
		}
	}
	return false;
}

bool chown(const char* path, uint16_t uid, uint16_t gid) {
	if (path == nullptr) return false;
	const size_t length = string_length(path);
	size_t start = 0;
	while (start < length && path[start] == '/') ++start;
	if (start >= length) { root_uid = uid; root_gid = gid; return true; }
	if (length >= NAME_SIZE) return false;
	char canonical[NAME_SIZE];
	copy_string(canonical, sizeof(canonical), path);
	for (size_t index = 0; index < MAX_FILES; ++index) {
		if (name_used[index] && equal_name(name_cache[index], canonical)) {
			meta_uid[index] = uid;
			meta_gid[index] = gid;
			return true;
		}
	}
	for (size_t index = 0; index < MAX_FILES; ++index) {
		if (!name_used[index]) {
			name_used[index] = true;
			copy_string(name_cache[index], NAME_SIZE, canonical);
			meta_uid[index] = uid;
			meta_gid[index] = gid;
			meta_mode[index] = 0644;
			return true;
		}
	}
	return false;
}

void list_files() {
	if (!mounted) return;
	DIR dir;
	FILINFO info;
	if (f_opendir(&dir, "") != FR_OK) return;
	for (;;) {
		if (f_readdir(&dir, &info) != FR_OK || info.fname[0] == '\0') break;
		VGA::println((info.fattrib & AM_DIR) != 0 ? "[dir] " : info.fname);
	}
	f_closedir(&dir);
}

} // namespace FS
