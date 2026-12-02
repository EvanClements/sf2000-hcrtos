/*
 * module_loader.c -- load SD-card libretro core modules.
 *
 * Reads /mnt/sda1/cores/<id>.bin (a fixed-address, fully-linked core image
 * with a sf_core_module_header prepended) into a reserved memory slot, clears
 * BSS, flushes caches, and calls the module entry to obtain the libretro
 * exports. See docs/MODULE_LOADER.md.
 *
 * NOT yet wired into retro_main.c; this is the loader skeleton + ABI.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>

#include "module_loader.h"
#include <cpu_func.h>
#include <kernel/io.h>
#include <kernel/lib/fdt_api.h>

/* ------------------------------------------------------------------ */
/* Core -> host callback table. The frontend fills these before calling
 * retro_set_*; the sf_wrap_* trampolines (module_trampolines.S) load them
 * while swapping to the firmware $gp. */
/* ------------------------------------------------------------------ */

void *sf_host_cb[6];

/* ------------------------------------------------------------------ */
/* ABI (firmware services handed to the module)                        */
/* ------------------------------------------------------------------ */

static void abi_log(enum retro_log_level level, const char *fmt, ...)
{
    va_list ap;
    (void)level;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

/* The firmware open() is variadic; the ABI uses a fixed 3-arg shape. */
static int abi_open(const char *path, int flags, mode_t mode)
{
    return open(path, flags, mode);
}

/* The firmware VFS read()/write() return int; the ABI uses ssize_t. */
static ssize_t abi_read(int fd, void *buf, size_t n)
{
    return (ssize_t)read(fd, buf, n);
}

static ssize_t abi_write(int fd, const void *buf, size_t n)
{
    return (ssize_t)write(fd, buf, n);
}

/* Normalize dirent types (hcrtos DIR is void; sf_dirent mirrors it). */
static void *abi_opendir(const char *name)
{
    return (void *)opendir(name);
}

static struct sf_dirent *abi_readdir(void *dirp)
{
    return (struct sf_dirent *)readdir((DIR *)dirp);
}

static int abi_closedir(void *dirp)
{
    return closedir((DIR *)dirp);
}

static struct sf_core_abi g_abi = {
    .abi_version      = (SF_CORE_ABI_MAJOR << 16) | SF_CORE_ABI_MINOR,
    .abi_size         = sizeof(struct sf_core_abi),
    .log              = abi_log,
    .cache_flush      = cache_flush,
    .cache_invalidate = cache_invalidate,
    .open             = abi_open,
    .close            = close,
    .read             = abi_read,
    .write            = abi_write,
    .lseek            = lseek,
    .fstat            = fstat,
    .stat             = stat,
    .ftruncate        = ftruncate,
    .isatty           = isatty,
    .unlink           = unlink,
    .rename           = rename,
    .mkdir            = mkdir,
    .rmdir            = rmdir,
    .opendir          = abi_opendir,
    .readdir          = abi_readdir,
    .closedir         = abi_closedir,
    .gettimeofday     = gettimeofday,
};

/* ------------------------------------------------------------------ */
/* Loader                                                             */
/* ------------------------------------------------------------------ */

/* Module slot, reserved in the DTS memory-mapping as "coremem"
 * (physical 0x02000000, 32 MiB). Read it from the DTS; fall back to the
 * same values if the node is absent. */
#define SF_CORE_FALLBACK_ADDR 0x82000000u
#define SF_CORE_FALLBACK_SIZE 0x02000000u

static int get_coremem_slot(uint32_t *addr_out, uint32_t *size_out)
{
    u32 start = 0, size = 0;
    int np = fdt_get_node_offset_by_path("/hcrtos/memory-mapping/coremem");

    if (np < 0)
        return -1;
    fdt_get_property_u_32_index(np, "reg", 0, &start);
    fdt_get_property_u_32_index(np, "reg", 1, &size);
    if (size == 0)
        return -1;

    *addr_out = (uint32_t)MIPS_CACHED_ADDR(start);
    *size_out = size;
    return 0;
}

#define SF_CORE_DIR "/mnt/sda1/cores"

static int check_header(const struct sf_core_module_header *h,
                       uint32_t slot_addr, uint32_t slot_size)
{
    if (h->magic != SF_CORE_MODULE_MAGIC)
        return -1;
    if (h->format_version != SF_CORE_MODULE_FORMAT_VERSION)
        return -1;
    if (h->endian_marker != SF_CORE_MODULE_ENDIAN_LE)
        return -1;
    if (h->header_size < sizeof(*h))
        return -1;
    if (h->abi_major > SF_CORE_ABI_MAJOR ||
        (h->abi_major == SF_CORE_ABI_MAJOR && h->abi_minor > SF_CORE_ABI_MINOR))
        return -1;
    if (h->abi_size > sizeof(struct sf_core_abi))
        return -1;
    if (h->export_size > sizeof(struct core_module_exports))
        return -1;
    if (h->load_addr != slot_addr)
        return -1;
    if (h->mem_size > slot_size)
        return -1;
    return 0;
}

/* Call the module entry with the module $gp active, capturing its return
 * value (the exports pointer). */
static const struct core_module_exports *call_entry(core_module_entry_t fn,
                                                    uint32_t gp,
                                                    const struct sf_core_abi *abi)
{
    register const struct core_module_exports *ret __asm__("v0");
    __asm__ volatile(
        "move  $t8, $gp\n\t"
        "move  $t9, %1\n\t"
        "move  $gp, %2\n\t"
        "move  $a0, %3\n\t"
        "jalr  $t9\n\t"
        "nop\n\t"
        "move  $gp, $t8\n\t"
        : "=r"(ret)
        : "r"(fn), "r"(gp), "r"(abi)
        : "t8", "t9", "a0", "memory");
    return ret;
}

int sf_core_module_load(sf_core_module *out, const char *core_id)
{
    char path[SF_CORE_MODULE_ID_MAX + 64];
    struct sf_core_module_header hdr;
    uint32_t slot_addr = SF_CORE_FALLBACK_ADDR;
    uint32_t slot_size = SF_CORE_FALLBACK_SIZE;
    uint8_t *slot;
    FILE *fp;
    size_t n;

    if (!out || !core_id)
        return -1;
    memset(out, 0, sizeof(*out));

    (void)get_coremem_slot(&slot_addr, &slot_size);
    slot = (uint8_t *)slot_addr;

    snprintf(path, sizeof(path), SF_CORE_DIR "/%s.bin", core_id);
    fp = fopen(path, "rb");
    if (!fp) {
        printf("[module_loader] open %s failed (errno=%d)\n", path, errno);
        return -1;
    }

    n = fread(&hdr, 1, sizeof(hdr), fp);
    if (n != sizeof(hdr) || check_header(&hdr, slot_addr, slot_size) != 0) {
        printf("[module_loader] bad header in %s\n", path);
        fclose(fp);
        return -1;
    }

    /* Copy the image into the reserved slot (after the header). */
    n = fread(slot, 1, hdr.image_size, fp);
    if (n != hdr.image_size) {
        printf("[module_loader] short read: %u/%u\n", (unsigned)n, hdr.image_size);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    /* Clear BSS. */
    if (hdr.bss_size)
        memset(slot + hdr.bss_offset, 0, hdr.bss_size);

    /* Make the freshly-written image visible to the I-cache. */
    cache_flush(slot, hdr.mem_size);
    cache_invalidate(slot, hdr.mem_size);

    out->exports = call_entry((core_module_entry_t)(uintptr_t)hdr.entry,
                              hdr.gp, &g_abi);
    if (!out->exports) {
        printf("[module_loader] %s entry returned NULL\n", core_id);
        return -1;
    }

    out->module_gp = hdr.gp;
    out->load_addr = hdr.load_addr;
    out->mem_size  = hdr.mem_size;
    snprintf(out->core_id, sizeof(out->core_id), "%s", hdr.core_id);
    snprintf(out->extensions, sizeof(out->extensions), "%s", hdr.extensions);

    printf("[module_loader] loaded %s (%u bytes, entry 0x%08x)\n",
           out->core_id, out->mem_size, hdr.entry);
    return 0;
}

void sf_core_module_unload(sf_core_module *m)
{
    if (!m || !m->load_addr)
        return;
    /* Drop stale code from the I-cache; the arena is reusable after. */
    cache_invalidate((void *)(uintptr_t)m->load_addr, m->mem_size);
    memset(m, 0, sizeof(*m));
}
