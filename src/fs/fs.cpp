// Filesystem front-end for Zanop OS: a thin wrapper over the VFS (vfs.hpp).
//
// The public FS:: API from fs.hpp is unchanged, so the shell, POSIX layer,
// installer and auth storage keep working. Storage is registered with the VFS
// as block devices (blockdev.cpp) and the root volume is mounted through the
// FatFs driver (fatfs_vfs.cpp): FAT12/16/32 with its boot sector at LBA 1 of the
// first disk that carries one, or of the RAM disk when there is none. With
// ext4 built in (the default) a disk without a FAT volume is tried as ext4:
// every partition of its MBR/GPT table (partition.hpp), Linux-typed ones
// first, or, when it has no partition table, the bare window at LBA 2048.
// Every other ext4 volume found is mounted at /mnt/<device>, e.g.
// /mnt/ata0p2 or /mnt/ata1e (at most Ext4Vfs::MAX_VOLUMES ext4 volumes).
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
#include "../app_repos.hpp"
#include "blockdev.hpp"
#include "partition.hpp"
#include "fatfs_vfs.hpp"
#include "vfs.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/sdhci.hpp"
#include "../drivers/vga.hpp"
#include "../arch/x86_64/timer.hpp"
#include "../memory/allocator.hpp"

// ---- ext4 (default; `make EXT4=0` builds without it) -----------------------
// lwext4 is a VFS driver (ext4_vfs.cpp) like FatFs. FS::init() mounts a disk's
// FAT volume (LBA 1) when it carries one, otherwise an ext4 partition, or the
// ext4 window (LBA 2048) of a disk without a partition table; the RAM disk is
// always FAT.
#ifndef ZANOP_EXT4_ENABLED
#define ZANOP_EXT4_ENABLED 0
#endif
#if ZANOP_EXT4_ENABLED
#include "ext4_vfs.hpp"
#endif

namespace {

constexpr size_t NAME_SIZE = 48;                       // longest FS:: path + NUL
constexpr size_t RAM_DEVICE = FS::BlockDevices::RAM_DEVICE;

size_t active_device = 0;                              // legacy id: ATA index or RAM_DEVICE

bool storage_device_exists(size_t disk) {
	if (disk >= FS::BlockDevices::SD_DEVICE_BASE) {
		return disk - FS::BlockDevices::SD_DEVICE_BASE < Drivers::SDHCI::device_count();
	}
	return disk < Drivers::ATA::device_count();
}

void register_drivers() {
#if ZANOP_EXT4_ENABLED
	FS::Ext4Vfs::register_driver();
#endif
	FS::FatVfs::register_driver();
}

bool root_mounted() {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.target[0] == '/' && info.target[1] == '\0') return true;
	}
	return false;
}

// Filesystem name of the "/" mount, so a rollback can remount it by name
// instead of probing.
struct RootInfo {
	int volume = -1;
	char fstype[VFS::NAME_MAX_LEN] = {0};
};

