/* SPDX-License-Identifier: BSD-3-Clause
 * Zanop OS -- freestanding shims + configuration for the BSD-licensed
 * lwext4 v1.0.0 sources in src/fs/ext4/.
 *
 * Original to Zanop: this file carries the kernel's AGPL-3.0 header only for
 * its own code; every lwext4 source next to it keeps its BSD-3-Clause
 * notice and stays BSD-licensed (see README.md, "ext4 as the default
 * filesystem").
 *
 * The library normally builds against a hosted C library. Zanop has none,
 * so this header supplies freestanding replacements for the few hosted
 * features the library touches, and turns the rest off via ext4_config.h
 * overrides at the bottom. The build forces this file in before every
 * lwext4 translation unit (-include fs/ext4/zanop_ext4_shim.h).
 *
 * Disabled here:
 *   CONFIG_DEBUG_PRINTF -> 0  no stdio for debug printfs
 *   CONFIG_DEBUG_ASSERT -> 0  asserts compile out
 *   CONFIG_XATTR_ENABLE -> 0  ext4_xattr.c is GPLv2 and is NOT imported;
 *                             the xattr entry points in ext4.c are replaced
 *                             by Zanop originals returning ENOTSUP
 *   CONFIG_HAVE_OWN_ERRNO  -> 1  no <errno.h>; ext4_errno.h provides values
 *   CONFIG_HAVE_OWN_OFLAGS -> 1  no <fcntl.h>; ext4_oflags.h provides flags
 */
#ifndef ZANOP_EXT4_SHIM_H
#define ZANOP_EXT4_SHIM_H

/* Freestanding subset: define only what lwext4 actually needs, without
 * pulling the hosted <stdint.h>/<stddef.h>, whose definitions clash with
 * the kernel's own freestanding spellings on this target. */
#include "../../types.hpp"   /* uintN_t, size_t, memset/memcpy/str*, bool */
#include "../../memory/allocator.hpp"   /* Memory::allocate/deallocate */

/* Signed fixed-width types (src/types.hpp only defines the unsigned set). */
typedef signed char        int8_t;
typedef signed short       int16_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;

/* End the C-visible portion here: everything below is C++-only glue that
 * would break the .c sources compiled as C++. */
#ifndef ZANOP_EXT4_SHIM_TYPES_ONLY
#define ZANOP_EXT4_SHIM_TYPES_ONLY
#endif

#ifdef __cplusplus
namespace zanop_shim {
inline void* shim_malloc(size_t size) { return Memory::allocate(size, 16); }
inline void  shim_free(void* p) { if (p) Memory::deallocate(p); }
inline void* shim_calloc(size_t n, size_t sz) {
    void* p = Memory::allocate(n * sz, 16);
    if (p) memset(p, 0, n * sz);
    return p;
}
}
extern "C" {
inline void* malloc(size_t size) { return zanop_shim::shim_malloc(size); }
inline void  free(void* p) { zanop_shim::shim_free(p); }
inline void* calloc(size_t n, size_t sz) {
    return zanop_shim::shim_calloc(n, sz);
}
inline void* realloc(void*, size_t) { return nullptr; }
inline void  abort(void) { for (;;) __asm__ volatile("hlt"); }
}
#endif

/* <inttypes.h>: fixed-width format macros used by a few debug sites. */
#ifndef PRIu32
#define PRIu32 "u"
#define PRIi32 "i"
#define PRIx32 "x"
#define PRIX32 "X"
#define PRIu64 "lu"
#define PRIi64 "ld"
#define PRIx64 "lx"
#define PRIX64 "lX"
#endif

/* <assert.h> fallback; lwext4's own assert path is compiled out below. */
#ifndef assert
#define assert(x) ((void)(x))
#endif

#endif /* ZANOP_EXT4_SHIM_H */

/* ---- ext4_config.h overrides (applied after the library's defaults) ---- */
#ifdef CONFIG_USE_DEFAULT_CFG
#undef CONFIG_USE_DEFAULT_CFG
#endif
#define CONFIG_USE_DEFAULT_CFG 1   /* shim supplies the default config */

/* Default feature set (upstream values) for the freestanding build. */
#ifndef CONFIG_EXT_FEATURE_SET_LVL
#define CONFIG_EXT_FEATURE_SET_LVL 4
#endif
#ifndef CONFIG_EXTENTS_ENABLE
#define CONFIG_EXTENTS_ENABLE 1
#endif
#ifndef CONFIG_JOURNAL_ENABLE
#define CONFIG_JOURNAL_ENABLE 1
#endif
#ifndef CONFIG_BLOCK_CACHE_ENABLE
#define CONFIG_BLOCK_CACHE_ENABLE 1
#endif
#ifndef CONFIG_MAX_DIR_LEVELS
#define CONFIG_MAX_DIR_LEVELS 4
#endif
#ifndef CONFIG_MAX_MOUNTPOINT_COUNT
#define CONFIG_MAX_MOUNTPOINT_COUNT 4
#endif
#ifndef CONFIG_CACHE_MAX_SIZE
#define CONFIG_CACHE_MAX_SIZE (8 * 1024)
#endif

#ifdef CONFIG_DEBUG_PRINTF
#undef CONFIG_DEBUG_PRINTF
#endif
#define CONFIG_DEBUG_PRINTF 0

#ifdef CONFIG_DEBUG_ASSERT
#undef CONFIG_DEBUG_ASSERT
#endif
#define CONFIG_DEBUG_ASSERT 0

#ifdef CONFIG_XATTR_ENABLE
#undef CONFIG_XATTR_ENABLE
#endif
#define CONFIG_XATTR_ENABLE 0

#ifdef CONFIG_HAVE_OWN_ERRNO
#undef CONFIG_HAVE_OWN_ERRNO
#endif
#define CONFIG_HAVE_OWN_ERRNO 1

#ifdef CONFIG_HAVE_OWN_OFLAGS
#undef CONFIG_HAVE_OWN_OFLAGS
#endif
#define CONFIG_HAVE_OWN_OFLAGS 1
