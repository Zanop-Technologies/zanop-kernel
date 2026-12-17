// SPDX-License-Identifier: AGPL-3.0-only
// Symbol-name helper for the host tests, which bind libc functions to
// differently named declarations with __asm__ labels (the freebsd:: namespace
// shadows printf/free). Mach-O prefixes C symbols with an underscore; ELF does not.
#pragma once

#ifdef __APPLE__
#define HOST_SYM(name) "_" name
#else
#define HOST_SYM(name) name
#endif