RootInfo root_info() {
	RootInfo root;
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.target[0] == '/' && info.target[1] == '\0') {
			root.volume = info.device_id;
			size_t i = 0;
			for (; i + 1 < sizeof(root.fstype) && info.fstype[i] != '\0'; ++i) root.fstype[i] = info.fstype[i];
			root.fstype[i] = '\0';
			break;
		}
	}
	return root;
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
	// Default app-repository config (the distro edits its copy). Seeded only
	// when missing, so a distro's own /etc/apprepos.conf is kept across boots.
	if (!FS::is_directory(AppRepos::CONFIG_PATH)) {
		std::size_t existing = 0;
		if (!FS::file_size(AppRepos::CONFIG_PATH, existing)) {
			AppRepos::Config defaults;
			AppRepos::defaults(defaults);
			char text[512];
			const std::uint32_t len = AppRepos::format(defaults, text, sizeof(text));
			if (len != 0) FS::create_file(AppRepos::CONFIG_PATH, text);
		}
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

#if ZANOP_EXT4_ENABLED
// The ext4 driver's reason for the last failed switch_root(), taken before the
// previous root is mounted again (that mount resets the driver's record).
FS::Ext4Vfs::MountDiagnostic g_switch_diagnostic = {0, ""};
#endif


void mount_secondary_volumes();

// Unmounts everything but "/" (the ext4 volumes under /mnt), so the root can be
// unmounted or a disk reformatted. Nested mounts go first: a pass that cannot
// unmount anything ends the loop.
void release_secondary_volumes() {
	bool progress = true;
	while (progress) {
		progress = false;
		VFS::MountInfo info;
		for (size_t index = 0; VFS::mount_info(index, info); ++index) {
			if (info.target[0] == '/' && info.target[1] == '\0') continue;
			if (VFS::unmount(info.target) == VFS::Error::Ok) {
				progress = true;
				break;                                       // the slot order changed
			}
		}
	}
}

// Replaces the "/" mount with `volume`. When the new mount fails the previous
// root is mounted again, so a failed switch never leaves the system without one.
// The volumes under /mnt are unmounted first and mounted again afterwards.
// `error` (optional) receives the reason; `unmount_failed` says whether it was
// the old root that could not be released.
bool switch_root(int volume, size_t device_id, const char* fstype = nullptr,
                 VFS::Error* error = nullptr, bool* unmount_failed = nullptr) {
	release_secondary_volumes();
	const RootInfo previous = root_info();
	if (unmount_failed != nullptr) *unmount_failed = false;
	if (previous.volume >= 0) {
		// An unmount error with "/" gone means the old volume was released
		// but its last write-back failed: carry on, there is nothing to keep.
		const VFS::Error released = VFS::unmount("/");
		if (released != VFS::Error::Ok && root_mounted()) {
			if (error != nullptr) *error = released;
			if (unmount_failed != nullptr) *unmount_failed = true;
			mount_secondary_volumes();
			return false;
		}
	}
	const VFS::Error mounted = VFS::mount(volume, "/", fstype);
	if (error != nullptr) *error = mounted;
	if (mounted == VFS::Error::Ok) {
		active_device = device_id;
		mount_secondary_volumes();
		return true;
	}
#if ZANOP_EXT4_ENABLED
	g_switch_diagnostic = FS::Ext4Vfs::last_mount_diagnostic();
#endif
	// Put the old root back. If that fails too nothing is mounted at "/";
	// callers see it through root_mounted() / root_status().
	if (previous.volume >= 0) {
		const char* name = previous.fstype[0] != '\0' ? previous.fstype : nullptr;
		VFS::mount(previous.volume, "/", name);
	}
	mount_secondary_volumes();
	return false;
}

FS::Ext4MountFailure g_ext4_failure = {false, 0, {0}, 0, "", 0, ""};

#if ZANOP_EXT4_ENABLED
void clear_ext4_failure() { g_ext4_failure.present = false; }


// Remembers why the ext4 volume on `window` (of ATA disk `index`) did not mount.
void record_ext4_failure(size_t index, int window, VFS::Error error, bool unmount_failed) {
	g_ext4_failure.present = true;
	g_ext4_failure.disk = index;
	g_ext4_failure.error = VFS::error_name(error);
	const VFS::BlockDevice* device = VFS::block_device(window);
	copy_string(g_ext4_failure.device, sizeof(g_ext4_failure.device), device != nullptr ? device->name : "?");
	g_ext4_failure.start_lba = device != nullptr ? device->start_lba : 0;
	if (unmount_failed) {
		g_ext4_failure.code = 0;
		g_ext4_failure.stage = "releasing the current root";
	} else {
		const FS::Ext4Vfs::MountDiagnostic why = g_switch_diagnostic;
		g_ext4_failure.code = why.code;
		g_ext4_failure.stage = why.stage[0] != '\0' ? why.stage : "mount";
	}
}

// Mounts the ext4 volume `device` of disk `index` (a partition or the ext4
// window) as "/" and records a failure.
bool mount_ext4_volume(size_t index, int device) {
	VFS::Error error = VFS::Error::Ok;
	bool unmount_failed = false;
	if (switch_root(device, index, "ext4", &error, &unmount_failed)) {
		// Only this disk's own failure is resolved by it: a boot-time failure
		// on ata0 stays reported when ata1 becomes the root instead.
		if (g_ext4_failure.disk == index) clear_ext4_failure();
		return true;
	}
	record_ext4_failure(index, device, error, unmount_failed);
	return false;
}
#endif

// True when `volume` holds a FAT boot sector.
bool fat_present(int volume) {
	const VFS::FsOps* fat = VFS::find_filesystem("fat");
	return fat != nullptr && fat->probe(volume);
}

#if ZANOP_EXT4_ENABLED
// True when `device` holds an ext4 superblock (read-only check).
bool ext4_present(int device) {
	const VFS::FsOps* ext4 = VFS::find_filesystem("ext4");
	return device >= 0 && ext4 != nullptr && ext4->probe(device);
}

// The ext4 candidates of disk `index`, in the order they are tried as root:
// Linux-typed partitions, then the other partitions, then (only on a disk
// without a partition table) the LBA-2048 window. Returns how many ids were
// written to `out`.
size_t ext4_candidates(size_t index, int* out, size_t capacity) {
	size_t used = 0;
	const size_t parts = FS::BlockDevices::partition_count(index);
	for (int pass = 0; pass < 2; ++pass) {
		const bool want_linux = pass == 0;
		for (size_t slot = 0; slot < parts && used < capacity; ++slot) {
			if (FS::BlockDevices::partition_is_linux(index, slot) != want_linux) continue;
			const int id = FS::BlockDevices::partition_device(index, slot);
			if (id >= 0) out[used++] = id;
		}
	}
	const int window = FS::BlockDevices::ext4_device(index);   // -1 on partitioned disks
	if (window >= 0 && used < capacity) out[used++] = window;
	return used;
}

constexpr size_t MAX_CANDIDATES = FS::Partitions::MAX_PARTITIONS + 1;
#endif

// Mounts disk `index` as "/". The FAT volume at LBA 1 wins when it is there:
// the partitions and the ext4 window start further in, inside that FAT
// volume's area, so bytes that merely look like an ext4 superblock (or a
// partition table left behind: formatting FAT at LBA 1 does not touch sector 0
// or the backup GPT at the end of the disk) must never override a real FAT
// disk (mounting ext4 replays its journal, i.e. writes). Each filesystem is
// mounted by name, never by probing the other window.
bool mount_disk(size_t index) {
	const int fat_volume = FS::BlockDevices::volume_device(index);
	if (fat_volume >= 0 && fat_present(fat_volume)) return switch_root(fat_volume, index, "fat");
#if ZANOP_EXT4_ENABLED
	int candidates[MAX_CANDIDATES];
	const size_t count = ext4_candidates(index, candidates, MAX_CANDIDATES);
	bool found = false;
	for (size_t i = 0; i < count; ++i) {
		if (!ext4_present(candidates[i])) continue;
		found = true;
		if (mount_ext4_volume(index, candidates[i])) return true;
	}
	// The disk does hold ext4, so say why it is not the root instead of
	// letting init() quietly fall back to the RAM disk. The boot messages
	// scroll away, so the reason is also kept for the shell (fsinfo and its
	// start-up notice).
	if (found) {
		VGA::print("fs: ext4 volume found but could not be mounted: ");
		VGA::println(g_ext4_failure.error);
	}
#endif
	return false;
}

// True when `device` shares sectors with a mounted device (the root itself, or
// a duplicate entry of a crafted table). The VFS would refuse to mount it, so
// it is skipped before /mnt/<name> is created on the root.
#if ZANOP_EXT4_ENABLED
bool overlaps_a_mount(const VFS::BlockDevice& device) {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		const VFS::BlockDevice* other = VFS::block_device(info.device_id);
		if (other == nullptr || other->ctx != device.ctx || other->read != device.read) continue;
		if (device.start_lba < other->start_lba + other->sector_count &&
		    other->start_lba < device.start_lba + device.sector_count) return true;
	}
	return false;
}
#endif

