/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Zanop OS -- ext4 extended attributes for the lwext4 port. Original to
 * Zanop, written from the on-disk format description (no code from the
 * GPLv2 ext4_xattr.c of upstream lwext4 or Linux). See zanop_ext4_xattr.h.
 *
 * On-disk layout, in short:
 *   in-inode: after the 128-byte base inode and i_extra_isize bytes, a 4-byte
 *             magic, then entries; value offsets count from the first entry.
 *   block:    a 32-byte header (magic, refcount, blocks, hash, checksum),
 *             then entries sorted by (index, name length, name); value
 *             offsets count from the start of the block.
 *   Entries are 4-byte aligned and end at a zero 32-bit word; values are
 *   packed downwards from the end of the region, each padded to 4 bytes.
 *
 * Compiled as C++ like the rest of the port (zanop_ext4_shim.h is forced in).
 */

#include "ext4_config.h"
#include "zanop_ext4_shim.h"
#include "ext4_types.h"
#include "ext4_misc.h"
#include "ext4_errno.h"
#include "ext4_fs.h"
#include "ext4_inode.h"
#include "ext4_super.h"
#include "ext4_balloc.h"
#include "ext4_trans.h"
#include "ext4_blockdev.h"
#include "ext4_crc32.h"
#include "zanop_ext4_xattr.h"

#define XA_ENTRY_SIZE ((size_t)sizeof(struct ext4_xattr_entry))
#define XA_HEADER_SIZE ((size_t)sizeof(struct ext4_xattr_header))
#define XA_NAME_MAX 255u

/* A run of entries plus the values they point at. */
struct xa_region {
	uint8_t *first;   /* first entry */
	uint8_t *last;    /* the terminating zero word */
	uint8_t *vbase;   /* e_value_offs counts from here */
	uint8_t *end;     /* one past the region */
};

/* The inode's attribute block while it is being looked at. */
struct xa_block {
	bool held;
	uint64_t nr;
	struct ext4_block b;
	struct xa_region r;
};

static const struct {
	uint8_t index;
	const char *prefix;
	size_t length;
} xa_prefixes[] = {
	{ EXT4_XATTR_INDEX_USER, "user.", 5 },
	{ EXT4_XATTR_INDEX_TRUSTED, "trusted.", 8 },
	{ EXT4_XATTR_INDEX_SECURITY, "security.", 9 },
};

static uint32_t rd32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, sizeof(v));
	return to_le32(v);
}

static void wr32(uint8_t *p, uint32_t v)
{
	v = to_le32(v);
	memcpy(p, &v, sizeof(v));
}

static struct ext4_xattr_entry *xa_entry(uint8_t *p)
{
	return (struct ext4_xattr_entry *)p;
}

static size_t xa_entry_len(const struct ext4_xattr_entry *e)
{
	return EXT4_XATTR_LEN(e->e_name_len);
}

static size_t xa_value_off(const struct ext4_xattr_entry *e)
{
	return to_le16(e->e_value_offs);
}

static size_t xa_value_size(const struct ext4_xattr_entry *e)
{
	return to_le32(e->e_value_size);
}

static bool xa_external(const struct ext4_xattr_entry *e)
{
	return to_le32(e->e_value_block) != 0;   /* ea_inode: value in an inode */
}

/* Bytes the value takes inside this region (0 for empty/external ones). */
static size_t xa_value_space(const struct ext4_xattr_entry *e)
{
	if (xa_external(e) || xa_value_size(e) == 0)
		return 0;
	return EXT4_XATTR_SIZE(xa_value_size(e));
}

/* Walks the entries, sets r->last, and rejects anything that points
 * outside the region, so the editing code below can trust it. */
