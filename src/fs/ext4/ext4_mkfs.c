/*
 * Copyright (c) 2015 Grzegorz Kostka (kostka.grzegorz@gmail.com)
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 *   notice, this list of conditions and the following disclaimer.
 * - Redistributions in binary form must reproduce the above copyright
 *   notice, this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 * - The name of the author may not be used to endorse or promote products
 *   derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/** @addtogroup lwext4
 * @{
 */
/**
 * @file  ext4_mkfs.c
 * @brief
 */

#include "ext4_config.h"
#include "zanop_ext4_shim.h"
#include "ext4_types.h"
#include "ext4_misc.h"
#include "ext4_errno.h"
#include "ext4_debug.h"

#include "ext4_super.h"
#include "ext4_block_group.h"
#include "ext4_dir.h"
#include "ext4_dir_idx.h"
#include "ext4_fs.h"
#include "ext4_inode.h"
#include "ext4_ialloc.h"
#include "ext4_mkfs.h"

/* inttypes.h: see zanop_ext4_shim.h */
/* string.h: see zanop_ext4_shim.h */

static int sb2info(struct ext4_sblock *sb, struct ext4_mkfs_info *info)
{
        if (to_le16(sb->magic) != EXT4_SUPERBLOCK_MAGIC)
                return EINVAL;

	info->block_size = 1024 << to_le32(sb->log_block_size);
	info->blocks_per_group = to_le32(sb->blocks_per_group);
	info->inodes_per_group = to_le32(sb->inodes_per_group);
	info->inode_size = to_le16(sb->inode_size);
	info->inodes = to_le32(sb->inodes_count);
	info->feat_ro_compat = to_le32(sb->features_read_only);
	info->feat_compat = to_le32(sb->features_compatible);
	info->feat_incompat = to_le32(sb->features_incompatible);
	info->bg_desc_reserve_blocks = to_le16(sb->s_reserved_gdt_blocks);
	info->label = NULL; /* Zanop: upstream pointed into the freed superblock */
	info->len = (uint64_t)info->block_size * ext4_sb_get_blocks_cnt(sb);
	info->dsc_size = to_le16(sb->desc_size);

	return EOK;
}

/*
 * Zanop: the formatter below replaces upstream lwext4's mkfs, which built the
 * volume through the block cache and then allocated inodes 1..11 as empty
 * regular files. e2fsck rejected the result: the journal and resize inodes
 * were "in use" with mode 0, the free block count of a short last group was
 * wrong, and has_journal could never be honoured. It also needed a block-group
 * descriptor array and a cache of 4 KiB buffers on the heap, which the 100 KiB
 * kernel heap cannot spare.
 *
 * This version computes the whole layout up front and writes every metadata
 * block directly, one block at a time through a single buffer:
 *
 *   per group   [superblock + GDT (sparse_super groups only)]
 *               [block bitmap][inode bitmap][inode table] [data ...]
 *   group 0     data starts with the root and lost+found directory blocks
 *   journal     one contiguous run in the first group with room for it
 *
 * No flex_bg, meta_bg, 64bit or resize inode (reserved GDT blocks = 0). ext4
 * volumes get uninit_bg (gdt_csum): groups other than 0 are marked
 * INODE_UNINIT and their inode tables are left for lwext4 to zero on first use
 * (see ext4_fs_get_block_group_ref), like mke2fs -E lazy_itable_init. ext2 and
 * ext3 have no group checksums, so their inode tables are all zeroed here.
 *
 * The journal area is not zeroed (mke2fs -E lazy_journal_init): s_start = 0
 * marks the journal empty, and its first sequence number comes from the UUID,
 * so blocks left over from an older journal on the same disk never match a
 * transaction lwext4 would replay.
 */

#define MKFS_MIN_JOURNAL 1024u          /* jbd2 refuses smaller journals */
#define MKFS_ROOT_PERM 0755u
#define MKFS_LPF_PERM 0700u
#define MKFS_JOURNAL_PERM 0600u
#define MKFS_DESC_SIZE 32u              /* no 64bit feature: 32-byte descriptors */
#define MKFS_INODE_SIZE 256u
#define MKFS_EXTRA_ISIZE ((uint16_t)(sizeof(struct ext4_inode) - EXT4_GOOD_OLD_INODE_SIZE))

struct mkfs_layout {
	uint32_t bs;            /* block size */
	uint32_t first_data;    /* 1 with 1 KiB blocks (block 0 is the boot block), else 0 */
	uint32_t blocks;        /* blocks_count */
	uint32_t bpg;           /* blocks per group */
	uint32_t ipg;           /* inodes per group */
	uint32_t groups;
	uint32_t gdt_blocks;    /* group descriptor table blocks */
	uint32_t itb;           /* inode table blocks per group */
	uint32_t inode_size;
	uint32_t feat_compat;
	uint32_t feat_incompat;
	uint32_t feat_ro;
	bool extents;
	bool lazy;              /* uninit_bg: leave inode tables of groups > 0 alone */

