/*
 * core_module_syscalls.c -- newlib syscall stubs for core modules.
 *
 * A module links its own newlib, whose reentrant stubs call the non-underscore
 * POSIX names (open/read/write/lseek/close/fstat/...). The firmware provides
 * these, but a self-contained module cannot resolve firmware symbols, so they
 * must be bridged through the sf_core_abi.
 *
 * Current state: STUBS returning ENOSYS so the module links and loads. The
 * file-I/O bridge (module stubs -> abi->open/read/lseek/close/fstat) is the
 * next step and is what actually makes retro_load_game() able to read a ROM.
 * sbrk() is real (backed by the module's reserved .heap section).
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <errno.h>
#include <stdint.h>

/* Module heap (reserved .heap section, see module.ld). */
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

/* Older newlib configs call _sbrk. */
void *_sbrk(ptrdiff_t incr) { return sbrk(incr); }

/* ------------------------------------------------------------------ */
/* File I/O (stubs for now -- bridge to the ABI next)                  */
/* ------------------------------------------------------------------ */

int open(const char *path, int flags, ...)
{
    (void)path; (void)flags;
    errno = ENOSYS;
    return -1;
}

int close(int fd)
{
    (void)fd;
    errno = ENOSYS;
    return -1;
}

ssize_t read(int fd, void *buf, size_t n)
{
    (void)fd; (void)buf; (void)n;
    errno = ENOSYS;
    return -1;
}

ssize_t write(int fd, const void *buf, size_t n)
{
    (void)fd; (void)buf; (void)n;
    errno = ENOSYS;
    return -1;
}

off_t lseek(int fd, off_t off, int whence)
{
    (void)fd; (void)off; (void)whence;
    errno = ENOSYS;
    return (off_t)-1;
}

int fstat(int fd, struct stat *st)
{
    (void)fd; (void)st;
    errno = ENOSYS;
    return -1;
}

int stat(const char *path, struct stat *st)
{
    (void)path; (void)st;
    errno = ENOSYS;
    return -1;
}

int ftruncate(int fd, off_t length)
{
    (void)fd; (void)length;
    errno = ENOSYS;
    return -1;
}

int mkdir(const char *path, mode_t mode)
{
    (void)path; (void)mode;
    errno = ENOSYS;
    return -1;
}

/* Directory stubs. Match the hcrtos dirent.h layout (DIR is void). */
struct dirent {
    uint8_t d_type;
    char d_name[256];
};

typedef void DIR;

DIR *opendir(const char *name)
{
    (void)name;
    errno = ENOSYS;
    return NULL;
}

struct dirent *readdir(DIR *dirp)
{
    (void)dirp;
    errno = ENOSYS;
    return NULL;
}

int closedir(DIR *dirp)
{
    (void)dirp;
    errno = ENOSYS;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Misc                                                               */
/* ------------------------------------------------------------------ */

int isatty(int fd)
{
    (void)fd;
    return 0;
}

int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tv; (void)tz;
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

int unlink(const char *path)
{
    (void)path;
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