static int xa_region_check(struct xa_region *r)
{
	uint8_t *p = r->first;
	const size_t span = (size_t)(r->end - r->vbase);
	size_t lowest = span;

	for (;;) {
		if (p + 4 > r->end)
			return EIO;
		if (rd32(p) == 0)
			break;
		if (p + XA_ENTRY_SIZE > r->end)
			return EIO;
		struct ext4_xattr_entry *e = xa_entry(p);
		if (p + xa_entry_len(e) + 4 > r->end)
			return EIO;
		if (xa_value_space(e) != 0) {
			const size_t off = xa_value_off(e);
			if ((off & EXT4_XATTR_ROUND) != 0 ||
			    xa_value_space(e) > span || off > span - xa_value_space(e))
				return EIO;
			if (off < lowest)
				lowest = off;
		}
		p += xa_entry_len(e);
	}
	r->last = p;
	if (r->vbase + lowest < r->last + 4)
		return EIO;           /* values overlap the entry table */
	/* Values must not overlap one another either: the editing code assumes
	 * that dropping a value frees all of its bytes, and would otherwise
	 * compute offsets below the region (an out-of-bounds write). */
	for (uint8_t *a = r->first; a != r->last; a += xa_entry_len(xa_entry(a))) {
		const struct ext4_xattr_entry *ea = xa_entry(a);
		const size_t a_space = xa_value_space(ea);
		if (a_space == 0)
			continue;
		const size_t a_off = xa_value_off(ea);
		for (uint8_t *b = r->first; b != a; b += xa_entry_len(xa_entry(b))) {
			const struct ext4_xattr_entry *eb = xa_entry(b);
			const size_t b_space = xa_value_space(eb);
			if (b_space == 0)
				continue;
			const size_t b_off = xa_value_off(eb);
			if (a_off < b_off + b_space && b_off < a_off + a_space)
				return EIO;
		}
	}
	return EOK;
}

static size_t xa_lowest_value(const struct xa_region *r)
{
	size_t lowest = (size_t)(r->end - r->vbase);
	for (uint8_t *p = r->first; p != r->last; p += xa_entry_len(xa_entry(p))) {
		struct ext4_xattr_entry *e = xa_entry(p);
		if (xa_value_space(e) != 0 && xa_value_off(e) < lowest)
			lowest = xa_value_off(e);
	}
	return lowest;
}

static size_t xa_free(const struct xa_region *r)
{
	return (size_t)((r->vbase + xa_lowest_value(r)) - (r->last + 4));
}

static int xa_compare(const struct ext4_xattr_entry *e, uint8_t index,
		      const char *name, size_t name_len)
{
	if (e->e_name_index != index)
		return e->e_name_index < index ? -1 : 1;
	if (e->e_name_len != name_len)
		return e->e_name_len < name_len ? -1 : 1;
	return memcmp(EXT4_XATTR_NAME(e), name, name_len);
}

static struct ext4_xattr_entry *xa_find(const struct xa_region *r, uint8_t index,
					const char *name, size_t name_len)
{
	for (uint8_t *p = r->first; p != r->last; p += xa_entry_len(xa_entry(p))) {
		if (xa_compare(xa_entry(p), index, name, name_len) == 0)
			return xa_entry(p);
	}
	return NULL;
}

static size_t xa_count(const struct xa_region *r)
{
	size_t n = 0;
	for (uint8_t *p = r->first; p != r->last; p += xa_entry_len(xa_entry(p)))
		++n;
	return n;
}

/* Entry hash: name bytes rotated in 5 bits at a time, then the value as
 * little-endian 32-bit words rotated 16 bits at a time. */
static uint32_t xa_entry_hash(const struct ext4_xattr_entry *e, const uint8_t *value)
{
	uint32_t hash = 0;
	const uint8_t *name = (const uint8_t *)EXT4_XATTR_NAME(e);
	for (size_t i = 0; i < e->e_name_len; ++i)
		hash = (hash << 5) ^ (hash >> 27) ^ name[i];
	if (!xa_external(e)) {
		const size_t words = (xa_value_size(e) + 3) / 4;
		for (size_t i = 0; i < words; ++i)
			hash = (hash << 16) ^ (hash >> 16) ^ rd32(value + 4 * i);
	}
	return hash;
}

/* Drops `e` and its value, keeping the values packed against the end. */
static void xa_remove_entry(struct xa_region *r, struct ext4_xattr_entry *e)
{
	const size_t space = xa_value_space(e);
	if (space != 0) {
		const size_t off = xa_value_off(e);
		uint8_t *low = r->vbase + xa_lowest_value(r);
		memmove(low + space, low, (size_t)((r->vbase + off) - low));
		memset(low, 0, space);
		for (uint8_t *p = r->first; p != r->last; p += xa_entry_len(xa_entry(p))) {
			struct ext4_xattr_entry *x = xa_entry(p);
			if (x != e && xa_value_space(x) != 0 && xa_value_off(x) < off)
				x->e_value_offs = to_le16((uint16_t)(xa_value_off(x) + space));
		}
	}
	uint8_t *at = (uint8_t *)e;
	const size_t len = xa_entry_len(e);
	uint8_t *tail = r->last + 4;
	memmove(at, at + len, (size_t)(tail - (at + len)));
	memset(tail - len, 0, len);
	r->last -= len;
}

