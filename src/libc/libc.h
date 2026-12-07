// Zanop user-space C library.
//
// This is the ring-3 side of the process ABI: it assumes the kernel's ELF
// loader (src/process_vm.cpp) has set up a stack with the standard
// argc/argv/envp layout, and talks to the kernel through the Linux x86-64
// syscall convention the SYSCALL instruction provides (see usermode.asm).
//
// Sources:
//   crt0.asm     -- _start: reads argc/argv/envp off the stack, clears
//                   .bss, calls main, exits with its return value.
//   syscall.h    -- inline syscall wrappers (read/write/open/close/...).
//   libc.cpp     -- string, stdio (write to fd 1), memory (brk-based
//                   allocator), and the few <stdlib.h> bits programs need.
//
// The library is freestanding and linked into user programs with
// -nostdlib; see Makefile for the user-program build recipe.

#ifndef ZANOP_LIBC_H
#define ZANOP_LIBC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- memory -----------------------------------------------------------------
void*  malloc(size_t size);
void   free(void* ptr);
void*  calloc(size_t count, size_t size);
void*  realloc(void* ptr, size_t size);

// ---- string -----------------------------------------------------------------
size_t strlen(const char* s);
int    strcmp(const char* a, const char* b);
void*  memcpy(void* dest, const void* src, size_t n);
void*  memset(void* dest, int c, size_t n);
char*  strcpy(char* dest, const char* src);

// ---- stdio ------------------------------------------------------------------
// Output goes to fd 1 (stdout); input from fd 0.
int    printf(const char* fmt, ...);
int    putchar(int c);
int    puts(const char* s);
int    getchar(void);

// ---- stdlib -----------------------------------------------------------------
void   exit(int status) __attribute__((noreturn));
void   abort(void) __attribute__((noreturn));
int    atoi(const char* s);

// ---- unistd -----------------------------------------------------------------
long   read(int fd, void* buf, unsigned long count);
long   write(int fd, const void* buf, unsigned long count);
int    open(const char* path, int flags, int mode);
int    close(int fd);
int    getpid(void);
int    execve(const char* path, char* const argv[], char* const envp[]);
int    wait(int* status);
void*  sbrk(long increment);

#ifdef __cplusplus
}
#endif

#endif
