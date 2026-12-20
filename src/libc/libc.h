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
//   libc.cpp     -- syscall wrappers, a brk-based allocator, memory/string
//                   functions, and a small set of stdlib functions.
//   stdio.cpp    -- formatted output and basic character/string I/O.
//
// The library is freestanding and linked into user programs with
// -nostdlib; see Makefile for the user-program build recipe.

#ifndef ZANOP_LIBC_H
#define ZANOP_LIBC_H

#include <stdint.h>
#include <stddef.h>

#define EPERM 1
#define ENOENT 2
#define EINTR 4
#define EIO 5
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EEXIST 17
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOSPC 28
#define ERANGE 34
#define ENOSYS 38
#define EOVERFLOW 75

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_TRUNC 01000
#define O_APPEND 02000

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#ifdef __cplusplus
extern "C" {
#endif

extern int errno;

// ---- memory -----------------------------------------------------------------
void*  malloc(size_t size);
void   free(void* ptr);
void*  calloc(size_t count, size_t size);
void*  realloc(void* ptr, size_t size);
void*  memmove(void* dest, const void* src, size_t n);
int    memcmp(const void* a, const void* b, size_t n);

// ---- string -----------------------------------------------------------------
size_t strlen(const char* s);
size_t strnlen(const char* s, size_t maxlen);
int    strcmp(const char* a, const char* b);
int    strncmp(const char* a, const char* b, size_t n);
void*  memcpy(void* dest, const void* src, size_t n);
void*  memset(void* dest, int c, size_t n);
char*  strcpy(char* dest, const char* src);
char*  strncpy(char* dest, const char* src, size_t n);
char*  strcat(char* dest, const char* src);
char*  strchr(const char* s, int c);
char*  strrchr(const char* s, int c);
char*  strstr(const char* haystack, const char* needle);
long   strtol(const char* s, char** endptr, int base);
int    abs(int value);

// ---- stdio ------------------------------------------------------------------
// Output goes to fd 1 (stdout); input from fd 0.
int    printf(const char* fmt, ...);
int    vprintf(const char* fmt, __builtin_va_list args);
int    dprintf(int fd, const char* fmt, ...);
int    vdprintf(int fd, const char* fmt, __builtin_va_list args);
int    snprintf(char* dest, size_t size, const char* fmt, ...);
int    vsnprintf(char* dest, size_t size, const char* fmt, __builtin_va_list args);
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
int    open(const char* path, int flags, ...);
int    close(int fd);
int    getpid(void);
int    getppid(void);
int    execve(const char* path, char* const argv[], char* const envp[]);
int    wait(int* status);
long   lseek(int fd, long offset, int whence);
int    unlink(const char* path);
int    chdir(const char* path);
char*  getcwd(char* buffer, size_t size);
int    dup(int fd);
int    dup2(int oldfd, int newfd);
int    access(const char* path, int mode);
int    mkdir(const char* path, unsigned mode);
int    rmdir(const char* path);
int    rename(const char* oldpath, const char* newpath);
int    ftruncate(int fd, long length);
unsigned int umask(unsigned int mask);
unsigned int getuid(void);
unsigned int getgid(void);
void*  sbrk(long increment);

#ifdef __cplusplus
}
#endif

#endif