/* Adds an entry in sorted position. The caller checked xa_free(). */
static void xa_insert_entry(struct xa_region *r, uint8_t index, const char *name,
			    size_t name_len, const void *value, size_t value_size)
{
	size_t off = 0;
	if (value_size != 0) {
		const size_t space = EXT4_XATTR_SIZE(value_size);
		off = xa_lowest_value(r) - space;
		memset(r->vbase + off, 0, space);
		memcpy(r->vbase + off, value, value_size);
	}

	uint8_t *at = r->first;
	while (at != r->last && xa_compare(xa_entry(at), index, name, name_len) < 0)
		at += xa_entry_len(xa_entry(at));
	const size_t len = EXT4_XATTR_LEN(name_len);
	memmove(at + len, at, (size_t)((r->last + 4) - at));
	r->last += len;

	memset(at, 0, len);
	struct ext4_xattr_entry *e = xa_entry(at);
	e->e_name_len = (uint8_t)name_len;
	e->e_name_index = index;
	e->e_value_offs = to_le16((uint16_t)off);
	e->e_value_block = 0;
	e->e_value_size = to_le32((uint32_t)value_size);
	memcpy(EXT4_XATTR_NAME(e), name, name_len);
	e->e_hash = to_le32(xa_entry_hash(e, r->vbase + off));
}

/* ---- in-inode region ---------------------------------------------------- */

/* False when the inode has no room for attributes at all. *formatted tells
 * whether the area already carries the magic (else its bytes mean nothing). */
static bool xa_ibody(struct ext4_inode_ref *ref, struct xa_region *r, bool *formatted)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	const size_t inode_size = ext4_get16(sb, inode_size);
	if (inode_size <= EXT4_GOOD_OLD_INODE_SIZE)
		return false;
	const size_t extra = ext4_inode_get_extra_isize(ref->inode);
	if ((extra & 3) != 0 || EXT4_GOOD_OLD_INODE_SIZE + extra + 8 > inode_size)
		return false;
	uint8_t *base = (uint8_t *)ref->inode;
	uint8_t *header = base + EXT4_GOOD_OLD_INODE_SIZE + extra;
	r->first = header + 4;
	r->vbase = r->first;
	r->end = base + inode_size;
	r->last = r->first;
	*formatted = rd32(header) == EXT4_XATTR_MAGIC;
	return true;
}

static void xa_ibody_format(struct xa_region *r)
{
	wr32(r->first - 4, EXT4_XATTR_MAGIC);
	memset(r->first, 0, (size_t)(r->end - r->first));
	r->last = r->first;
}

/* ---- attribute block ---------------------------------------------------- */

static struct ext4_xattr_header *xa_header(struct xa_block *xb)
{
	return (struct ext4_xattr_header *)xb->b.data;
}

static void xa_block_region(struct ext4_sblock *sb, struct xa_block *xb)
{
	xb->r.vbase = xb->b.data;
	xb->r.first = xb->b.data + XA_HEADER_SIZE;
	xb->r.end = xb->b.data + ext4_sb_get_block_size(sb);
	xb->r.last = xb->r.first;
}

static void xa_release(struct ext4_inode_ref *ref, struct xa_block *xb)
{
	if (xb->held)
		ext4_block_set(ref->fs->bdev, &xb->b);
	xb->held = false;
}

/* Header hash, then (metadata_csum) the block checksum, then marks the
 * buffer dirty in the running transaction. */
static int xa_block_commit(struct ext4_inode_ref *ref, struct xa_block *xb)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	struct ext4_xattr_header *h = xa_header(xb);
	uint32_t hash = 0;
	for (uint8_t *p = xb->r.first; p != xb->r.last; p += xa_entry_len(xa_entry(p))) {
		const uint32_t eh = to_le32(xa_entry(p)->e_hash);
		if (eh == 0) {
			hash = 0;
			break;
		}
		hash = (hash << 16) ^ (hash >> 16) ^ eh;
	}
	h->h_hash = to_le32(hash);

	h->h_checksum = 0;
	if (ext4_sb_feature_ro_com(sb, EXT4_FRO_COM_METADATA_CSUM)) {
		const uint64_t nr = to_le64(xb->nr);
		uint32_t csum = ext4_sb_csum_seed(sb);   /* metadata_csum_seed aware */
		csum = ext4_crc32c(csum, &nr, sizeof(nr));
		csum = ext4_crc32c(csum, xb->b.data, ext4_sb_get_block_size(sb));
		h->h_checksum = to_le32(csum);
	}
	return ext4_trans_set_block_dirty(xb->b.buf);
}

