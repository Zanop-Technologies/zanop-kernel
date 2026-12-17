// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- boot-time block devices for the VFS. See blockdev.hpp.

#include "blockdev.hpp"
#include "vfs.hpp"
#include "../drivers/ata.hpp"
#include "fatfs/diskio.h"

#ifndef ZANOP_EXT4_ENABLED
#define ZANOP_EXT4_ENABLED 0
#endif

namespace FS {
namespace BlockDevices {

namespace {

constexpr uint32_t SECTOR_SIZE = 512;
constexpr uint32_t ATA_CHUNK = 128;                  // sectors per ATA command
constexpr uint64_t ATA_MAX_SECTORS = 0x10000000ull;  // LBA28 limit of the driver

// Builds "<prefix><index>" or "<prefix><index>v1" (index is a single digit
// for ATA, which tops out at 4 disks).
void make_name(char* out, size_t capacity, const char* prefix, size_t index, bool window) {
	size_t used = 0;
	while (*prefix != '\0' && used + 1 < capacity) out[used++] = *prefix++;
	// Full decimal index, so disk 10 can never alias disk 0.
	char digits[20];
	size_t count = 0;
	do { digits[count++] = static_cast<char>('0' + index % 10); index /= 10; } while (index != 0);
	while (count != 0 && used + 1 < capacity) out[used++] = digits[--count];
	if (window) {
		const char* suffix = "v1";
		while (*suffix != '\0' && used + 1 < capacity) out[used++] = *suffix++;
	}
	out[used] = '\0';
}

#if ZANOP_EXT4_ENABLED
void make_ext4_name(char* out, size_t capacity, const char* prefix, size_t index) {
	make_name(out, capacity, prefix, index, false);
	size_t used = 0;
	while (out[used] != '\0') ++used;
	if (used + 1 < capacity) { out[used++] = 'e'; out[used] = '\0'; }
}
#endif

bool ata_read(void* ctx, VFS::u64 lba, VFS::u32 count, VFS::u8* buffer) {
	const size_t device = reinterpret_cast<size_t>(ctx);
	while (count != 0) {
		if (lba > 0xFFFFFFFFull) return false;
		const uint32_t chunk = count > ATA_CHUNK ? ATA_CHUNK : count;
		if (!Drivers::ATA::read_sectors(device, static_cast<uint32_t>(lba),
		                                static_cast<uint8_t>(chunk), buffer)) return false;
		lba += chunk;
		count -= chunk;
		buffer += static_cast<size_t>(chunk) * SECTOR_SIZE;
	}
	return true;
}

bool ata_write(void* ctx, VFS::u64 lba, VFS::u32 count, const VFS::u8* buffer) {
	const size_t device = reinterpret_cast<size_t>(ctx);
	while (count != 0) {
		if (lba > 0xFFFFFFFFull) return false;
		const uint32_t chunk = count > ATA_CHUNK ? ATA_CHUNK : count;
		if (!Drivers::ATA::write_sectors(device, static_cast<uint32_t>(lba),
		                                 static_cast<uint8_t>(chunk), buffer)) return false;
		lba += chunk;
		count -= chunk;
		buffer += static_cast<size_t>(chunk) * SECTOR_SIZE;
	}
	return true;
}

bool ram_read(void*, VFS::u64 lba, VFS::u32 count, VFS::u8* buffer) {
	if (lba > 0xFFFFFFFFull) return false;
	return ramdisk_read(static_cast<unsigned>(lba), count, buffer) != 0;
}

bool ram_write(void*, VFS::u64 lba, VFS::u32 count, const VFS::u8* buffer) {
	if (lba > 0xFFFFFFFFull) return false;
	return ramdisk_write(static_cast<unsigned>(lba), count, buffer) != 0;
}

// Registers the whole-disk entry and the legacy volume window. Existing names
// are left alone so register_all() can run again.
void register_pair(const char* prefix, size_t index, void* ctx, uint64_t sectors, bool is_ram) {
	VFS::BlockDevice device{};
	device.sector_size = SECTOR_SIZE;
	device.read_only = false;
	device.ctx = ctx;
	device.read = is_ram ? ram_read : ata_read;
	device.write = is_ram ? ram_write : ata_write;

	// The whole-disk entry is read-only: it overlaps the volume window and holds
	// LBA 0 (the Bastion attestation record), so nothing writes through it.
	make_name(device.name, sizeof(device.name), prefix, index, false);
	if (VFS::find_block_device(device.name) < 0) {
		device.read_only = true;
		device.sector_count = sectors;
		device.start_lba = 0;
		VFS::register_block_device(device);
	}

	device.read_only = false;
	make_name(device.name, sizeof(device.name), prefix, index, true);
	if (sectors > VOLUME_START_LBA && VFS::find_block_device(device.name) < 0) {
		device.sector_count = sectors - VOLUME_START_LBA;
		device.start_lba = VOLUME_START_LBA;
		VFS::register_block_device(device);
	}

#if ZANOP_EXT4_ENABLED
	if (!is_ram) {
		make_ext4_name(device.name, sizeof(device.name), prefix, index);
		if (sectors > EXT4_START_LBA && VFS::find_block_device(device.name) < 0) {
			device.sector_count = sectors - EXT4_START_LBA;
			device.start_lba = EXT4_START_LBA;
			VFS::register_block_device(device);
		}
	}
#endif
}

} // namespace

void register_all() {
	for (size_t index = 0; index < Drivers::ATA::device_count(); ++index) {
		const Drivers::ATA::DeviceInfo* info = Drivers::ATA::device_info(index);
		if (info == nullptr) continue;
		const uint64_t sectors = info->sectors > ATA_MAX_SECTORS ? ATA_MAX_SECTORS : info->sectors;
		register_pair("ata", index, reinterpret_cast<void*>(index), sectors, false);
	}
	register_pair("ram", 0, nullptr, DISKIO_RAM_SECTORS, true);
}

int volume_device(size_t index) {
	char name[VFS::NAME_MAX_LEN];
	if (index == RAM_DEVICE) make_name(name, sizeof(name), "ram", 0, true);
	else make_name(name, sizeof(name), "ata", index, true);
	return VFS::find_block_device(name);
}

int ext4_device(size_t index) {
#if ZANOP_EXT4_ENABLED
	char name[VFS::NAME_MAX_LEN];
	make_ext4_name(name, sizeof(name), "ata", index);
	return VFS::find_block_device(name);
#else
	(void)index;
	return -1;
#endif
}

size_t legacy_id(int vfs_id) {
	if (vfs_id < 0) return static_cast<size_t>(-1);
	if (vfs_id == volume_device(RAM_DEVICE)) return RAM_DEVICE;
	for (size_t index = 0; index < Drivers::ATA::device_count(); ++index) {
		if (vfs_id == volume_device(index)) return index;
		const int window = ext4_device(index);          // same physical disk
		if (window >= 0 && vfs_id == window) return index;
	}
	return static_cast<size_t>(-1);
}

} // namespace BlockDevices
} // namespace FS
