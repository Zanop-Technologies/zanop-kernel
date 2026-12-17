// SPDX-License-Identifier: AGPL-3.0-or-later
// Zanop OS -- host test support for the ext4 driver (tests/fs/test_ext4.cpp).
//
// Built with the same freestanding shim as the kernel's lwext4 port (it cannot
// share a translation unit with the hosted test, whose libc headers clash with
// the shim's types). It exposes lwext4's mkfs on a caller-supplied block
// device with every knob the tests vary (ext2/3/4, journal, block size); the
// kernel's own path, FS::Ext4Vfs::format(), always makes journalled ext4.
#include "../../src/fs/ext4/zanop_ext4_shim.h"
#include "../../src/fs/ext4/ext4.h"
#include "../../src/fs/ext4/ext4_blockdev.h"
#include "../../src/fs/ext4/ext4_mkfs.h"

namespace {

typedef bool (*ReadFn)(void* ctx, uint64_t lba, uint32_t count, uint8_t* buffer);
typedef bool (*WriteFn)(void* ctx, uint64_t lba, uint32_t count, const uint8_t* buffer);

struct Target {
	void* ctx;
	ReadFn read;
	WriteFn write;
};

Target g_target;
uint8_t g_window[4096];

int t_open(struct ext4_blockdev* bdev) {
	bdev->lg_bsize = bdev->bdif->ph_bsize;
	bdev->lg_bcnt = bdev->part_size / bdev->lg_bsize;
	return EOK;
}
int t_read(struct ext4_blockdev*, void* buffer, uint64_t block, uint32_t count) {
	return g_target.read(g_target.ctx, block, count, static_cast<uint8_t*>(buffer)) ? EOK : EIO;
}
int t_write(struct ext4_blockdev*, const void* buffer, uint64_t block, uint32_t count) {
	return g_target.write(g_target.ctx, block, count, static_cast<const uint8_t*>(buffer)) ? EOK : EIO;
}
int t_nop(struct ext4_blockdev*) { return EOK; }

} // namespace

// Formats `sectors` x `sector_size` bytes as ext2/3/4 (fs_type 2, 3 or 4).
// Returns 0 on success, otherwise an lwext4 errno value.
extern "C" int zt_ext4_mkfs(void* ctx, ReadFn read, WriteFn write, uint64_t sectors,
                            uint32_t sector_size, int fs_type, int journal,
                            uint32_t block_size) {
	g_target.ctx = ctx;
	g_target.read = read;
	g_target.write = write;

	struct ext4_blockdev_iface iface;
	memset(&iface, 0, sizeof(iface));
	iface.open = t_open;
	iface.bread = t_read;
	iface.bwrite = t_write;
	iface.close = t_nop;
	iface.lock = t_nop;
	iface.unlock = t_nop;
	iface.ph_bsize = sector_size;
	iface.ph_bcnt = sectors;
	iface.ph_bbuf = g_window;

	struct ext4_blockdev bdev;
	memset(&bdev, 0, sizeof(bdev));
	bdev.bdif = &iface;
	bdev.part_offset = 0;
	bdev.part_size = sectors * sector_size;

	struct ext4_fs fs;
	memset(&fs, 0, sizeof(fs));
	struct ext4_mkfs_info info;
	memset(&info, 0, sizeof(info));
	info.block_size = block_size;
	info.journal = journal != 0;
	return ext4_mkfs(&fs, &bdev, &info, fs_type);
}

// Renames through lwext4 directly: the VFS has no rename operation yet, and
// the crash tests need one as a journalled operation. Both paths are lwext4
// paths, i.e. they carry the driver's mount point ("/z0/old" for the first
// volume, see to_ext_path() in src/fs/ext4_vfs.cpp). Returns an lwext4 errno.
extern "C" int zt_ext4_rename(const char* from, const char* to) {
	return ext4_frename(from, to);
}