static bool xa_block_nr_ok(struct ext4_sblock *sb, uint64_t nr)
{
	return nr > ext4_get32(sb, first_data_block) && nr < ext4_sb_get_blocks_cnt(sb);
}

/* Loads i_file_acl, if any. `write` takes journal write access. */
static int xa_block_load(struct ext4_inode_ref *ref, struct xa_block *xb, bool write)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	xb->held = false;
	xb->nr = ext4_inode_get_file_acl(ref->inode, sb);
	if (xb->nr == 0)
		return EOK;
	if (!xa_block_nr_ok(sb, xb->nr))
		return EIO;
	const int rc = write ? ext4_trans_block_get(ref->fs->bdev, &xb->b, xb->nr)
			     : ext4_block_get(ref->fs->bdev, &xb->b, xb->nr);
	if (rc != EOK)
		return rc;
	xb->held = true;
	struct ext4_xattr_header *h = xa_header(xb);
	if (to_le32(h->h_magic) != EXT4_XATTR_MAGIC || to_le32(h->h_blocks) != 1 ||
	    to_le32(h->h_refcount) == 0) {
		xa_release(ref, xb);
		return EIO;
	}
	xa_block_region(sb, xb);
	const int checked = xa_region_check(&xb->r);
	if (checked != EOK)
		xa_release(ref, xb);
	return checked;
}

static uint32_t xa_refcount(struct xa_block *xb)
{
	return to_le32(xa_header(xb)->h_refcount);
}

static void xa_blocks_sub(struct ext4_inode_ref *ref)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	const uint64_t per_block = ext4_sb_get_block_size(sb) / EXT4_INODE_BLOCK_SIZE;
	const uint64_t have = ext4_inode_get_blocks_count(sb, ref->inode);
	ext4_inode_set_blocks_count(sb, ref->inode, have > per_block ? have - per_block : 0);
	ref->dirty = true;
}

/* Lets go of the held block: one reference less when it is shared, freed
 * when it was the last. Clears i_file_acl either way. */
static int xa_block_drop(struct ext4_inode_ref *ref, struct xa_block *xb)
{
	int rc = EOK;
	if (xa_refcount(xb) > 1) {
		xa_header(xb)->h_refcount = to_le32(xa_refcount(xb) - 1);
		rc = xa_block_commit(ref, xb);
		xa_release(ref, xb);
		xa_blocks_sub(ref);
	} else {
		xa_release(ref, xb);
		rc = ext4_balloc_free_block(ref, xb->nr);
	}
	ext4_inode_set_file_acl(ref->inode, &ref->fs->sb, 0);
	ref->dirty = true;
	return rc;
}

static int xa_block_alloc(struct ext4_inode_ref *ref, struct ext4_block *b, uint64_t *nr)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	const ext4_fsblk_t goal =
	    ext4_balloc_get_block_of_bgid(sb, (uint32_t)ext4_fs_inode_to_goal_block(ref));
	ext4_fsblk_t got = 0;
	int rc = ext4_balloc_alloc_block(ref, goal, &got);
	if (rc != EOK)
		return rc;
	rc = ext4_trans_block_get_noread(ref->fs->bdev, b, got);
	if (rc != EOK) {
		ext4_balloc_free_block(ref, got);
		return rc;
	}
	*nr = got;
	return EOK;
}

/* A fresh, empty attribute block owned by this inode. */
static int xa_block_create(struct ext4_inode_ref *ref, struct xa_block *xb)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	const int rc = xa_block_alloc(ref, &xb->b, &xb->nr);
	if (rc != EOK)
		return rc;
	xb->held = true;
	memset(xb->b.data, 0, ext4_sb_get_block_size(sb));
	struct ext4_xattr_header *h = xa_header(xb);
	h->h_magic = to_le32(EXT4_XATTR_MAGIC);
	h->h_refcount = to_le32(1);
	h->h_blocks = to_le32(1);
	xa_block_region(sb, xb);
	ext4_inode_set_file_acl(ref->inode, sb, xb->nr);
	ref->dirty = true;
	return EOK;
}