// Mounts every ext4 volume that is not the root at /mnt/<device name>. Disks
// that carry a FAT volume at LBA 1 are skipped for the reason given at
// mount_disk(), and so are volumes overlapping a mounted one (the root among
// them). A volume that will not mount leaves no directory behind.
void mount_secondary_volumes() {
#if ZANOP_EXT4_ENABLED
	if (!root_mounted()) return;
	bool have_mnt = false;
	size_t disks[8];
	size_t disk_count = 0;
	for (size_t index = 0; index < Drivers::ATA::device_count() && disk_count < 8; ++index) {
		disks[disk_count++] = index;
	}
	for (size_t index = 0; index < Drivers::SDHCI::device_count() && disk_count < 8; ++index) {
		disks[disk_count++] = FS::BlockDevices::SD_DEVICE_BASE + index;
	}
	for (size_t slot = 0; slot < disk_count; ++slot) {
		const size_t disk = disks[slot];
		const int fat_volume = FS::BlockDevices::volume_device(disk);
		if (fat_volume >= 0 && fat_present(fat_volume)) continue;
		int candidates[MAX_CANDIDATES];
		const size_t count = ext4_candidates(disk, candidates, MAX_CANDIDATES);
		for (size_t i = 0; i < count; ++i) {
			const VFS::BlockDevice* device = VFS::block_device(candidates[i]);
			if (device == nullptr || overlaps_a_mount(*device) || !ext4_present(candidates[i])) continue;
			char target[VFS::PATH_MAX_LEN] = "/mnt/";
			copy_string(target + 5, sizeof(target) - 5, device->name);
			if (!have_mnt) {
				const VFS::Error made = VFS::mkdir("/mnt");
				if (made != VFS::Error::Ok && made != VFS::Error::Exists) return;
				have_mnt = true;
			}
			const VFS::Error made = VFS::mkdir(target);
			if (made != VFS::Error::Ok && made != VFS::Error::Exists) continue;
			if (VFS::mount(candidates[i], target, "ext4") != VFS::Error::Ok && made == VFS::Error::Ok) {
				VFS::rmdir(target);
			}
		}
	}
#endif
}

} // namespace

