// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- FatFs as a VFS driver. See fatfs_vfs.hpp.

#include "fatfs_vfs.hpp"
#include "../types.hpp"
// C++ headers first; the FatFs block comes after so its declarations keep the
// linkage they have in fs.cpp / diskio.cpp.
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

namespace FS {
namespace FatVfs {

namespace {

using VFS::Error;

constexpr size_t META_SLOTS = 64;
constexpr size_t META_PATH = 128;
constexpr uint16_t DEFAULT_MODE = 0644;
constexpr uint16_t ROOT_MODE = 0755;
constexpr uint32_t ZERO_CHUNK = 512;

struct Meta {
	bool used;
	char path[META_PATH];
	uint16_t uid;
	uint16_t gid;
	uint16_t mode;
};

// FatFs is single-volume, so the driver state is a singleton.
struct Volume {
	bool active;
	FATFS fat;
	Meta meta[META_SLOTS];
	uint16_t root_uid;
	uint16_t root_gid;
	uint16_t root_mode;
} g_volume;

bool g_registered = false;

// FAT names are case-insensitive, so the metadata table matches that way too.
bool same_path(const char* left, const char* right) {
	for (; *left != '\0' && *right != '\0'; ++left, ++right) {
		char a = *left, b = *right;
		if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
		if (a != b) return false;
	}
	return *left == *right;
}

void copy_path(char* destination, size_t capacity, const char* source) {
	size_t index = 0;
	while (index + 1 < capacity && source[index] != '\0') {
		destination[index] = source[index];
		++index;
	}
	destination[index] = '\0';
}

void reset_meta() {
	for (Meta& entry : g_volume.meta) entry.used = false;
	g_volume.root_uid = 0;
	g_volume.root_gid = 0;
	g_volume.root_mode = ROOT_MODE;
}

Meta* find_meta(const char* path) {
	for (Meta& entry : g_volume.meta) {
		if (entry.used && same_path(entry.path, path)) return &entry;
	}
	return nullptr;
}

void drop_meta(const char* path) {
	Meta* entry = find_meta(path);
	if (entry != nullptr) entry->used = false;
}

Meta* claim_meta(const char* path) {
	Meta* entry = find_meta(path);
	if (entry != nullptr) return entry;
	for (Meta& slot : g_volume.meta) {
		if (slot.used) continue;
		slot.used = true;
		copy_path(slot.path, sizeof(slot.path), path);
		slot.uid = 0;
		slot.gid = 0;
		slot.mode = DEFAULT_MODE;
		return &slot;
	}
	return nullptr;
}

bool is_root(const char* path) { return path[0] == '/' && path[1] == '\0'; }

// Driver paths are normalised "/a/b" strings; FatFs (FF_FS_RPATH 0) wants
// them without the leading slash, with "" meaning the volume root. Backslash
// is a separator to FatFs but an ordinary character to the VFS, so reject it.
bool to_fat_path(const char* path, char* out, size_t capacity) {
	if (path == nullptr || path[0] != '/') return false;
	size_t length = 0;
	for (const char* p = path + 1; *p != '\0'; ++p) {
		if (*p == '\\' || length + 1 >= capacity) return false;
		out[length++] = *p;
	}
	out[length] = '\0';
	return true;
}

Error map_result(FRESULT result, Error denied = Error::NoSpace) {
	switch (result) {
	case FR_OK: return Error::Ok;
	case FR_NO_FILE:
	case FR_NO_PATH: return Error::NotFound;
	case FR_INVALID_NAME:
	case FR_INVALID_OBJECT:
	case FR_INVALID_DRIVE:
	case FR_INVALID_PARAMETER: return Error::Invalid;
	case FR_DENIED: return denied;
	case FR_EXIST: return Error::Exists;
	case FR_WRITE_PROTECTED: return Error::ReadOnly;
	case FR_NOT_ENABLED:
	case FR_NO_FILESYSTEM: return Error::NoDevice;
	case FR_LOCKED:
	case FR_TIMEOUT:
	case FR_MKFS_ABORTED: return Error::Busy;
	case FR_NOT_ENOUGH_CORE: return Error::NameTooLong;
	case FR_TOO_MANY_OPEN_FILES: return Error::TooMany;
	case FR_DISK_ERR:
	case FR_INT_ERR:
	case FR_NOT_READY:
	default: return Error::Io;
	}
}

// Looks up `path` and reports whether it is a directory. Root always is.
Error stat_fat(const char* path, FILINFO& info, bool& directory) {
	if (is_root(path)) {
		directory = true;
		info.fsize = 0;
		info.fattrib = AM_DIR;
		info.fname[0] = '\0';
		return Error::Ok;
	}
	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	const FRESULT result = f_stat(fat_path, &info);
	if (result != FR_OK) return map_result(result);
	directory = (info.fattrib & AM_DIR) != 0;
	return Error::Ok;
}

// Appends `count` zero bytes at the current position of an open file.
FRESULT write_zeros(FIL* file, FSIZE_t count) {
	uint8_t zeros[ZERO_CHUNK];
	memset(zeros, 0, sizeof(zeros));
	while (count != 0) {
		const UINT chunk = count > ZERO_CHUNK ? ZERO_CHUNK : static_cast<UINT>(count);
		UINT written = 0;
		const FRESULT result = f_write(file, zeros, chunk, &written);
		if (result != FR_OK) return result;
		if (written != chunk) return FR_DENIED;
		count -= chunk;
	}
	return FR_OK;
}

// ---- probe / mount ---------------------------------------------------------

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// True when sector 0 looks like a FAT12/16/32 boot sector. Read-only and
// independent of FatFs, which keeps a single global work area.
bool fat_probe(int device_id) {
	uint8_t sector[512];
	if (!VFS::device_read(device_id, 0, 1, sector)) return false;
	if (sector[510] != 0x55 || sector[511] != 0xAA) return false;
	if (le16(sector + 11) != 512) return false;                    // bytes per sector
	const uint8_t per_cluster = sector[13];
	if (per_cluster == 0 || (per_cluster & (per_cluster - 1)) != 0) return false;
	if (le16(sector + 14) == 0) return false;                      // reserved sectors
	if (sector[16] == 0 || sector[16] > 2) return false;           // FAT copies
	if (sector[21] < 0xF0) return false;                           // media descriptor
	if (le16(sector + 19) == 0 && le32(sector + 32) == 0) return false;   // total sectors
	if (le16(sector + 22) == 0 && le32(sector + 36) == 0) return false;   // FAT size
	return true;
}

// ---- readdir cursor ---------------------------------------------------------
// Listing by index would otherwise reopen and rescan the directory per call.
// The last open directory is kept: asking for the next index continues from
// where it stopped; any other index (or any change to the volume) restarts.
struct Cursor {
	bool open = false;
	DIR dir;
	char path[VFS::PATH_MAX_LEN];
	size_t next = 0;                                       // index the next fitting entry has
} g_cursor;

void drop_cursor() {
	if (g_cursor.open) f_closedir(&g_cursor.dir);
	g_cursor.open = false;
}

Error fat_mount(int device_id, bool, void** fs) {
	if (g_volume.active) return Error::Busy;
	diskio_bind(device_id);
	diskio_reset();
	memset(&g_volume.fat, 0, sizeof(g_volume.fat));
	FRESULT result = f_mount(&g_volume.fat, "", 0);       // 0 = mount on first access
	if (result != FR_OK) return map_result(result);
	// Mounting is lazy: force it now so a non-FAT device is rejected here.
	FATFS* fs_ptr = &g_volume.fat;
	DWORD free_clusters = 0;
	result = f_getfree("", &free_clusters, &fs_ptr);
	if (result != FR_OK) {
		f_mount(nullptr, "", 0);
		return result == FR_NO_FILESYSTEM ? Error::NoDevice : map_result(result);
	}
	reset_meta();
	g_volume.active = true;
	*fs = &g_volume;
	return Error::Ok;
}

Error fat_unmount(void* fs) {
	drop_cursor();
	if (fs != &g_volume) return Error::Invalid;
	f_mount(nullptr, "", 0);
	g_volume.active = false;
	reset_meta();
	return Error::Ok;
}

// ---- metadata and directories ---------------------------------------------

Error fat_stat(void*, const char* path, VFS::Stat& out) {
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	out.is_directory = directory;
	out.size = directory ? 0 : info.fsize;
	if (is_root(path)) {
		out.uid = g_volume.root_uid;
		out.gid = g_volume.root_gid;
		out.mode = g_volume.root_mode;
		return Error::Ok;
	}
	const Meta* meta = find_meta(path);
	out.uid = meta != nullptr ? meta->uid : 0;
	out.gid = meta != nullptr ? meta->gid : 0;
	out.mode = meta != nullptr ? meta->mode : DEFAULT_MODE;
	return Error::Ok;
}

Error fat_readdir(void*, const char* path, size_t index, VFS::DirEntry& out) {
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	if (!directory) return Error::NotDirectory;

	const bool resume = g_cursor.open && g_cursor.next == index &&
	                    strcmp(g_cursor.path, path) == 0;
	if (!resume) {
		drop_cursor();
		if (strlen(path) >= sizeof(g_cursor.path)) return Error::Invalid;
		char fat_path[VFS::PATH_MAX_LEN];
		if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
		const FRESULT opened = f_opendir(&g_cursor.dir, fat_path);
		if (opened != FR_OK) return map_result(opened);
		g_cursor.open = true;
		copy_path(g_cursor.path, sizeof(g_cursor.path), path);
		g_cursor.next = 0;
	}

	for (;;) {
		const FRESULT step = f_readdir(&g_cursor.dir, &info);
		if (step != FR_OK) { drop_cursor(); return map_result(step); }
		if (info.fname[0] == '\0') { drop_cursor(); return Error::NotFound; }   // past the end
		if (strlen(info.fname) >= sizeof(out.name)) continue;   // would not fit: never hand out a cut-off name
		copy_path(out.name, sizeof(out.name), info.fname);
		out.is_directory = (info.fattrib & AM_DIR) != 0;
		g_cursor.next = g_cursor.next + 1;
		// Skip entries before the requested index only on a fresh scan.
		if (g_cursor.next - 1 < index) continue;
		return Error::Ok;
	}
}

// ---- file data -------------------------------------------------------------

Error fat_read(void*, const char* path, VFS::u64 offset, void* buffer, size_t length,
               size_t& transferred) {
	transferred = 0;
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	if (directory) return Error::IsDirectory;
	if (offset >= info.fsize || length == 0) return Error::Ok;   // at or past EOF

	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	FIL file;
	FRESULT result = f_open(&file, fat_path, FA_READ);
	if (result != FR_OK) return map_result(result);

	uint8_t* out = static_cast<uint8_t*>(buffer);
	result = f_lseek(&file, static_cast<FSIZE_t>(offset));
	while (result == FR_OK && transferred < length) {
		const size_t remaining = length - transferred;
		const UINT chunk = remaining > 0x10000u ? 0x10000u : static_cast<UINT>(remaining);
		UINT got = 0;
		result = f_read(&file, out + transferred, chunk, &got);
		transferred += got;
		if (got != chunk) break;                           // EOF
	}
	const FRESULT closed = f_close(&file);
	if (result != FR_OK) return map_result(result);
	return map_result(closed);
}

Error fat_write(void*, const char* path, VFS::u64 offset, const void* data, size_t length,
                size_t& transferred) {
	drop_cursor();
	transferred = 0;
	if (offset > 0xFFFFFFFFull || length > 0xFFFFFFFFull - offset) return Error::NoSpace;  // FAT limit

	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found == Error::Ok && directory) return Error::IsDirectory;
	if (found != Error::Ok && found != Error::NotFound) return found;

	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	FIL file;
	FRESULT result = f_open(&file, fat_path, FA_WRITE | FA_OPEN_ALWAYS);
	if (result != FR_OK) return map_result(result);