/* Copy-on-write for a block other inodes share (Linux deduplicates equal
 * attribute sets into one block). Afterwards xb is a private copy. */
static int xa_block_unshare(struct ext4_inode_ref *ref, struct xa_block *xb)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	struct ext4_block copy;
	uint64_t copy_nr = 0;
	const int rc = xa_block_alloc(ref, &copy, &copy_nr);
	if (rc != EOK)
		return rc;
	const size_t last = (size_t)(xb->r.last - xb->b.data);
	memcpy(copy.data, xb->b.data, ext4_sb_get_block_size(sb));

	xa_header(xb)->h_refcount = to_le32(xa_refcount(xb) - 1);
	int committed = xa_block_commit(ref, xb);
	xa_release(ref, xb);
	xa_blocks_sub(ref);   /* the shared block no longer counts for this inode */

	xb->b = copy;
	xb->nr = copy_nr;
	xb->held = true;
	xa_header(xb)->h_refcount = to_le32(1);
	xa_block_region(sb, xb);
	xb->r.last = xb->b.data + last;
	ext4_inode_set_file_acl(ref->inode, sb, copy_nr);
	ref->dirty = true;
	return committed;
}

/* Removes `name` from the held block; the block goes away with its last
 * entry. */
static int xa_block_remove(struct ext4_inode_ref *ref, struct xa_block *xb, uint8_t index,
			   const char *name, size_t name_len)
{
	if (xa_count(&xb->r) == 1)
		return xa_block_drop(ref, xb);
	if (xa_refcount(xb) > 1) {
		const int rc = xa_block_unshare(ref, xb);
		if (rc != EOK)
			return rc;
	}
	xa_remove_entry(&xb->r, xa_find(&xb->r, index, name, name_len));
	return xa_block_commit(ref, xb);
}

static void xa_mark_ext_attr(struct ext4_inode_ref *ref)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	if (ext4_sb_feature_com(sb, EXT4_FCOM_EXT_ATTR))
		return;
	sb->features_compatible = to_le32(to_le32(sb->features_compatible) | EXT4_FCOM_EXT_ATTR);
	ext4_sb_write(ref->fs->bdev, sb);
}

/* Both regions, validated. ib_ok: the inode has room for attributes;
 * ib_fmt: it already carries some (the magic is there). */
struct xa_state {
	bool ib_ok;
	bool ib_fmt;
	struct xa_region ib;
	struct xa_block xb;
};

static int xa_open(struct ext4_inode_ref *ref, struct xa_state *s, bool write)
{
	s->ib_ok = xa_ibody(ref, &s->ib, &s->ib_fmt);
	if (s->ib_ok && s->ib_fmt) {
		const int rc = xa_region_check(&s->ib);
		if (rc != EOK)
			return rc;
	}
	return xa_block_load(ref, &s->xb, write);
}

static bool xa_has_ibody(const struct xa_state *s)
{
	return s->ib_ok && s->ib_fmt;
}

/* ---- public ------------------------------------------------------------- */

int zanop_xattr_parse_name(const char *name, size_t name_len, uint8_t *index,
			   const char **suffix, size_t *suffix_len)
{
	if (name == NULL || name_len == 0)
		return EINVAL;
	for (size_t i = 0; i < sizeof(xa_prefixes) / sizeof(xa_prefixes[0]); ++i) {
		const size_t plen = xa_prefixes[i].length;
		if (name_len < plen || memcmp(name, xa_prefixes[i].prefix, plen) != 0)
			continue;
		if (name_len == plen)
			return EINVAL;
		if (name_len - plen > XA_NAME_MAX)
			return ERANGE;
		for (size_t j = plen; j < name_len; ++j) {
			if (name[j] == '\0')
				return EINVAL;
		}
		*index = xa_prefixes[i].index;
		*suffix = name + plen;
		*suffix_len = name_len - plen;
		return EOK;
	}
	return ENOTSUP;
}