namespace FS {

bool ext4_mounted() {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.target[0] == '/' && info.target[1] == '\0') return strcmp(info.fstype, "ext4") == 0;
	}
	return false;
}

/**
 * Boot-time filesystem bring-up. Registers the disks and the FAT driver with
 * the VFS, mounts the first ATA disk that carries a volume (falling back to
 * the RAM disk), seeds the system tree and engages Bastion (see bastion.hpp).
 */
void init() {
	if (root_mounted()) VFS::unmount("/");
	BlockDevices::register_all();
	register_drivers();
	for (size_t index = 0; index < Drivers::ATA::device_count() && !root_mounted(); ++index) {
		if (mount_disk(index)) break;
	}
	for (size_t index = 0; index < Drivers::SDHCI::device_count() && !root_mounted(); ++index) {
		if (mount_disk(BlockDevices::SD_DEVICE_BASE + index)) break;
	}
	// No usable disk (none attached, or not formatted yet): keep the files in
	// RAM so saving and the folder tree still work. The installer can still
	// format a real disk, which replaces this volume.
	if (!root_mounted()) {
		format(RAM_DEVICE);
	}
	seed_system_tree();   // also adds any folder an older disk is missing
	Bastion::engage();
}

// Writes a fresh FAT volume onto the device (FatFs selects FAT12/16/32 from
// the target size) and mounts it as the root. The partitions
// and the ext4 window lie inside the FAT window, so a root mounted from any of
// them on the same disk is released first (and the volumes under /mnt always
// are); if the format fails the previous root is mounted again.
bool format(size_t device_id) {
	BlockDevices::register_all();
	register_drivers();
	const int volume = BlockDevices::volume_device(device_id);
	if (volume < 0) return false;
	// A sealed gate protects an existing root. The RAM fallback used when no
	// disk is attached has no root until it is formatted here at boot, so
	// formatting it while nothing is mounted is allowed; without this a live
	// CD with no disk never gets a filesystem at all.
	const bool first_ram_volume = (device_id == RAM_DEVICE) && !is_mounted();
	if (Bastion::root_immutable() && !first_ram_volume) return false;   // sealed volume
	// The ext4 volumes under /mnt may live on the disk about to be written.
	release_secondary_volumes();
	const RootInfo root = root_info();
	const int current = root.volume;
	if (current >= 0 && BlockDevices::legacy_id(current) == device_id) {
		// Re-formatting the disk the root lives on (its FAT, a partition or its
		// ext4 window):
		// the root has to be released first or the format would write under a
		// mounted filesystem. If the format or the remount fails, put the old
		// volume back so the system is never left without a root.
		const size_t previous_device = active_device;
		if (VFS::unmount("/") != VFS::Error::Ok && root_mounted()) {
			mount_secondary_volumes();
			return false;
		}
		if (!FatVfs::format(volume) || !switch_root(volume, device_id, "fat")) {
			const char* name = root.fstype[0] != '\0' ? root.fstype : nullptr;
			if (VFS::mount(current, "/", name) == VFS::Error::Ok) active_device = previous_device;
			mount_secondary_volumes();
			return false;
		}
	} else {
		// Format the other device while the current root stays usable, then
		// switch; a failed format or mount leaves the old root in place.
		if (!FatVfs::format(volume)) {
			mount_secondary_volumes();
			return false;
		}
		if (!switch_root(volume, device_id, "fat")) return false;
	}
	return seed_system_tree();
}

