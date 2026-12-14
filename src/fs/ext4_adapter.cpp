// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- ext4 block-device adapter (bridges lwext4 blockdev onto ATA/RAM).
//
// EIO spellings below use the lwext4 errno value (5) spelled through the
// library's own errno header, keeping the adapter out of the kernel's
// POSIX errno namespace.
#define ZEIO 5
//
// Bridges lwext4's struct ext4_blockdev (src/fs/ext4/ext4_blockdev.h) onto
// Zanop's ATA driver / RAM disk, the same backing store the FAT backend
// uses. One lwext4 device is created per Zanop disk id on demand.
//
// Original to Zanop (AGPL-3.0); the lwext4 library it adapts stays
// BSD-3-Clause (see README.md).

#include "ext4_adapter.hpp"
#include "ext4/ext4_blockdev.h"
#include "ext4/ext4_config.h"
#include "ext4/zanop_ext4_shim.h"
#include "fatfs/diskio.h"
#include "../drivers/ata.hpp"
#include "../drivers/serial.hpp"
// offsetof via the compiler builtin; <stddef.h>'s max_align_t clashes with
// the kernel types on this freestanding target.
#ifndef ZANOP_OFFSETOF
#define ZANOP_OFFSETOF(t, m) __builtin_offsetof(t, m)
#endif

using fs_ramdisk_read_t = int (*)(uint32_t, uint32_t, uint8_t*);
using fs_ramdisk_write_t = int (*)(uint32_t, uint32_t, const uint8_t*);


namespace FS {
namespace Ext4 {

namespace {

constexpr uint32_t SECTOR = 512;
constexpr int MAX_DEVICES = 4;

struct Binding {
    bool                used;
    size_t              device_id;   // Zanop ATA device index / RAM device
    uint32_t            start_lba;
    struct ext4_blockdev bdev;
    struct ext4_blockdev_iface iface;
    uint8_t             win[SECTOR];
};

Binding bindings[MAX_DEVICES];

const struct ext4_blockdev_ops* null_ops = nullptr;

Binding* binding_of(struct ext4_blockdev* bd) {
    return reinterpret_cast<Binding*>(
        reinterpret_cast<uint8_t*>(bd) - ZANOP_OFFSETOF(Binding, bdev));
}

static int read_blocks(struct ext4_blockdev* bd, void* buf, uint64_t block,
                    uint32_t count) {
    Binding* b = binding_of(bd);
    uint8_t* dst = static_cast<uint8_t*>(buf);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t sector[SECTOR];
        if (b->device_id == DISKIO_RAM_DEVICE) {
            if (!ramdisk_read(static_cast<uint32_t>(block + i + b->start_lba),
                              1, sector))
                return ZEIO;
        } else if (!Drivers::ATA::read_sectors(
                       static_cast<uint8_t>(b->device_id),
                       static_cast<uint32_t>(block + i + b->start_lba), 1,
                       sector)) {
            return ZEIO;
        }
        for (int j = 0; j < SECTOR; ++j) dst[j] = sector[j];
        dst += SECTOR;
    }
    return (int64_t)(count * SECTOR);
}

static int write_blocks(struct ext4_blockdev* bd, const void* buf,
                     uint64_t block, uint32_t count) {
    Binding* b = binding_of(bd);
    const uint8_t* src = static_cast<const uint8_t*>(buf);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t sector[SECTOR];
        for (int j = 0; j < SECTOR; ++j) sector[j] = src[j];
        bool ok;
        if (b->device_id == DISKIO_RAM_DEVICE) {
            ok = ramdisk_write(static_cast<uint32_t>(block + i + b->start_lba),
                               1, sector) != 0;
        } else {
            ok = Drivers::ATA::write_sectors(
                static_cast<uint8_t>(b->device_id),
                static_cast<uint32_t>(block + i + b->start_lba), 1, sector);
        }
        if (!ok) return ZEIO;
        src += SECTOR;
    }
    return (int64_t)(count * SECTOR);
}

static int close_blocks(struct ext4_blockdev* bd) { (void)bd; return 0; }
static int lock_blocks(struct ext4_blockdev* bd) { (void)bd; return 0; }
static int unlock_blocks(struct ext4_blockdev* bd) { (void)bd; return 0; }

} // namespace

struct ext4_blockdev* acquire(size_t device_id, uint32_t start_lba) {
    Binding* free_slot = nullptr;
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (bindings[i].used && bindings[i].device_id == device_id)
            return &bindings[i].bdev;   // already bound
        if (!bindings[i].used && free_slot == nullptr) free_slot = &bindings[i];
    }
    if (free_slot == nullptr) return nullptr;

    uint64_t sectors = 0;
    if (device_id == DISKIO_RAM_DEVICE) {
        sectors = DISKIO_RAM_SECTORS;
    } else {
        const Drivers::ATA::DeviceInfo* info =
            Drivers::ATA::device_info(device_id);
        if (info == nullptr) return nullptr;
        sectors = info->sectors;
    }
    if (sectors <= start_lba) return nullptr;

    free_slot->used = true;
    free_slot->device_id = device_id;
    free_slot->start_lba = start_lba;

    auto& iface = free_slot->iface;
    iface.open = nullptr;
    iface.bread = read_blocks;
    iface.bwrite = write_blocks;
    iface.close = close_blocks;
    iface.lock = lock_blocks;
    iface.unlock = unlock_blocks;
    iface.ph_bsize = SECTOR;
    iface.ph_bcnt = sectors - start_lba;
    iface.ph_bbuf = free_slot->win;
    iface.ph_refctr = 0;
    iface.bread_ctr = 0;
    iface.bwrite_ctr = 0;

    auto& bd = free_slot->bdev;
    bd.bdif = &iface;
    bd.part_offset = 0;
    bd.part_size = (sectors - start_lba) * SECTOR;
    bd.bc = nullptr;
    bd.lg_bsize = SECTOR;
    bd.lg_bcnt = sectors - start_lba;
    bd.cache_write_back = 0;
    bd.fs = nullptr;

    return &bd;
}

void release(size_t device_id) {
    for (int i = 0; i < MAX_DEVICES; ++i) {
        if (bindings[i].used && bindings[i].device_id == device_id) {
            bindings[i].used = false;
            return;
        }
    }
}

} // namespace Ext4
} // namespace FS
