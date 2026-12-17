/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Zanop OS -- ext4 extended attributes for the lwext4 port. Original to
 * Zanop: upstream ext4_xattr.c is GPLv2 and is not imported (see README.md).
 *
 * Works on one inode reference inside a transaction the caller opened
 * (ext4.c does that for the path-based ext4_*xattr() calls). Attributes are
 * kept in the inode body when it has room, otherwise in one external block,
 * in the on-disk format Linux and e2fsprogs use: hashed entries, block
 * entries sorted, a shared block (h_refcount > 1) copied before it is
 * changed, crc32c block checksums under metadata_csum. No heap is used:
 * blocks are edited in place in the block cache.
 *
 * Values stored in a separate inode (the ea_inode feature) can be listed but
 * not read or changed (ENOTSUP).
 */
#ifndef ZANOP_EXT4_XATTR_H
#define ZANOP_EXT4_XATTR_H

#ifdef __cplusplus
extern "C" {
#endif

#include "ext4_config.h"
#include "ext4_types.h"
#include "ext4_fs.h"

/* zanop_xattr_set() flags (same values as Linux's XATTR_CREATE/REPLACE). */
#define ZANOP_XATTR_CREATE  1   /* fail with EEXIST when the name exists */
#define ZANOP_XATTR_REPLACE 2   /* fail with ENODATA when it does not */

/* Splits "user.foo" into a name index and the suffix stored on disk. Only
 * user., trusted. and security. are accepted (ENOTSUP otherwise, system.*
 * included; EINVAL for an empty suffix, ERANGE for one over 255 bytes). */
int zanop_xattr_parse_name(const char *name, size_t name_len, uint8_t *index,
			   const char **suffix, size_t *suffix_len);

/* Copies the value into buf. *value_size is always the full value length.
 * buf == NULL or buf_size == 0 only reports the size; a smaller non-zero
 * buffer is ERANGE. ENODATA when the attribute does not exist. */
int zanop_xattr_get(struct ext4_inode_ref *ref, uint8_t index,
		    const char *name, size_t name_len, void *buf,
		    size_t buf_size, size_t *value_size);

/* Writes every name as "prefix.suffix\0". *ret_size is the total length;
 * list == NULL or size == 0 only reports it, a smaller buffer is ERANGE. */
int zanop_xattr_list(struct ext4_inode_ref *ref, char *list, size_t size,
		     size_t *ret_size);

int zanop_xattr_set(struct ext4_inode_ref *ref, uint8_t index,
		    const char *name, size_t name_len, const void *value,
		    size_t value_size, int flags);

int zanop_xattr_remove(struct ext4_inode_ref *ref, uint8_t index,
		       const char *name, size_t name_len);

/* Drops the inode's reference to its attribute block (freed when it was the
 * last one) and clears i_file_acl. Used when the inode itself is freed. */
int zanop_xattr_drop_block(struct ext4_inode_ref *ref);

#ifdef __cplusplus
}
#endif

#endif /* ZANOP_EXT4_XATTR_H */