namespace {
const char* g_format_error = "";
bool g_format_took_root = false;

bool format_failed(const char* why) {
	g_format_error = why;
	return false;
}

#if ZANOP_EXT4_ENABLED
// True when `volume` is mounted anywhere but "/".
bool mounted_elsewhere(int volume) {
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.device_id == volume && !is_root_path(info.target)) return true;
	}
	return false;
}

// 16 bytes for the volume UUID from the time-stamp counter and the timer.
void make_uuid(uint8_t* uuid, size_t index) {
	uint64_t state = __builtin_ia32_rdtsc() ^ (Arch::Timer::ticks() << 17) ^ (index * 0x9E3779B97F4A7C15ull);
	for (size_t i = 0; i < 16; ++i) {
		state ^= state >> 33;
		state *= 0xFF51AFD7ED558CCDull;
		state ^= state >> 29;
		uuid[i] = static_cast<uint8_t>(state >> 24);
		state += __builtin_ia32_rdtsc();
	}
	uuid[6] = static_cast<uint8_t>((uuid[6] & 0x0F) | 0x40);   // version 4
	uuid[8] = static_cast<uint8_t>((uuid[8] & 0x3F) | 0x80);   // RFC 4122 variant
}
#endif
} // namespace

const char* last_format_error() { return g_format_error; }

bool format_ext4_mounted_root() { return g_format_took_root; }