	bool journal;
	uint32_t jblocks;       /* journal length in blocks */
	uint32_t jmap;          /* indirect blocks of a block-mapped journal (ext3) */
	uint32_t jgroup;        /* group the journal lives in */
	uint32_t jstart;        /* first block of the journal area (map blocks first) */
	uint32_t jseq;          /* first transaction id */

	uint32_t root_block;
	uint32_t lpf_block;
	uint8_t uuid[UUID_SIZE];
	uint32_t hash_seed[4];
};

static bool mk_has_super(const struct mkfs_layout *l, uint32_t g)
{
	if (!(l->feat_ro & EXT4_FRO_COM_SPARSE_SUPER))
		return true;
	return ext4_sb_sparse(g);
}

static uint32_t mk_group_start(const struct mkfs_layout *l, uint32_t g)
{
	return l->first_data + g * l->bpg;
}

static uint32_t mk_group_size(const struct mkfs_layout *l, uint32_t g)
{
	if (g == l->groups - 1)
		return l->blocks - mk_group_start(l, g);
	return l->bpg;
}

/* Blocks at the start of the group taken by superblock, GDT, bitmaps and the
 * inode table. */
static uint32_t mk_meta_blocks(const struct mkfs_layout *l, uint32_t g)
{
	uint32_t n = 2 + l->itb;
	if (mk_has_super(l, g))
		n += 1 + l->gdt_blocks;
	return n;
}

static uint32_t mk_block_bitmap(const struct mkfs_layout *l, uint32_t g)
{
	uint32_t b = mk_group_start(l, g);
	if (mk_has_super(l, g))
		b += 1 + l->gdt_blocks;
	return b;
}

/* Data blocks used right after the metadata of group g: everything a fresh
 * volume uses is one contiguous run from the start of its group. */
static uint32_t mk_used_blocks(const struct mkfs_layout *l, uint32_t g)
{
	uint32_t n = mk_meta_blocks(l, g);
	if (g == 0)
		n += 2;                         /* root, lost+found */
	if (l->journal && g == l->jgroup)
		n += l->jblocks + l->jmap;
	return n;
}

static uint32_t mk_free_blocks(const struct mkfs_layout *l, uint32_t g)
{
	return mk_group_size(l, g) - mk_used_blocks(l, g);
}

static uint32_t mk_free_inodes(const struct mkfs_layout *l, uint32_t g)
{
	return g == 0 ? l->ipg - EXT4_GOOD_OLD_FIRST_INO : l->ipg;
}

/* Indirect blocks a block-mapped file of n blocks needs (direct, single and
 * double indirect only). UINT32_MAX when n does not fit. */
static uint32_t mk_map_blocks(uint32_t bs, uint32_t n)
{
	uint32_t p = bs / 4;
	if (n <= EXT4_INODE_DIRECT_BLOCK_COUNT)
		return 0;
	n -= EXT4_INODE_DIRECT_BLOCK_COUNT;
	if (n <= p)
		return 1;
	n -= p;
	uint32_t ind = (n + p - 1) / p;
	if (ind > p)
		return 0xFFFFFFFFu;
	return 1 + 1 + ind;                 /* IND, DIND, the INDs below DIND */
}

/* Journal size for a volume of `blocks` blocks, as mke2fs picks it (capped at
 * half a group so it fits in one contiguous run). 0: too small for one. */
static uint32_t mk_default_journal(const struct mkfs_layout *l)
{
	uint32_t j;
	if (l->blocks < 2048)
		return 0;
	else if (l->blocks < 32768)
		j = 1024;
	else if (l->blocks < 256 * 1024)
		j = 4096;
	else if (l->blocks < 512 * 1024)
		j = 8192;
	else
		j = 16384;
	if (j > l->bpg / 2)
		j = l->bpg / 2;
	return j;
}

static uint32_t mk_mix(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352dU;
	x ^= x >> 15;
	x *= 0x846ca68bU;
	x ^= x >> 16;
	return x;
}