	// Writing past EOF leaves a hole; FatFs would not zero it, so do it here.
	const FSIZE_t size = f_size(&file);
	if (offset > size) {
		result = f_lseek(&file, size);
		if (result == FR_OK) result = write_zeros(&file, static_cast<FSIZE_t>(offset) - size);
	} else {
		result = f_lseek(&file, static_cast<FSIZE_t>(offset));
	}

	const uint8_t* in = static_cast<const uint8_t*>(data);
	while (result == FR_OK && transferred < length) {
		const size_t remaining = length - transferred;
		const UINT chunk = remaining > 0x10000u ? 0x10000u : static_cast<UINT>(remaining);
		UINT written = 0;
		result = f_write(&file, in + transferred, chunk, &written);
		transferred += written;
		if (result == FR_OK && written != chunk) { result = FR_DENIED; break; }   // volume full
	}
	const FRESULT closed = f_close(&file);                  // flushes the directory entry
	if (result != FR_OK) return map_result(result);
	return map_result(closed);
}

Error fat_truncate(void*, const char* path, VFS::u64 size) {
	drop_cursor();
	if (size > 0xFFFFFFFFull) return Error::NoSpace;
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	if (directory) return Error::IsDirectory;

	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	FIL file;
	FRESULT result = f_open(&file, fat_path, FA_WRITE | FA_OPEN_EXISTING);
	if (result != FR_OK) return map_result(result);

	const FSIZE_t current = f_size(&file);
	if (size < current) {
		result = f_lseek(&file, static_cast<FSIZE_t>(size));
		if (result == FR_OK) result = f_truncate(&file);
	} else if (size > current) {
		result = f_lseek(&file, current);
		if (result == FR_OK) result = write_zeros(&file, static_cast<FSIZE_t>(size) - current);
	}
	const FRESULT closed = f_close(&file);
	if (result != FR_OK) return map_result(result);
	return map_result(closed);
}

Error fat_mkdir(void*, const char* path) {
	drop_cursor();
	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	return map_result(f_mkdir(fat_path));
}

Error fat_unlink(void*, const char* path) {
	drop_cursor();
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	if (directory) return Error::IsDirectory;
	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	const Error result = map_result(f_unlink(fat_path), Error::ReadOnly);
	if (result == Error::Ok) drop_meta(path);
	return result;
}

Error fat_rmdir(void*, const char* path) {
	drop_cursor();
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	if (!directory) return Error::NotDirectory;
	char fat_path[VFS::PATH_MAX_LEN];
	if (!to_fat_path(path, fat_path, sizeof(fat_path))) return Error::Invalid;
	const Error result = map_result(f_unlink(fat_path), Error::NotEmpty);   // FatFs refuses non-empty dirs
	if (result == Error::Ok) drop_meta(path);
	return result;
}

// ---- metadata the FAT format cannot store ----------------------------------

Error fat_chmod(void*, const char* path, uint16_t mode) {
	const uint16_t permissions = static_cast<uint16_t>(mode & 0777);
	if (is_root(path)) { g_volume.root_mode = permissions; return Error::Ok; }
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	Meta* meta = claim_meta(path);
	if (meta == nullptr) return Error::TooMany;
	meta->mode = permissions;
	return Error::Ok;
}

Error fat_chown(void*, const char* path, uint16_t uid, uint16_t gid) {
	if (is_root(path)) { g_volume.root_uid = uid; g_volume.root_gid = gid; return Error::Ok; }
	FILINFO info;
	bool directory = false;
	const Error found = stat_fat(path, info, directory);
	if (found != Error::Ok) return found;
	Meta* meta = claim_meta(path);
	if (meta == nullptr) return Error::TooMany;
	meta->uid = uid;
	meta->gid = gid;
	return Error::Ok;
}

Error fat_statfs(void*, VFS::FsInfo& out) {
	FATFS* fs_ptr = &g_volume.fat;
	DWORD free_clusters = 0;
	const FRESULT result = f_getfree("", &free_clusters, &fs_ptr);
	if (result != FR_OK) return map_result(result);
	const uint64_t cluster_bytes = static_cast<uint64_t>(fs_ptr->csize) * 512u;
	out.total_bytes = static_cast<uint64_t>(fs_ptr->n_fatent - 2) * cluster_bytes;
	out.free_bytes = static_cast<uint64_t>(free_clusters) * cluster_bytes;
	return Error::Ok;
}

// Every FatFs write path ends in sync_fs()/f_close(), and the block devices
// write through, so there is nothing left to flush.
Error fat_sync(void*) { return Error::Ok; }

} // namespace

const VFS::FsOps ops = {
	"fat",
	fat_probe,
	fat_mount,
	fat_unmount,
	fat_stat,
	fat_readdir,
	fat_read,
	fat_write,
	fat_truncate,
	fat_mkdir,
	fat_unlink,
	fat_rmdir,
	fat_chmod,
	fat_chown,
	fat_statfs,
	fat_sync,
	nullptr,   // getxattr: FAT has no extended attributes
	nullptr,   // setxattr
	nullptr,   // listxattr
	nullptr,   // removexattr
};

void register_driver() {
	if (g_registered) return;
	if (VFS::register_filesystem(&ops) == Error::Ok) g_registered = true;
}

bool format(int device_id) {
	const VFS::BlockDevice* device = VFS::block_device(device_id);
	if (device == nullptr || device->read_only || device->sector_size != 512) return false;
	const uint64_t sectors = device->sector_count;
	if (sectors <= 8 || sectors > 0xFFFFFFFFull) return false;
	const uint32_t total = static_cast<uint32_t>(sectors);
	const uint32_t hidden = static_cast<uint32_t>(device->start_lba);

	const uint32_t root_sectors = 8;                       // 128 entries
	const uint32_t root_entries = root_sectors * 16;

	// Keep the cluster count inside FAT16's range by growing the cluster
	// size (power of two, at most 128 sectors = 64 KiB) as the disk grows.
	uint32_t cluster_sectors = 1;
	while (total / cluster_sectors > 64000u) {
		if (cluster_sectors >= 128u) return false;         // too large for FAT16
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
		if (fat_sectors >= 0x200000u) return false;        // FatFs' own limit
	}
	// 4085..65525 is the range FatFs classifies as FAT16.
	if (clusters <= 4085u || clusters > 65525u) return false;
	if (fat_sectors > 0xFFFFu) return false;

	uint8_t sector[512];
	memset(sector, 0, sizeof(sector));
	sector[0] = 0xEB; sector[1] = 0x3C; sector[2] = 0x90;  // jmp
	memcpy(sector + 3, "MSDOS5.0", 8);
	const uint16_t reserved = 1;
	sector[11] = 0x00; sector[12] = 0x02;                  // 512 bytes per sector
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
	sector[28] = static_cast<uint8_t>(hidden);             // hidden sectors
	sector[29] = static_cast<uint8_t>(hidden >> 8);
	sector[30] = static_cast<uint8_t>(hidden >> 16);
	sector[31] = static_cast<uint8_t>(hidden >> 24);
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
	memcpy(sector + 43, "ZANOP      ", 11);                // volume label
	memcpy(sector + 54, "FAT16   ", 8);                    // informational type string
	sector[510] = 0x55; sector[511] = 0xAA;
	if (!VFS::device_write(device_id, 0, 1, sector)) return false;

	// Zero the FAT and root directory, then seed FAT[0]/FAT[1].
	memset(sector, 0, sizeof(sector));
	for (uint32_t lba = reserved; lba < reserved + fat_sectors + root_sectors; ++lba) {
		if (!VFS::device_write(device_id, lba, 1, sector)) return false;
	}
	sector[0] = 0xF8; sector[1] = 0xFF; sector[2] = 0xFF;
	sector[3] = 0xFF;
	return VFS::device_write(device_id, reserved, 1, sector);
}

} // namespace FatVfs
} // namespace FS