bool format_ext4(size_t device_id) {
	g_format_error = "";
	g_format_took_root = false;
#if !ZANOP_EXT4_ENABLED
	(void)device_id;
	return format_failed("this kernel was built without ext4 (EXT4=0)");
#else
	BlockDevices::register_all();
	register_drivers();
	if (device_id == RAM_DEVICE || device_id >= Drivers::ATA::device_count())
		return format_failed("no such disk");
	if (BlockDevices::has_partition_table(device_id))
		return format_failed("the disk has a partition table; makefs formats unpartitioned disks only");
	const int window = BlockDevices::ext4_device(device_id);
	if (window < 0) return format_failed("disk too small for an ext4 volume");
	const int fat_volume = BlockDevices::volume_device(device_id);
	if (Bastion::root_immutable()) return format_failed("refused: the volume is sealed (Bastion)");

	// Volumes auto-mounted under /mnt are let go first (one may be this
	// disk's) and mounted again on every way out, as switch_root() does.
	release_secondary_volumes();
	struct Remount {
		~Remount() { mount_secondary_volumes(); }
	} remount;
	if (mounted_elsewhere(window) || (fat_volume >= 0 && mounted_elsewhere(fat_volume)))
		return format_failed("the disk is mounted; unmount it first");

	// The volume stops 1 MiB short of the end of the disk, where a GPT keeps
	// its backup header (`zdisk init`), as a partition made with sfdisk would.
	const VFS::BlockDevice* target = VFS::block_device(window);
	const uint64_t window_bytes = target != nullptr ? target->sector_count * target->sector_size : 0;
	const uint64_t tail = 1u << 20;
	if (window_bytes <= 2 * tail) return format_failed("disk too small for an ext4 volume");

	// The root has to be released before its disk is overwritten. If the
	// format then fails, the old root is mounted again (or the RAM disk, as at
	// boot) so the system is never left without one.
	const RootInfo root = root_info();
	const size_t previous_device = active_device;
	const bool root_here = root.volume >= 0 && BlockDevices::legacy_id(root.volume) == device_id;
	const bool take_root = root_here || root.volume < 0 || is_ram_backed();
	if (root_here && VFS::unmount("/") != VFS::Error::Ok) return format_failed("cannot release the root volume");

	uint8_t uuid[16];
	make_uuid(uuid, device_id);
	const VFS::Error made = Ext4Vfs::format(window, uuid, window_bytes - tail);
	bool ok = made == VFS::Error::Ok;
	if (!ok) {
		g_format_error = made == VFS::Error::Io ? "write error" : VFS::error_name(made);
	} else if (fat_volume >= 0 && fat_present(fat_volume)) {
		// A FAT boot sector at LBA 1 would win over the ext4 window at the
		// next mount (see mount_disk), so it goes. Only a FAT boot sector:
		// on a GPT disk LBA 1 is the primary GPT header, which must stay.
		uint8_t sector[512] = {0};
		const VFS::BlockDevice* device = VFS::block_device(fat_volume);
		if (device == nullptr || device->sector_size != sizeof(sector) ||
		    !VFS::device_write(fat_volume, 0, 1, sector)) {
			ok = false;
			g_format_error = "cannot clear the old FAT boot sector";
		}
	}

	if (ok && take_root) {
		if (switch_root(window, device_id, "ext4") && seed_system_tree()) {
			g_format_took_root = true;
			return true;
		}
		ok = false;
		g_format_error = "formatted, but the new volume did not mount";
	}
	if (ok) return true;

	if (root_here) {
		const char* name = root.fstype[0] != '\0' ? root.fstype : nullptr;
		if (VFS::mount(root.volume, "/", name) == VFS::Error::Ok) active_device = previous_device;
	}
	if (!root_mounted() && format(RAM_DEVICE)) VGA::println("fs: the root is now a RAM disk; files are lost at power off");
	return false;
#endif
}

// Mounts the volume of the device as "/" (its FAT volume, else an ext4
// partition or its ext4 window), replacing whatever was mounted there and restoring it if the new
// volume cannot be mounted.
bool mount(size_t device_id) {
	BlockDevices::register_all();
	register_drivers();
	if (device_id == RAM_DEVICE) {
		const int volume = BlockDevices::volume_device(device_id);
		return volume >= 0 && switch_root(volume, device_id, "fat");
	}
	return mount_disk(device_id);
}

