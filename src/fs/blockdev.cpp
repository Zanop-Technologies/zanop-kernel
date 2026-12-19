// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- boot-time block devices for the VFS. See blockdev.hpp.

#include "blockdev.hpp"
#include "vfs.hpp"
#include "partition.hpp"
#include "../drivers/ata.hpp"
#include "../drivers/sdhci.hpp"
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
constexpr size_t MAX_DISKS = 4;

// Appends the decimal `value` to `out` (which holds `used` characters).
size_t append_number(char* out, size_t capacity, size_t used, size_t value) {
	char digits[20];
	size_t count = 0;
	do { digits[count++] = static_cast<char>('0' + value % 10); value /= 10; } while (value != 0);
	while (count != 0 && used + 1 < capacity) out[used++] = digits[--count];
	out[used] = '\0';
	return used;
}

// Builds "<prefix><index><suffix>": "ata0", "ata0v1", "ata0e". The full
// decimal index is used, so disk 10 can never alias disk 0.
size_t make_name(char* out, size_t capacity, const char* prefix, size_t index, const char* suffix = "") {
	size_t used = 0;
	while (*prefix != '\0' && used + 1 < capacity) out[used++] = *prefix++;
	used = append_number(out, capacity, used, index);
	while (*suffix != '\0' && used + 1 < capacity) out[used++] = *suffix++;
	out[used] = '\0';
	return used;
}

// "<prefix><disk>pM": partition M of a disk.
void make_partition_name(char* out, size_t capacity, const char* prefix,
                         size_t disk, uint32_t number) {
	const size_t used = make_name(out, capacity, prefix, disk, "p");
	append_number(out, capacity, used, number);
}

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

bool sd_read(void* ctx, VFS::u64 lba, VFS::u32 count, VFS::u8* buffer) {
	const size_t device = reinterpret_cast<size_t>(ctx);
	if (lba > 0xFFFFFFFFull) return false;
	return Drivers::SDHCI::read_sectors(device, static_cast<uint32_t>(lba),
	                                    count, buffer);
}

bool sd_write(void* ctx, VFS::u64 lba, VFS::u32 count, const VFS::u8* buffer) {
	const size_t device = reinterpret_cast<size_t>(ctx);
	if (lba > 0xFFFFFFFFull) return false;
	return Drivers::SDHCI::write_sectors(device, static_cast<uint32_t>(lba),
	                                     count, buffer);
}

bool ram_read(void*, VFS::u64 lba, VFS::u32 count, VFS::u8* buffer) {
	if (lba > 0xFFFFFFFFull) return false;
	return ramdisk_read(static_cast<unsigned>(lba), count, buffer) != 0;
}

bool ram_write(void*, VFS::u64 lba, VFS::u32 count, const VFS::u8* buffer) {
	if (lba > 0xFFFFFFFFull) return false;
	return ramdisk_write(static_cast<unsigned>(lba), count, buffer) != 0;
}

Partitions::Table g_ata_tables[MAX_DISKS];
bool g_ata_scanned[MAX_DISKS];
Partitions::Table g_sd_tables[MAX_DISKS];
bool g_sd_scanned[MAX_DISKS];

bool ata_read_sector(void* ctx, Partitions::u64 lba, Partitions::u8* buffer) {
	return ata_read(ctx, lba, 1, buffer);
}

bool sd_read_sector(void* ctx, Partitions::u64 lba, Partitions::u8* buffer) {
	return sd_read(ctx, lba, 1, buffer);
}

bool is_sd_disk(size_t disk) {
	return disk >= SD_DEVICE_BASE && disk - SD_DEVICE_BASE < MAX_DISKS;
}

size_t disk_index(size_t disk) {
	return is_sd_disk(disk) ? disk - SD_DEVICE_BASE : disk;
}

Partitions::Table* table_for(size_t disk) {
	const size_t index = disk_index(disk);
	if (index >= MAX_DISKS) return nullptr;
	return is_sd_disk(disk) ? &g_sd_tables[index] : &g_ata_tables[index];
}

bool* scanned_for(size_t disk) {
	const size_t index = disk_index(disk);
	if (index >= MAX_DISKS) return nullptr;
	return is_sd_disk(disk) ? &g_sd_scanned[index] : &g_ata_scanned[index];
}

const Partitions::Table* table_of(size_t disk) {
	Partitions::Table* table = table_for(disk);
	const bool* scanned = scanned_for(disk);
	return table == nullptr || scanned == nullptr || !*scanned ? nullptr : table;
}

using ReadDevice = bool (*)(void*, VFS::u64, VFS::u32, VFS::u8*);
using WriteDevice = bool (*)(void*, VFS::u64, VFS::u32, const VFS::u8*);
using ReadSector = bool (*)(void*, Partitions::u64, Partitions::u8*);

