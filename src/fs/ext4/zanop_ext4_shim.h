/* SPDX-License-Identifier: BSD-3-Clause
 * Zanop OS -- freestanding C library shims for the BSD-licensed lwext4
 * sources in src/fs/ext4/. Original to Zanop (AGPL-3.0 applies to this file
 * only; the lwext4 sources keep their BSD-3-Clause notices).
 *
 * The lwext4 library normally builds against a hosted C library. Zanop has
 * none, so this header supplies the few freestanding replacements the
 * library actually calls, and the build forces it in before every lwext4
 * translation unit (-include fs/ext4/zanop_ext4_shim.h).
 *
 * Missing hosted features are turned off in ext4_config.h overrides at the
 * bottom of this file:
 *   CONFIG_DEBUG_PRINTF  -> 0 (debug printfs route to nowhere, no stdio)
 *   CONFIG_DEBUG_ASSERT  -> 0 (asserts compile out, no stdio)
 *   CONFIG_XATTR_ENABLE  -> 0 (ext4_xattr.c is GPLv2 and is not imported)
 *   CONFIG_HAVE_OWN_ERRNO -> 1 (errno.h unavailable)
 *   CONFIG_HAVE_OWN_OFLAGS -> 1 (fcntl.h unavailable)
 */
#ifndef ZANOP_EXT4_SHIM_H
#define ZANOP_EXT4_SHIM_H

/* Pull the kernel's freestanding types first. */
#include "../../types.hpp"

/* <stdio.h>, <assert.h>, <errno.h>, <fcntl.h> etc. do not exist; provide
 * compile-time shims the library tolerates. */

/* PRIu32/PRIx32/PRIu64/PRIX64 format macros: x86-64 LP64 fixed widths. */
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

/* inttypes is not available; the shims above cover the used macros. */

/* assert.h: lwext4's own assert path is compiled out by the config override
 * below; a fallback definition keeps any stray include harmless. */
#ifndef assert
#define assert(x) ((void)sizeof((x) ? 1 : 0))
#endif

/* errno.h: the library uses plain ENOSYS/ENOTSUP/etc; supply the standard
 * values it references when CONFIG_HAVE_OWN_ERRNO resolves through the
 * compat errno header instead of <errno.h>. */
#ifndef ENOSYS
#define ENOSYS 78
#endif
#ifndef ENOTSUP
#define ENOTSUP 45
#endif
#ifndef EOK
#define EOK 0
#endif

#endif /* ZANOP_EXT4_SHIM_H */

/* ---- ext4_config.h overrides (must follow the include above) ----------- */
#ifndef CONFIG_USE_DEFAULT_CFG
#define CONFIG_USE_DEFAULT_CFG 1
#endif
/* Freestanding: no hosted stdio for the debug/assert paths. */
#ifdef CONFIG_DEBUG_PRINTF
#undef CONFIG_DEBUG_PRINTF
#endif
#define CONFIG_DEBUG_PRINTF 0
#ifdef CONFIG_DEBUG_ASSERT
#undef CONFIG_DEBUG_ASSERT
#endif
#define CONFIG_DEBUG_ASSERT 0
/* ext4_xattr.c is GPLv2; it is not part of this import. */
#ifdef CONFIG_XATTR_ENABLE
#undef CONFIG_XATTR_ENABLE
#endif
#define CONFIG_XATTR_ENABLE 0
/* Zanop maps the library's errno spellings onto its own values. */
#ifdef CONFIG_HAVE_OWN_ERRNO
#undef CONFIG_HAVE_OWN_ERRNO
#endif
#define CONFIG_HAVE_OWN_ERRNO 1
#ifdef CONFIG_HAVE_OWN_OFLAGS
#undef CONFIG_HAVE_OWN_OFLAGS
#endif
#define CONFIG_HAVE_OWN_OFLAGS 1