MountResult mount_ext4(size_t disk) {
#if ZANOP_EXT4_ENABLED
	BlockDevices::register_all();
	register_drivers();
	if (!storage_device_exists(disk)) return MountResult::NoDisk;
	if (VFS::find_filesystem("ext4") == nullptr) return MountResult::NoExt4;
	// The partitions and the ext4 window lie inside the FAT window: never
	// mount ext4 over a disk that carries FAT (mounting replays the journal,
	// i.e. writes). See mount_disk().
	const int fat_volume = BlockDevices::volume_device(disk);
	if (fat_volume >= 0 && fat_present(fat_volume)) return MountResult::HoldsFat;
	// The first ext4 volume of the disk, in the order mount_disk() tries them.
	int candidates[MAX_CANDIDATES];
	const size_t count = ext4_candidates(disk, candidates, MAX_CANDIDATES);
	const RootInfo root = root_info();
	for (size_t i = 0; i < count; ++i) {
		if (!ext4_present(candidates[i])) continue;
		if (root.volume == candidates[i] && strcmp(root.fstype, "ext4") == 0) return MountResult::AlreadyMounted;
		return mount_ext4_volume(disk, candidates[i]) ? MountResult::Ok : MountResult::Failed;
	}
	return MountResult::NoExt4;
#else
	(void)disk;
	return MountResult::NotBuilt;
#endif
}

int ext4_device(size_t disk, bool& mounted) {
	mounted = false;
#if ZANOP_EXT4_ENABLED
	BlockDevices::register_all();
	register_drivers();
	if (!storage_device_exists(disk)) return -1;
	// The disk's first ext4 volume (as mount_ext4() picks it), else its first
	// candidate, so the check can say what is wrong with it.
	int candidates[MAX_CANDIDATES];
	const size_t count = ext4_candidates(disk, candidates, MAX_CANDIDATES);
	if (count == 0) return -1;
	int device = candidates[0];
	for (size_t i = 0; i < count; ++i) {
		if (ext4_present(candidates[i])) {
			device = candidates[i];
			break;
		}
	}
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (info.device_id == device) mounted = true;
	}
	return device;
#else
	(void)disk;
	return -1;
#endif
}

const Ext4MountFailure& ext4_mount_failure() { return g_ext4_failure; }

bool root_status(RootStatus& out) {
	const RootInfo root = root_info();
	if (root.volume < 0) return false;
	const VFS::BlockDevice* device = VFS::block_device(root.volume);
	if (device == nullptr) return false;
	if (active_device == RAM_DEVICE) out.type = RootType::RamDisk;
	else if (strcmp(root.fstype, "ext4") == 0) out.type = RootType::Ext4;
	else out.type = RootType::Fat;
	out.disk = active_device;
	copy_string(out.device, sizeof(out.device), device->name);
	out.start_lba = device->start_lba;
	out.sector_size = device->sector_size;
	out.sector_count = device->sector_count;
	out.read_only = device->read_only;
	VFS::MountInfo info;
	for (size_t index = 0; VFS::mount_info(index, info); ++index) {
		if (is_root_path(info.target) && info.read_only) out.read_only = true;
	}
	return true;
}

const char* root_type_name(RootType type) {
	switch (type) {
		case RootType::Ext4: return "ext4";
		case RootType::Fat: return "FAT";
		case RootType::RamDisk: return "RAM disk (FAT, lost at power off)";
		case RootType::None: break;
	}
	return "none";
}

bool root_usage(VolumeUsage& out) {
	out = VolumeUsage{};
	VFS::FsInfo info;
	if (VFS::statfs("/", info) != VFS::Error::Ok) return false;
	out.total_bytes = info.total_bytes;
	out.free_bytes = info.free_bytes;
#if ZANOP_EXT4_ENABLED
	const RootInfo root = root_info();
	Ext4Vfs::VolumeStats stats;
	if (root.volume >= 0 && strcmp(root.fstype, "ext4") == 0 &&
	    Ext4Vfs::volume_stats(root.volume, stats) == VFS::Error::Ok) {
		out.has_blocks = true;
		out.block_size = stats.block_size;
		out.blocks_total = stats.blocks_total;
		out.blocks_free = stats.blocks_free;
		out.inodes_total = stats.inodes_total;
		out.inodes_free = stats.inodes_free;
		out.groups = stats.group_count;
		out.journal = stats.journal;
		copy_string(out.label, sizeof(out.label), stats.volume_name);
	}
#endif
	return true;
}