// Registers a disk and its legacy volume window, partitions, and bare ext4
// window. Existing names are left alone so register_all() is repeatable.
void register_pair(const char* prefix, size_t index, void* ctx, uint64_t sectors,
                   bool is_ram, ReadDevice read, WriteDevice write,
                   ReadSector read_sector, Partitions::Table* table,
                   bool* scanned) {
	VFS::BlockDevice device{};
	device.sector_size = SECTOR_SIZE;
	device.read_only = false;
	device.ctx = ctx;
	device.read = read;
	device.write = write;

	// The whole-disk entry is read-only: it overlaps the volume window and holds
	// LBA 0 (the Bastion attestation record), so nothing writes through it.
	make_name(device.name, sizeof(device.name), prefix, index);
	if (VFS::find_block_device(device.name) < 0) {
		device.read_only = true;
		device.sector_count = sectors;
		device.start_lba = 0;
		VFS::register_block_device(device);
	}

	device.read_only = false;
	make_name(device.name, sizeof(device.name), prefix, index, "v1");
	if (sectors > VOLUME_START_LBA && VFS::find_block_device(device.name) < 0) {
		device.sector_count = sectors - VOLUME_START_LBA;
		device.start_lba = VOLUME_START_LBA;
		VFS::register_block_device(device);
	}

	if (is_ram || index >= MAX_DISKS || table == nullptr || scanned == nullptr ||
	    read_sector == nullptr) return;

	if (!*scanned) {
		Partitions::read_table(read_sector, ctx, sectors, *table);
		*scanned = true;
	}
	for (size_t slot = 0; slot < table->count; ++slot) {
		const Partitions::Partition& part = table->entries[slot];
		make_partition_name(device.name, sizeof(device.name), prefix, index, part.number);
		if (VFS::find_block_device(device.name) >= 0) continue;
		device.start_lba = part.start_lba;
		device.sector_count = part.sector_count;
		VFS::register_block_device(device);
	}

#if ZANOP_EXT4_ENABLED
	// The fixed LBA-2048 window is only for disks without a partition table
	// (images made by writing a bare filesystem at 1 MiB). On a partitioned
	// disk it could land inside some other partition's data.
	if (table->scheme == Partitions::Scheme::None) {
		make_name(device.name, sizeof(device.name), prefix, index, "e");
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
		register_pair("ata", index, reinterpret_cast<void*>(index), sectors, false,
		              ata_read, ata_write, ata_read_sector, &g_ata_tables[index],
		              &g_ata_scanned[index]);
	}
	for (size_t index = 0; index < Drivers::SDHCI::device_count() &&
	                        index < MAX_DISKS; ++index) {
		const Drivers::SDHCI::DeviceInfo* info = Drivers::SDHCI::device_info(index);
		if (info == nullptr) continue;
		register_pair("sd", index, reinterpret_cast<void*>(index), info->sectors, false,
		              sd_read, sd_write, sd_read_sector, &g_sd_tables[index],
		              &g_sd_scanned[index]);
	}
	register_pair("ram", 0, nullptr, DISKIO_RAM_SECTORS, true,
	              ram_read, ram_write, nullptr, nullptr, nullptr);
}

int volume_device(size_t index) {
	char name[VFS::NAME_MAX_LEN];
	if (index == RAM_DEVICE) make_name(name, sizeof(name), "ram", 0, "v1");
	else if (is_sd_disk(index)) {
		const size_t card = index - SD_DEVICE_BASE;
		if (card >= Drivers::SDHCI::device_count()) return -1;
		make_name(name, sizeof(name), "sd", card, "v1");
	} else {
		if (index >= Drivers::ATA::device_count()) return -1;
		make_name(name, sizeof(name), "ata", index, "v1");
	}
	return VFS::find_block_device(name);
}

int ext4_device(size_t index) {
#if ZANOP_EXT4_ENABLED
	char name[VFS::NAME_MAX_LEN];
	if (is_sd_disk(index)) {
		const size_t card = index - SD_DEVICE_BASE;
		if (card >= Drivers::SDHCI::device_count()) return -1;
		make_name(name, sizeof(name), "sd", card, "e");
	} else {
		if (index >= Drivers::ATA::device_count()) return -1;
		make_name(name, sizeof(name), "ata", index, "e");
	}
	return VFS::find_block_device(name);
#else
	(void)index;
	return -1;
#endif
}

bool has_partition_table(size_t index) {
	const Partitions::Table* table = table_of(index);
	return table != nullptr && table->scheme != Partitions::Scheme::None;
}

size_t partition_count(size_t index) {
	const Partitions::Table* table = table_of(index);
	return table == nullptr ? 0 : table->count;
}

int partition_device(size_t index, size_t slot) {
	const Partitions::Table* table = table_of(index);
	if (table == nullptr || slot >= table->count) return -1;
	char name[VFS::NAME_MAX_LEN];
	make_partition_name(name, sizeof(name), is_sd_disk(index) ? "sd" : "ata",
	                    disk_index(index), table->entries[slot].number);
	return VFS::find_block_device(name);
}

bool partition_is_linux(size_t index, size_t slot) {
	const Partitions::Table* table = table_of(index);
	return table != nullptr && slot < table->count && table->entries[slot].linux_fs;
}

size_t legacy_id(int vfs_id) {
	if (vfs_id < 0) return static_cast<size_t>(-1);
	if (vfs_id == volume_device(RAM_DEVICE)) return RAM_DEVICE;
	for (size_t index = 0; index < Drivers::ATA::device_count(); ++index) {
		if (vfs_id == volume_device(index)) return index;
		const int window = ext4_device(index);          // same physical disk
		if (window >= 0 && vfs_id == window) return index;
		for (size_t slot = 0; slot < partition_count(index); ++slot) {
			if (vfs_id == partition_device(index, slot)) return index;
		}
	}
	for (size_t index = 0; index < Drivers::SDHCI::device_count() &&
	                        index < MAX_DISKS; ++index) {
		const size_t disk = SD_DEVICE_BASE + index;
		if (vfs_id == volume_device(disk)) return disk;
		const int window = ext4_device(disk);
		if (window >= 0 && vfs_id == window) return disk;
		for (size_t slot = 0; slot < partition_count(disk); ++slot) {
			if (vfs_id == partition_device(disk, slot)) return disk;
		}
	}
	return static_cast<size_t>(-1);
}

} // namespace BlockDevices
} // namespace FS