int zanop_xattr_get(struct ext4_inode_ref *ref, uint8_t index, const char *name,
		    size_t name_len, void *buf, size_t buf_size, size_t *value_size)
{
	struct xa_state s;
	int rc = xa_open(ref, &s, false);
	if (rc != EOK)
		return rc;
	struct ext4_xattr_entry *e = NULL;
	const uint8_t *vbase = NULL;
	if (xa_has_ibody(&s) && (e = xa_find(&s.ib, index, name, name_len)) != NULL)
		vbase = s.ib.vbase;
	else if (s.xb.held && (e = xa_find(&s.xb.r, index, name, name_len)) != NULL)
		vbase = s.xb.r.vbase;

	if (e == NULL) {
		rc = ENODATA;
	} else if (xa_external(e)) {
		rc = ENOTSUP;
	} else {
		const size_t size = xa_value_size(e);
		if (value_size != NULL)
			*value_size = size;
		if (buf != NULL && buf_size != 0) {
			if (buf_size < size)
				rc = ERANGE;
			else if (size != 0)
				memcpy(buf, vbase + xa_value_off(e), size);
		}
	}
	xa_release(ref, &s.xb);
	return rc;
}

static void xa_list_region(const struct xa_region *r, char *list, size_t size, size_t *total)
{
	for (uint8_t *p = r->first; p != r->last; p += xa_entry_len(xa_entry(p))) {
		const struct ext4_xattr_entry *e = xa_entry(p);
		for (size_t i = 0; i < sizeof(xa_prefixes) / sizeof(xa_prefixes[0]); ++i) {
			if (xa_prefixes[i].index != e->e_name_index)
				continue;
			const size_t plen = xa_prefixes[i].length;
			const size_t len = plen + e->e_name_len + 1;
			if (list != NULL && *total + len <= size) {
				memcpy(list + *total, xa_prefixes[i].prefix, plen);
				memcpy(list + *total + plen, EXT4_XATTR_NAME(e), e->e_name_len);
				list[*total + len - 1] = '\0';
			}
			*total += len;
			break;
		}
	}
}

int zanop_xattr_list(struct ext4_inode_ref *ref, char *list, size_t size, size_t *ret_size)
{
	struct xa_state s;
	const int rc = xa_open(ref, &s, false);
	if (rc != EOK)
		return rc;
	if (size == 0)
		list = NULL;
	size_t total = 0;
	if (xa_has_ibody(&s))
		xa_list_region(&s.ib, list, size, &total);
	if (s.xb.held)
		xa_list_region(&s.xb.r, list, size, &total);
	xa_release(ref, &s.xb);
	if (ret_size != NULL)
		*ret_size = total;
	return list != NULL && total > size ? ERANGE : EOK;
}

int zanop_xattr_set(struct ext4_inode_ref *ref, uint8_t index, const char *name,
		    size_t name_len, const void *value, size_t value_size, int flags)
{
	if (name_len == 0)
		return EINVAL;
	if (name_len > XA_NAME_MAX)
		return ERANGE;
	if (value == NULL && value_size != 0)
		return EINVAL;
	/* Nothing bigger than a block fits anywhere (no ea_inode). Checked
	 * before the size is padded, which would wrap near SIZE_MAX. */
	if (value_size > ext4_sb_get_block_size(&ref->fs->sb))
		return ENOSPC;

	struct xa_state s;
	int rc = xa_open(ref, &s, true);
	if (rc != EOK)
		return rc;

	struct ext4_xattr_entry *in_ib = xa_has_ibody(&s) ? xa_find(&s.ib, index, name, name_len) : NULL;
	struct ext4_xattr_entry *in_blk = s.xb.held ? xa_find(&s.xb.r, index, name, name_len) : NULL;
	const bool found = in_ib != NULL || in_blk != NULL;
	const size_t block_size = ext4_sb_get_block_size(&ref->fs->sb);
	const size_t need = EXT4_XATTR_LEN(name_len) + EXT4_XATTR_SIZE(value_size);

	if ((flags & ZANOP_XATTR_CREATE) && found) {
		rc = EEXIST;
		goto out;
	}
	if ((flags & ZANOP_XATTR_REPLACE) && !found) {
		rc = ENODATA;
		goto out;
	}
	if ((in_ib != NULL && xa_external(in_ib)) || (in_blk != NULL && xa_external(in_blk))) {
		rc = ENOTSUP;
		goto out;
	}

	{
		/* Room in each place once the old value (if it lives there) is gone. */
		size_t ib_room = 0;
		if (s.ib_ok) {
			ib_room = s.ib_fmt ? xa_free(&s.ib) : (size_t)(s.ib.end - s.ib.first) - 4;
			if (in_ib != NULL)
				ib_room += xa_entry_len(in_ib) + xa_value_space(in_ib);
		}
		size_t blk_room = s.xb.held ? xa_free(&s.xb.r) : block_size - XA_HEADER_SIZE - 4;
		if (in_blk != NULL)
			blk_room += xa_entry_len(in_blk) + xa_value_space(in_blk);

		if (s.ib_ok && ib_room >= need) {
			/* In the inode. Take it out of the block first: that may have
			 * to allocate (copy-on-write) and so is the step that can fail. */
			if (in_blk != NULL) {
				rc = xa_block_remove(ref, &s.xb, index, name, name_len);
				if (rc != EOK)
					goto out;
			}
			xa_mark_ext_attr(ref);
			if (!s.ib_fmt) {
				xa_ibody_format(&s.ib);
				s.ib_fmt = true;
			}
			if (in_ib != NULL)
				xa_remove_entry(&s.ib, in_ib);
			xa_insert_entry(&s.ib, index, name, name_len, value, value_size);
			ref->dirty = true;
		} else if (blk_room >= need) {
			if (!s.xb.held)
				rc = xa_block_create(ref, &s.xb);
			else if (xa_refcount(&s.xb) > 1)
				rc = xa_block_unshare(ref, &s.xb);
			if (rc != EOK)
				goto out;
			xa_mark_ext_attr(ref);
			if (in_blk != NULL)
				xa_remove_entry(&s.xb.r, xa_find(&s.xb.r, index, name, name_len));
			xa_insert_entry(&s.xb.r, index, name, name_len, value, value_size);
			rc = xa_block_commit(ref, &s.xb);
			if (in_ib != NULL) {
				xa_remove_entry(&s.ib, in_ib);
				ref->dirty = true;
			}
		} else {
			rc = ENOSPC;
		}
	}
out:
	xa_release(ref, &s.xb);
	return rc;
}