static uint32_t mk_le32_at(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static void mk_put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void mk_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static int mk_plan(struct mkfs_layout *l, struct ext4_mkfs_info *info,
		   int fs_type, uint64_t len, uint32_t ph_bsize)
{
	uint32_t i;

	memset(l, 0, sizeof(*l));

	switch (fs_type) {
	case F_SET_EXT2:
		l->feat_incompat = EXT4_FINCOM_FILETYPE;
		l->feat_ro = EXT4_FRO_COM_SPARSE_SUPER | EXT4_FRO_COM_LARGE_FILE;
		break;
	case F_SET_EXT3:
		l->feat_compat = EXT4_FCOM_DIR_INDEX;
		l->feat_incompat = EXT4_FINCOM_FILETYPE;
		l->feat_ro = EXT4_FRO_COM_SPARSE_SUPER | EXT4_FRO_COM_LARGE_FILE;
		break;
	case F_SET_EXT4:
		l->feat_compat = EXT4_FCOM_DIR_INDEX;
		l->feat_incompat = EXT4_FINCOM_FILETYPE | EXT4_FINCOM_EXTENTS;
		l->feat_ro = EXT4_FRO_COM_SPARSE_SUPER | EXT4_FRO_COM_LARGE_FILE |
			     EXT4_FRO_COM_HUGE_FILE | EXT4_FRO_COM_GDT_CSUM |
			     EXT4_FRO_COM_DIR_NLINK | EXT4_FRO_COM_EXTRA_ISIZE;
		break;
	default:
		return EINVAL;
	}
	l->extents = (l->feat_incompat & EXT4_FINCOM_EXTENTS) != 0;
	l->lazy = (l->feat_ro & EXT4_FRO_COM_GDT_CSUM) != 0;

	/* Block size: 1 KiB below 512 MiB (like mke2fs's "small" type), else 4 KiB. */
	l->bs = info->block_size;
	if (l->bs == 0)
		l->bs = len < (512ull << 20) ? 1024 : 4096;
	if (l->bs != 1024 && l->bs != 2048 && l->bs != 4096)
		return EINVAL;
	if (ph_bsize == 0 || l->bs % ph_bsize != 0)
		return EINVAL;
	l->first_data = l->bs == 1024 ? 1 : 0;

	uint64_t blocks = len / l->bs;
	if (blocks > 0xFFFFFFFFull)
		blocks = 0xFFFFFFFFull;         /* no 64bit feature */
	l->blocks = (uint32_t)blocks;

	l->bpg = l->bs * 8;
	if (info->blocks_per_group != 0 && info->blocks_per_group < l->bpg &&
	    info->blocks_per_group % 8 == 0)
		l->bpg = info->blocks_per_group;

	l->inode_size = info->inode_size ? info->inode_size : MKFS_INODE_SIZE;
	if (l->inode_size < EXT4_GOOD_OLD_INODE_SIZE || l->inode_size > l->bs ||
	    (l->inode_size & (l->inode_size - 1)) != 0)
		return EINVAL;

	if (l->blocks < l->first_data + 64)
		return EINVAL;
	/* 64-bit: blocks can be up to 2^32 - 1, and the rounding up must not
	 * wrap to zero groups. */
	l->groups = (uint32_t)(((uint64_t)l->blocks - l->first_data + l->bpg - 1) / l->bpg);

	/* One inode per 4 blocks (16 KiB with 4 KiB blocks, 4 KiB with 1 KiB). */
	uint64_t inodes = info->inodes ? info->inodes : l->blocks / 4;
	uint32_t ipb = l->bs / l->inode_size;
	uint32_t align = ipb > 8 ? ipb : 8;
	uint64_t ipg = (inodes + l->groups - 1) / l->groups;
	if (ipg < 16)
		ipg = 16;
	ipg = (ipg + align - 1) / align * align;
	if (ipg > l->bs * 8)
		ipg = l->bs * 8 / align * align;
	if ((uint64_t)ipg * l->groups > 0xFFFFFFFFull)
		ipg = 0xFFFFFFFFull / l->groups / align * align;
	l->ipg = (uint32_t)ipg;
	l->itb = l->ipg * l->inode_size / l->bs;

	l->gdt_blocks = (l->groups * MKFS_DESC_SIZE + l->bs - 1) / l->bs;

	/* A last group too short for its own metadata (plus a little data) is
	 * dropped, as mke2fs does. */
	if (l->groups > 1) {
		uint32_t last = l->groups - 1;
		if (mk_group_size(l, last) < mk_meta_blocks(l, last) + 50) {
			l->groups--;
			l->blocks = mk_group_start(l, l->groups);
			l->gdt_blocks = (l->groups * MKFS_DESC_SIZE + l->bs - 1) / l->bs;
		}
	}
	if (mk_group_size(l, 0) < mk_meta_blocks(l, 0) + 2 + 16)
		return EINVAL;

	/* UUID: the caller's, else derived from the geometry and an address
	 * (good enough to tell volumes apart; callers with entropy pass one). */
	bool zero = true;
	for (i = 0; i < UUID_SIZE; ++i)
		if (info->uuid[i])
			zero = false;
	if (zero) {
		uint32_t seed = mk_mix((uint32_t)len ^ (uint32_t)(len >> 32) ^
				       (uint32_t)(size_t)l ^ 0x5a4e4f50u);
		for (i = 0; i < UUID_SIZE; i += 4) {
			seed = mk_mix(seed + 0x9e3779b9u);
			mk_put32(&l->uuid[i], seed);
		}
		l->uuid[6] = (uint8_t)((l->uuid[6] & 0x0F) | 0x40);   /* version 4 */
		l->uuid[8] = (uint8_t)((l->uuid[8] & 0x3F) | 0x80);   /* RFC 4122 variant */
	} else {
		memcpy(l->uuid, info->uuid, UUID_SIZE);
	}
	for (i = 0; i < 4; ++i)
		l->hash_seed[i] = mk_mix(mk_le32_at(&l->uuid[i * 4]) ^ (0x68617368u + i));
	l->jseq = mk_mix(mk_le32_at(&l->uuid[0]) ^ mk_le32_at(&l->uuid[12]));
	if (l->jseq == 0)
		l->jseq = 1;

	/* Journal: ext3/ext4 only, in the first group with a long enough free run. */
	if (info->journal && fs_type != F_SET_EXT2) {
		uint32_t j = info->journal_blocks ? info->journal_blocks : mk_default_journal(l);
		if (j != 0 && j < MKFS_MIN_JOURNAL)
			j = MKFS_MIN_JOURNAL;
		if (j > l->bpg / 2)
			j = 0;                  /* would not fit one run */
		uint32_t map = 0;
		if (j != 0 && !l->extents)
			map = mk_map_blocks(l->bs, j);
		if (j != 0 && map != 0xFFFFFFFFu) {
			for (i = 0; i < l->groups; ++i) {
				uint32_t used = mk_meta_blocks(l, i) + (i == 0 ? 2 : 0);
				if (mk_group_size(l, i) >= used + j + map + 16) {
					l->journal = true;
					l->jblocks = j;
					l->jmap = map;
					l->jgroup = i;
					l->jstart = mk_group_start(l, i) + used;
					break;
				}
			}
		}
		if (l->journal)
			l->feat_compat |= EXT4_FCOM_HAS_JOURNAL;
	}

	l->root_block = mk_group_start(l, 0) + mk_meta_blocks(l, 0);
	l->lpf_block = l->root_block + 1;

	/* Report the geometry back through info (ext4_mkfs_read_info's view). */
	info->len = (uint64_t)l->blocks * l->bs;
	info->block_size = l->bs;
	info->blocks_per_group = l->bpg;
	info->inodes_per_group = l->ipg;
	info->inode_size = l->inode_size;
	info->inodes = l->ipg * l->groups;
	info->journal_blocks = l->journal ? l->jblocks : 0;
	info->journal = l->journal;
	info->feat_compat = (uint16_t)l->feat_compat;
	info->feat_incompat = (uint16_t)l->feat_incompat;
	info->feat_ro_compat = (uint16_t)l->feat_ro;
	info->bg_desc_reserve_blocks = 0;
	info->dsc_size = MKFS_DESC_SIZE;
	memcpy(info->uuid, l->uuid, UUID_SIZE);
	return EOK;
}

/* Journal inode i_block contents (also backed up in the superblock). */
static void mk_journal_iblock(const struct mkfs_layout *l, uint32_t *iblock)
{
	uint32_t i;
	memset(iblock, 0, EXT4_INODE_BLOCKS * sizeof(uint32_t));
	if (l->extents) {
		uint8_t *p = (uint8_t *)iblock;
		mk_put16(p + 0, EXT4_EXTENT_MAGIC);
		mk_put16(p + 2, 1);             /* entries */
		mk_put16(p + 4, 4);             /* max entries in the inode */
		mk_put16(p + 6, 0);             /* depth */
		mk_put32(p + 12, 0);            /* first logical block */
		mk_put16(p + 16, (uint16_t)l->jblocks);
		mk_put16(p + 18, 0);            /* start, high 16 bits */
		mk_put32(p + 20, l->jstart);
		return;
	}
	/* Block-mapped: map blocks first (IND, DIND, the INDs under DIND), then
	 * the data. */
	uint32_t data = l->jstart + l->jmap;
	for (i = 0; i < EXT4_INODE_DIRECT_BLOCK_COUNT && i < l->jblocks; ++i)
		iblock[i] = to_le32(data + i);
	if (l->jmap >= 1)
		iblock[EXT4_INODE_INDIRECT_BLOCK] = to_le32(l->jstart);
	if (l->jmap >= 2)
		iblock[EXT4_INODE_DOUBLE_INDIRECT_BLOCK] = to_le32(l->jstart + 1);
}

static void mk_set_inode(const struct mkfs_layout *l, uint8_t *slot,
			 uint16_t mode, uint16_t links, uint64_t size,
			 uint32_t blocks, const uint32_t *iblock)
{
	struct ext4_inode inode;
	memset(&inode, 0, sizeof(inode));
	inode.mode = to_le16(mode);
	inode.links_count = to_le16(links);
	inode.size_lo = to_le32((uint32_t)size);
	inode.size_hi = to_le32((uint32_t)(size >> 32));
	inode.blocks_count_lo = to_le32(blocks * (l->bs / 512));
	if (l->extents)
		inode.flags = to_le32(EXT4_INODE_FLAG_EXTENTS);
	memcpy(inode.blocks, iblock, sizeof(inode.blocks));
	uint32_t copy = sizeof(inode);
	if (l->inode_size > EXT4_GOOD_OLD_INODE_SIZE)
		inode.extra_isize = to_le16(MKFS_EXTRA_ISIZE);
	if (copy > l->inode_size)
		copy = l->inode_size;
	memcpy(slot, &inode, copy);
}

/* i_block of a one-block file or directory at `block`. */
static void mk_single_iblock(const struct mkfs_layout *l, uint32_t block, uint32_t *iblock)
{
	memset(iblock, 0, EXT4_INODE_BLOCKS * sizeof(uint32_t));
	if (l->extents) {
		uint8_t *p = (uint8_t *)iblock;
		mk_put16(p + 0, EXT4_EXTENT_MAGIC);
		mk_put16(p + 2, 1);
		mk_put16(p + 4, 4);
		mk_put16(p + 16, 1);
		mk_put32(p + 20, block);
	} else {
		iblock[0] = to_le32(block);
	}
}

static void mk_fill_sb(const struct mkfs_layout *l, struct ext4_mkfs_info *info,
		       struct ext4_sblock *sb)
{
	uint32_t i;
	uint64_t free_blocks = 0;
	for (i = 0; i < l->groups; ++i)
		free_blocks += mk_free_blocks(l, i);

	memset(sb, 0, sizeof(*sb));
	sb->inodes_count = to_le32(l->ipg * l->groups);
	sb->blocks_count_lo = to_le32(l->blocks);
	sb->reserved_blocks_count_lo = to_le32(0);
	sb->free_blocks_count_lo = to_le32((uint32_t)free_blocks);
	sb->free_inodes_count = to_le32(l->ipg * l->groups - EXT4_GOOD_OLD_FIRST_INO);
	sb->first_data_block = to_le32(l->first_data);
	sb->log_block_size = to_le32(l->bs == 1024 ? 0 : (l->bs == 2048 ? 1 : 2));
	sb->log_cluster_size = sb->log_block_size;
	sb->blocks_per_group = to_le32(l->bpg);
	sb->frags_per_group = to_le32(l->bpg);
	sb->inodes_per_group = to_le32(l->ipg);
	sb->max_mount_count = to_le16(0xFFFF);
	sb->magic = to_le16(EXT4_SUPERBLOCK_MAGIC);
	sb->state = to_le16(EXT4_SUPERBLOCK_STATE_VALID_FS);
	sb->errors = to_le16(EXT4_SUPERBLOCK_ERRORS_CONTINUE);
	sb->creator_os = to_le32(EXT4_SUPERBLOCK_OS_LINUX);
	sb->rev_level = to_le32(1);
	sb->first_inode = to_le32(EXT4_GOOD_OLD_FIRST_INO);
	sb->inode_size = to_le16((uint16_t)l->inode_size);
	sb->features_compatible = to_le32(l->feat_compat);
	sb->features_incompatible = to_le32(l->feat_incompat);
	sb->features_read_only = to_le32(l->feat_ro);
	memcpy(sb->uuid, l->uuid, UUID_SIZE);
	if (info->label)
		strncpy(sb->volume_name, info->label, sizeof(sb->volume_name));
	for (i = 0; i < 4; ++i)
		sb->hash_seed[i] = to_le32(l->hash_seed[i]);
	sb->default_hash_version = EXT2_HTREE_HALF_MD4;
	sb->flags = to_le32(EXT4_SUPERBLOCK_FLAGS_SIGNED_HASH);
	if (l->feat_ro & EXT4_FRO_COM_EXTRA_ISIZE) {
		sb->min_extra_isize = to_le16(MKFS_EXTRA_ISIZE);
		sb->want_extra_isize = to_le16(MKFS_EXTRA_ISIZE);
	}
	if (l->journal) {
		uint32_t iblock[EXT4_INODE_BLOCKS];
		uint64_t size = (uint64_t)l->jblocks * l->bs;
		mk_journal_iblock(l, iblock);
		sb->journal_inode_number = to_le32(EXT4_JOURNAL_INO);
		for (i = 0; i < EXT4_INODE_BLOCKS; ++i)
			sb->journal_blocks[i] = iblock[i];
		sb->journal_blocks[15] = to_le32((uint32_t)(size >> 32));
		sb->journal_blocks[16] = to_le32((uint32_t)size);
		sb->journal_backup_type = 1;    /* EXT3_JNL_BACKUP_BLOCKS */
	}
}

static void mk_fill_desc(const struct mkfs_layout *l, struct ext4_sblock *sb,
			 uint32_t g, uint8_t *out)
{
	struct ext4_bgroup bg;
	uint32_t bb = mk_block_bitmap(l, g);
	memset(&bg, 0, sizeof(bg));
	ext4_bg_set_block_bitmap(&bg, sb, bb);
	ext4_bg_set_inode_bitmap(&bg, sb, bb + 1);
	ext4_bg_set_inode_table_first_block(&bg, sb, bb + 2);
	ext4_bg_set_free_blocks_count(&bg, sb, mk_free_blocks(l, g));
	ext4_bg_set_free_inodes_count(&bg, sb, mk_free_inodes(l, g));
	ext4_bg_set_used_dirs_count(&bg, sb, g == 0 ? 2 : 0);
	if (l->lazy) {
		ext4_bg_set_itable_unused(&bg, sb, mk_free_inodes(l, g));
		if (g == 0)
			bg.flags = to_le16(EXT4_BLOCK_GROUP_ITABLE_ZEROED);
		else
			bg.flags = to_le16(EXT4_BLOCK_GROUP_INODE_UNINIT);

		/* crc16(uuid, group, descriptor up to the checksum field) */
		uint32_t group = to_le32(g);
		uint16_t crc = ext4_bg_crc16(~0, l->uuid, UUID_SIZE);
		crc = ext4_bg_crc16(crc, (const uint8_t *)&group, sizeof(group));
		crc = ext4_bg_crc16(crc, (const uint8_t *)&bg,
				    (size_t)((const uint8_t *)&bg.checksum - (const uint8_t *)&bg));
		bg.checksum = to_le16(crc);
	}
	memcpy(out, &bg, MKFS_DESC_SIZE);
}

static void mk_set_bits(uint8_t *map, uint32_t from, uint32_t to)
{
	for (; from < to; ++from)
		map[from / 8] |= (uint8_t)(1u << (from % 8));
}

static int mk_write(struct ext4_blockdev *bd, const void *buf, uint32_t block)
{
	return ext4_blocks_set_direct(bd, buf, block, 1);
}

static int mk_write_group(struct ext4_blockdev *bd, const struct mkfs_layout *l,
			  struct ext4_sblock *sb, uint8_t *buf, uint32_t g)
{
	int r;
	uint32_t i;
	uint32_t start = mk_group_start(l, g);

	if (mk_has_super(l, g)) {
		/* Superblock (at byte 1024 of block 0 when blocks are bigger than
		 * 1 KiB; group 0 with 1 KiB blocks also clears the boot block). */
		memset(buf, 0, l->bs);
		sb->block_group_index = to_le16((uint16_t)g);
		uint32_t at = (g == 0 && l->bs > 1024) ? 1024 : 0;
		memcpy(buf + at, sb, EXT4_SUPERBLOCK_SIZE);
		r = mk_write(bd, buf, start);
		if (r != EOK)
			return r;
		if (g == 0 && l->first_data == 1) {
			memset(buf, 0, l->bs);
			r = mk_write(bd, buf, 0);
			if (r != EOK)
				return r;
		}

		uint32_t per_block = l->bs / MKFS_DESC_SIZE;
		for (i = 0; i < l->gdt_blocks; ++i) {
			uint32_t d;
			memset(buf, 0, l->bs);
			for (d = 0; d < per_block; ++d) {
				uint32_t group = i * per_block + d;
				if (group >= l->groups)
					break;
				mk_fill_desc(l, sb, group, buf + d * MKFS_DESC_SIZE);
			}
			r = mk_write(bd, buf, start + 1 + i);
			if (r != EOK)
				return r;
		}
	}

	/* Block bitmap: the used run at the start, and the bits past the end of
	 * a short last group. */
	uint32_t bb = mk_block_bitmap(l, g);
	memset(buf, 0, l->bs);
	mk_set_bits(buf, 0, mk_used_blocks(l, g));
	mk_set_bits(buf, mk_group_size(l, g), l->bs * 8);
	r = mk_write(bd, buf, bb);
	if (r != EOK)
		return r;

	/* Inode bitmap: the reserved inodes 1..11 in group 0, padding past ipg. */
	memset(buf, 0, l->bs);
	if (g == 0)
		mk_set_bits(buf, 0, EXT4_GOOD_OLD_FIRST_INO);
	mk_set_bits(buf, l->ipg, l->bs * 8);
	r = mk_write(bd, buf, bb + 1);
	if (r != EOK)
		return r;

	/* Inode table: group 0 always (it holds the root, journal and
	 * lost+found inodes); the others only without uninit_bg. */
	if (g != 0 && l->lazy)
		return EOK;
	for (i = 0; i < l->itb; ++i) {
		uint32_t first = i * (l->bs / l->inode_size) + 1;   /* inode number */
		uint32_t last = first + l->bs / l->inode_size;     /* exclusive */
		uint32_t iblock[EXT4_INODE_BLOCKS];
		memset(buf, 0, l->bs);
		if (g == 0) {
			if (EXT4_ROOT_INO >= first && EXT4_ROOT_INO < last) {
				mk_single_iblock(l, l->root_block, iblock);
				mk_set_inode(l, buf + (EXT4_ROOT_INO - first) * l->inode_size,
					     EXT4_INODE_MODE_DIRECTORY | MKFS_ROOT_PERM, 3,
					     l->bs, 1, iblock);
			}
			if (l->journal && EXT4_JOURNAL_INO >= first && EXT4_JOURNAL_INO < last) {
				mk_journal_iblock(l, iblock);
				mk_set_inode(l, buf + (EXT4_JOURNAL_INO - first) * l->inode_size,
					     EXT4_INODE_MODE_FILE | MKFS_JOURNAL_PERM, 1,
					     (uint64_t)l->jblocks * l->bs,
					     l->jblocks + l->jmap, iblock);
			}
			if (EXT4_GOOD_OLD_FIRST_INO >= first && EXT4_GOOD_OLD_FIRST_INO < last) {
				mk_single_iblock(l, l->lpf_block, iblock);
				mk_set_inode(l, buf + (EXT4_GOOD_OLD_FIRST_INO - first) * l->inode_size,
					     EXT4_INODE_MODE_DIRECTORY | MKFS_LPF_PERM, 2,
					     l->bs, 1, iblock);
			}
		}
		r = mk_write(bd, buf, bb + 2 + i);
		if (r != EOK)
			return r;
	}
	return EOK;
}

static uint32_t mk_dirent(uint8_t *at, uint32_t ino, uint16_t rec_len,
			  const char *name, uint8_t type)
{
	uint8_t n = (uint8_t)strlen(name);
	mk_put32(at, ino);
	mk_put16(at + 4, rec_len);
	at[6] = n;
	at[7] = type;
	memcpy(at + 8, name, n);
	return rec_len;
}

static int mk_write_dirs(struct ext4_blockdev *bd, const struct mkfs_layout *l, uint8_t *buf)
{
	int r;
	uint32_t off = 0;

	memset(buf, 0, l->bs);
	off += mk_dirent(buf + off, EXT4_ROOT_INO, 12, ".", EXT4_DE_DIR);
	off += mk_dirent(buf + off, EXT4_ROOT_INO, 12, "..", EXT4_DE_DIR);
	mk_dirent(buf + off, EXT4_GOOD_OLD_FIRST_INO, (uint16_t)(l->bs - off),
		  "lost+found", EXT4_DE_DIR);
	r = mk_write(bd, buf, l->root_block);
	if (r != EOK)
		return r;

	memset(buf, 0, l->bs);
	off = mk_dirent(buf, EXT4_GOOD_OLD_FIRST_INO, 12, ".", EXT4_DE_DIR);
	mk_dirent(buf + off, EXT4_ROOT_INO, (uint16_t)(l->bs - off), "..", EXT4_DE_DIR);
	return mk_write(bd, buf, l->lpf_block);
}

static int mk_write_journal(struct ext4_blockdev *bd, const struct mkfs_layout *l, uint8_t *buf)
{
	int r;
	uint32_t i, k;
	uint32_t p = l->bs / 4;
	uint32_t data = l->jstart + l->jmap;

	/* Indirect blocks of a block-mapped journal. */
	if (l->jmap >= 1) {
		/* IND: data blocks 12 .. 12+p-1 */
		memset(buf, 0, l->bs);
		for (i = 0; i < p && EXT4_INODE_DIRECT_BLOCK_COUNT + i < l->jblocks; ++i)
			mk_put32(buf + 4 * i, data + EXT4_INODE_DIRECT_BLOCK_COUNT + i);
		r = mk_write(bd, buf, l->jstart);
		if (r != EOK)
			return r;
	}
	if (l->jmap >= 2) {
		uint32_t inds = l->jmap - 2;
		memset(buf, 0, l->bs);
		for (k = 0; k < inds; ++k)
			mk_put32(buf + 4 * k, l->jstart + 2 + k);
		r = mk_write(bd, buf, l->jstart + 1);
		if (r != EOK)
			return r;
		for (k = 0; k < inds; ++k) {
			uint32_t base = EXT4_INODE_DIRECT_BLOCK_COUNT + p + k * p;
			memset(buf, 0, l->bs);
			for (i = 0; i < p && base + i < l->jblocks; ++i)
				mk_put32(buf + 4 * i, data + base + i);
			r = mk_write(bd, buf, l->jstart + 2 + k);
			if (r != EOK)
				return r;
		}
	}

	/* Journal superblock (big endian), empty log. */
	struct jbd_sb *jsb = (struct jbd_sb *)buf;
	memset(buf, 0, l->bs);
	jsb->header.magic = to_be32(JBD_MAGIC_NUMBER);
	jsb->header.blocktype = to_be32(JBD_SUPERBLOCK_V2);
	jsb->blocksize = to_be32(l->bs);
	jsb->maxlen = to_be32(l->jblocks);
	jsb->first = to_be32(1);
	jsb->sequence = to_be32(l->jseq);
	jsb->start = to_be32(0);
	jsb->nr_users = to_be32(1);
	memcpy(jsb->uuid, l->uuid, UUID_SIZE);
	return mk_write(bd, buf, data);
}

int ext4_mkfs_read_info(struct ext4_blockdev *bd, struct ext4_mkfs_info *info)
{
	int r;
	struct ext4_sblock *sb = NULL;
	r = ext4_block_init(bd);
	if (r != EOK)
		return r;

	sb = (struct ext4_sblock *)malloc(EXT4_SUPERBLOCK_SIZE);
	if (!sb) {
		r = ENOMEM; /* Zanop: upstream returned EOK here */
		goto Finish;
	}


	r = ext4_sb_read(bd, sb);
	if (r != EOK)
		goto Finish;

	r = sb2info(sb, info);

Finish:
	if (sb)
		free(sb);
	ext4_block_fini(bd);
	return r;
}

int ext4_mkfs(struct ext4_fs *fs, struct ext4_blockdev *bd,
	      struct ext4_mkfs_info *info, int fs_type)
{
	int r;
	uint32_t g;
	struct mkfs_layout layout;
	struct ext4_sblock *sb = NULL;
	uint8_t *buf = NULL;
	(void)fs;

	r = ext4_block_init(bd);
	if (r != EOK)
		return r;

	uint64_t len = info->len;
	if (len == 0)
		len = bd->part_size ? bd->part_size
				    : bd->bdif->ph_bcnt * bd->bdif->ph_bsize;
	if (bd->part_size && len > bd->part_size)
		len = bd->part_size;

	r = mk_plan(&layout, info, fs_type, len, bd->bdif->ph_bsize);
	if (r != EOK)
		goto finish;

	ext4_dbg(DEBUG_MKFS, DBG_INFO "mkfs: %" PRIu32 " blocks of %" PRIu32
		 ", %" PRIu32 " groups, %" PRIu32 " inodes/group, journal %" PRIu32 "\n",
		 layout.blocks, layout.bs, layout.groups, layout.ipg, layout.jblocks);

	ext4_block_set_lb_size(bd, layout.bs);

	sb = (struct ext4_sblock *)calloc(1, sizeof(struct ext4_sblock));
	buf = (uint8_t *)calloc(1, layout.bs);
	if (sb == NULL || buf == NULL) {
		r = ENOMEM;
		goto finish;
	}
	mk_fill_sb(&layout, info, sb);

	/* Data first, superblocks last: an interrupted format leaves no valid
	 * primary superblock describing half-written metadata. */
	r = mk_write_dirs(bd, &layout, buf);
	if (r == EOK && layout.journal)
		r = mk_write_journal(bd, &layout, buf);
	for (g = layout.groups; r == EOK && g-- > 0;)
		r = mk_write_group(bd, &layout, sb, buf, g);

finish:
	if (buf)
		free(buf);
	if (sb)
		free(sb);
	ext4_block_fini(bd);
	return r;
}

/**
 * @}
 */
