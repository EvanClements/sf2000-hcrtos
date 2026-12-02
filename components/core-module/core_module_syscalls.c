/*
 * core_module_syscalls.c -- newlib syscall bridge for core modules.
 *
 * A module links its own newlib, whose reentrant stubs call the non-underscore
 * POSIX names (open/read/write/lseek/close/fstat/...). A self-contained module
 * cannot resolve firmware symbols, so every syscall here forwards to the
 * firmware through the sf_core_abi (set by core_module_entry). sbrk() is local
 * and backed by the module's reserved .heap section.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <errno.h>
#include <stdint.h>
#include <stdarg.h>

#include "module_loader.h"

static const struct sf_core_abi *g_abi;

void core_module_set_abi(const struct sf_core_abi *abi)
{
    g_abi = abi;
}

/* ------------------------------------------------------------------ */
/* Heap (local .heap section)                                          */
/* ------------------------------------------------------------------ */

extern char __heap_start[];
extern char __heap_end[];

static char *heap_cur;

void *sbrk(ptrdiff_t incr)
{
    char *prev;
    if (heap_cur == 0)
        heap_cur = __heap_start;
    prev = heap_cur;
    if (heap_cur + incr > __heap_end)
        return (void *)-1;
    heap_cur += incr;
    return prev;
}

void *_sbrk(ptrdiff_t incr) { return sbrk(incr); }

/* ------------------------------------------------------------------ */
/* File I/O (bridge to firmware VFS)                                   */
/* ------------------------------------------------------------------ */

int open(const char *path, int flags, ...)
{
    va_list ap;
    mode_t mode = 0;
    va_start(ap, flags);
    mode = va_arg(ap, mode_t);
    va_end(ap);

    if (g_abi)
        return g_abi->open(path, flags, mode);
    errno = ENOSYS;
    return -1;
}

int close(int fd)
{
    if (g_abi)
        return g_abi->close(fd);
    errno = ENOSYS;
    return -1;
}

ssize_t read(int fd, void *buf, size_t n)
{
    if (g_abi)
        return g_abi->read(fd, buf, n);
    errno = ENOSYS;
    return -1;
}

ssize_t write(int fd, const void *buf, size_t n)
{
    if (g_abi)
        return g_abi->write(fd, buf, n);
    errno = ENOSYS;
    return -1;
}

off_t lseek(int fd, off_t off, int whence)
{
    if (g_abi)
        return g_abi->lseek(fd, off, whence);
    errno = ENOSYS;
    return (off_t)-1;
}

int fstat(int fd, struct stat *st)
{
    if (g_abi)
        return g_abi->fstat(fd, st);
    errno = ENOSYS;
    return -1;
}

int stat(const char *path, struct stat *st)
{
    if (g_abi)
        return g_abi->stat(path, st);
    errno = ENOSYS;
    return -1;
}

int ftruncate(int fd, off_t length)
{
    if (g_abi)
        return g_abi->ftruncate(fd, length);
    errno = ENOSYS;
    return -1;
}

int isatty(int fd)
{
    if (g_abi)
        return g_abi->isatty(fd);
    return 0;
}

int unlink(const char *path)
{
    if (g_abi)
        return g_abi->unlink(path);
    errno = ENOSYS;
    return -1;
}

int rename(const char *a, const char *b)
{
    if (g_abi)
        return g_abi->rename(a, b);
    errno = ENOSYS;
    return -1;
}

int mkdir(const char *path, mode_t mode)
{
    if (g_abi)
        return g_abi->mkdir(path, mode);
    errno = ENOSYS;
    return -1;
}

int rmdir(const char *path)
{
    if (g_abi)
        return g_abi->rmdir(path);
    errno = ENOSYS;
    return -1;
}

/* Directory (layout-compatible with the hcrtos dirent.h; DIR is void). */
struct dirent {
    uint8_t d_type;
    char d_name[256];
};

void *opendir(const char *name)
{
    if (g_abi)
        return g_abi->opendir(name);
    errno = ENOSYS;
    return NULL;
}

struct dirent *readdir(void *dirp)
{
    if (g_abi)
        return (struct dirent *)g_abi->readdir(dirp);
    errno = ENOSYS;
    return NULL;
}

int closedir(void *dirp)
{
    if (g_abi)
        return g_abi->closedir(dirp);
    errno = ENOSYS;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Time / misc (not bridged; stubs)                                    */
/* ------------------------------------------------------------------ */

int gettimeofday(struct timeval *tv, void *tz)
{
    if (g_abi)
        return g_abi->gettimeofday(tv, tz);
    return -1;
}

int getpid(void)
{
    return 1;
}

int kill(int pid, int sig)
{
    (void)pid; (void)sig;
    errno = ENOSYS;
    return -1;
}

int link(const char *a, const char *b)
{
    (void)a; (void)b;
    errno = ENOSYS;
    return -1;
}

int times(void *t)
{
    (void)t;
    return -1;
}

void _exit(int status)
{
    (void)status;
    for (;;)
        ;
}