int zanop_xattr_remove(struct ext4_inode_ref *ref, uint8_t index, const char *name,
		       size_t name_len)
{
	struct xa_state s;
	int rc = xa_open(ref, &s, true);
	if (rc != EOK)
		return rc;
	struct ext4_xattr_entry *in_ib = xa_has_ibody(&s) ? xa_find(&s.ib, index, name, name_len) : NULL;
	struct ext4_xattr_entry *in_blk =
	    in_ib == NULL && s.xb.held ? xa_find(&s.xb.r, index, name, name_len) : NULL;
	if (in_ib == NULL && in_blk == NULL) {
		rc = ENODATA;
	} else if ((in_ib != NULL && xa_external(in_ib)) || (in_blk != NULL && xa_external(in_blk))) {
		rc = ENOTSUP;
	} else if (in_ib != NULL) {
		xa_remove_entry(&s.ib, in_ib);
		ref->dirty = true;
	} else {
		rc = xa_block_remove(ref, &s.xb, index, name, name_len);
	}
	xa_release(ref, &s.xb);
	return rc;
}

int zanop_xattr_drop_block(struct ext4_inode_ref *ref)
{
	struct ext4_sblock *sb = &ref->fs->sb;
	struct xa_block xb;
	xb.nr = ext4_inode_get_file_acl(ref->inode, sb);
	xb.held = false;
	if (xb.nr == 0)
		return EOK;
	int rc = EIO;
	if (xa_block_nr_ok(sb, xb.nr))
		rc = ext4_trans_block_get(ref->fs->bdev, &xb.b, xb.nr);
	if (rc != EOK) {
		/* Unreadable or out of range: forget it rather than fail the
		 * removal of the inode (e2fsck reclaims a leaked block). The
		 * same goes for a block without the attribute magic below. */
		ext4_inode_set_file_acl(ref->inode, sb, 0);
		ref->dirty = true;
		return EOK;
	}
	xb.held = true;
	xa_block_region(sb, &xb);
	const bool valid = to_le32(xa_header(&xb)->h_magic) == EXT4_XATTR_MAGIC &&
			   xa_region_check(&xb.r) == EOK;
	if (!valid || xa_refcount(&xb) == 0) {
		/* Not an attribute block: it may belong to someone else, so it
		 * is left alone rather than freed. */
		xa_release(ref, &xb);
		ext4_inode_set_file_acl(ref->inode, sb, 0);
		ref->dirty = true;
		return EOK;
	}
	return xa_block_drop(ref, &xb);
}
