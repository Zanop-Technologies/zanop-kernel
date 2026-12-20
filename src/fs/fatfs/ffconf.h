/* Zanop OS FatFs configuration -- minimal feature set.
 *
 * Derived from the upstream ffconf_template.h (R0.16, FFCONF_DEF 80386).
 * Everything not needed by the kernel's FS:: API is disabled:
 *   - no f_printf/f_gets/f_puts/f_putc string I/O (FF_USE_STRFUNC)
 *   - no f_findfirst/f_findnext pattern search (FF_USE_FIND)
 *   - formatting is enabled for the installer (FAT12/16/32, no exFAT)
 *   - no f_expand preallocation, no f_lseek fast-seek tables
 *   - no f_chmod/f_chtime, f_getlabel/f_setlabel, f_forward
 *   - no exFAT, no long file names (8.3 only), no relative paths
 *   - code page 437 (US ASCII) so ffunicode.c is not even linked
 *   - no RTC: timestamps are fixed by FF_FS_NORTC
 */
#ifndef FF_ZANOP_CONF
#define FF_ZANOP_CONF
/* Define the port marker before anything else, so ff.h (which includes
 * this file) sees it before picking its integer types. */
#define FF_ZANOP_PORT 1
#define FFCONF_DEF 80386 /* Revision ID (must match ff.h) */

#define FF_FS_READONLY  0   /* read+write */
#define FF_FS_MINIMIZE  0   /* keep f_stat/f_getfree: the FS:: API reports sizes/free bytes */
#define FF_USE_FIND     0
#define FF_USE_MKFS     1
#define FF_USE_FASTSEEK 0
#define FF_USE_EXPAND   0
#define FF_USE_CHMOD    0
#define FF_USE_LABEL    0
#define FF_USE_FORWARD  0
#define FF_USE_STRFUNC  0
#define FF_PRINT_LLI    0
#define FF_PRINT_FLOAT  0
#define FF_STRF_ENCODE  0
#define FF_CODE_PAGE    437
#define FF_USE_LFN      1   /* long names: static work buffer (single-threaded kernel loop) */
#define FF_MAX_LFN      255
#define FF_LFN_UNICODE  0
#define FF_LFN_BUF      255
#define FF_SFN_BUF      12
#define FF_FS_RPATH     0
#define FF_PATH_DEPTH   10
#define FF_VOLUMES      1
#define FF_STR_VOLUME_ID 0
#define FF_VOLUME_STRS  "RAM","NAND","CF","SD","SD2","USB","USB2","USB3"
#define FF_MULTI_PARTITION 0
#define FF_MIN_SS       512
#define FF_MAX_SS       512
#define FF_LBA64        0
#define FF_MIN_GPT      0x10000000
#define FF_USE_TRIM     0
#define FF_FS_TINY      0
#define FF_FS_EXFAT     0
#define FF_FS_NORTC     1   /* no RTC in the kernel yet; fixed timestamp */
#define FF_NORTC_MON    1
#define FF_NORTC_MDAY   1
#define FF_NORTC_YEAR   2025
#define FF_FS_CRTIME    0
#define FF_FS_NOFSINFO  0
#define FF_FS_LOCK      0   /* no file-locking table (single-threaded kernel loop) */
#define FF_FS_REENTRANT 0
#define FF_FS_TIMEOUT   1000

#endif /* FF_ZANOP_CONF */