bool unmount() {
	if (VFS::mount_count() == 0) return true;
	const VFS::Error synced = VFS::sync_all();
	const VFS::Error unmounted = VFS::unmount_all();
	active_device = 0;
	return synced == VFS::Error::Ok && unmounted == VFS::Error::Ok;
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

// Reason the last removal refused (see last_remove_error() in fs.hpp).
static const char* g_remove_error = "";

static bool refuse(const char* why) { g_remove_error = why; return false; }

// Maps a VFS result to the removal verdict and remembers the reason.
static bool removal_result(VFS::Error error) {
	switch (error) {
		case VFS::Error::Ok:          g_remove_error = ""; return true;
		case VFS::Error::NotFound:    return refuse("not found");
		case VFS::Error::NotEmpty:    return refuse("the folder is not empty");
		case VFS::Error::IsDirectory: return refuse("it is a folder");
		case VFS::Error::NotDirectory:return refuse("it is not a folder");
		case VFS::Error::ReadOnly:    return refuse("the volume is read-only");
		case VFS::Error::Busy:        return refuse("it is in use");
		default:                      return refuse("the volume refused it");
	}
}

const char* last_remove_error() { return g_remove_error; }

// The trees Bastion's per-path seal covers: /system, /etc and /boot, as
// bastion.hpp documents. Everywhere else (the user's own files and folders) is
// removable whenever the gate is open. `normalized` has "//", "." and ".."
// collapsed already.
static bool in_sealed_tree(const char* normalized) {
	static const char* const trees[] = { "/system", "/etc", "/boot" };
	for (const char* tree : trees) {
		size_t length = string_length(tree);
		size_t index = 0;
		while (index < length && normalized[index] == tree[index]) ++index;
		if (index == length && (normalized[length] == '\0' || normalized[length] == '/')) return true;
	}
	return false;
}

// True when Bastion refuses removing this path. Bastion hashes the exact
// spelling, so both the spelling the caller used and the canonical one the VFS
// will act on are asked: "/a/../P", "//P" and "P" must not dodge a sealed "/P".
static bool bastion_seals(const char* path, const char* normalized) {
	if (!in_sealed_tree(normalized)) return false;
	return Bastion::path_sealed(path) || Bastion::path_sealed(normalized);
}

static bool remove_file_internal(const char* path, bool allow_system) {
	g_remove_error = "";
	if (path == nullptr) return refuse("invalid path");
	if (Bastion::root_immutable()) return refuse("the volume is sealed by Bastion");
	char vfs[NAME_SIZE + 1];
	if (!normalized(path, vfs, sizeof(vfs)) || is_root_path(vfs)) return refuse("invalid path");
	if (bastion_seals(path, vfs)) return refuse("protected by Bastion");
	if (!allow_system && is_system_path(vfs)) return refuse("system files cannot be removed");
	return removal_result(VFS::unlink(vfs));
}

bool remove_file(const char* path) { return remove_file_internal(path, false); }
bool remove_file_force(const char* path) { return remove_file_internal(path, true); }

bool remove_directory(const char* path) {
	g_remove_error = "";
	if (path == nullptr) return refuse("invalid path");
	if (Bastion::root_immutable()) return refuse("the volume is sealed by Bastion");
	char vfs[NAME_SIZE + 1];
	if (!normalized(path, vfs, sizeof(vfs)) || is_root_path(vfs)) return refuse("invalid path");   // cannot remove "/"
	if (bastion_seals(path, vfs)) return refuse("protected by Bastion");
	if (is_system_path(vfs)) return refuse("system folders cannot be removed");
	return removal_result(VFS::rmdir(vfs));                  // refuses non-empty dirs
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
