/*
 * module_loader.h -- SD-loaded libretro core module contract.
 *
 * A core module is a fully-linked, fixed-address image (newlib + libstdc++ +
 * libretro-common + core) with a small header prepended. The firmware reads it
 * into a reserved memory slot and calls its entry point to obtain the libretro
 * exports. All cross-boundary calls go through $gp trampolines (see
 * module_trampolines.S); never call a module pointer directly.
 *
 * See docs/MODULE_LOADER.md.
 */
#ifndef SF2000_MODULE_LOADER_H
#define SF2000_MODULE_LOADER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "libretro.h"

/* ------------------------------------------------------------------ */
/* Module file header (first bytes of <id>.bin)                       */
/* ------------------------------------------------------------------ */

#define SF_CORE_MODULE_MAGIC         0x4D434653u   /* "SFCM" LE */
#define SF_CORE_MODULE_FORMAT_VERSION 1
#define SF_CORE_MODULE_ENDIAN_LE     0x01020304u

#define SF_CORE_MODULE_ID_MAX         16
#define SF_CORE_MODULE_EXTS_MAX       32

struct sf_core_module_header {
    uint32_t magic;                 /* SF_CORE_MODULE_MAGIC */
    uint32_t header_size;           /* sizeof(struct sf_core_module_header) */
    uint32_t format_version;        /* SF_CORE_MODULE_FORMAT_VERSION */
    uint32_t endian_marker;         /* SF_CORE_MODULE_ENDIAN_LE */

    /* Required ABI. Loader refuses a module it cannot satisfy. */
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t abi_size;              /* min sizeof(struct sf_core_abi) */
    uint32_t export_size;           /* sizeof(struct core_module_exports) */

    /* Image layout (all addresses are cached KSEG0). */
    uint32_t load_addr;             /* where the image is copied */
    uint32_t image_size;            /* bytes after the header to copy */
    uint32_t mem_size;              /* image + BSS */
    uint32_t bss_offset;            /* offset of BSS within mem (== image_size) */
    uint32_t bss_size;
    uint32_t entry;                 /* core_module_entry() address */
    uint32_t gp;                    /* module _gp */

    char     core_id[SF_CORE_MODULE_ID_MAX];       /* "fceumm", "gambatte" */
    char     extensions[SF_CORE_MODULE_EXTS_MAX];  /* "nes|fds", "gb|gbc" */
};

/* ------------------------------------------------------------------ */
/* Firmware services passed to the module entry (versioned, append-only) */
/* ------------------------------------------------------------------ */

#define SF_CORE_ABI_MAJOR 1
#define SF_CORE_ABI_MINOR 0

struct sf_core_abi {
    uint32_t abi_version;           /* (major << 16) | minor */
    uint32_t abi_size;              /* sizeof(struct sf_core_abi) */

    /* Firmware-side logging. */
    void (*log)(enum retro_log_level level, const char *fmt, ...);

    /* Cache maintenance (for cores that generate code or DMA). */
    void (*cache_flush)(void *addr, uint32_t len);
    void (*cache_invalidate)(void *addr, uint32_t len);
};

/* ------------------------------------------------------------------ */
/* Exports returned by the module entry                                */
/* ------------------------------------------------------------------ */

struct core_module_exports {
    void (*retro_init)(void);
    void (*retro_deinit)(void);
    unsigned (*retro_api_version)(void);
    void (*retro_get_system_info)(struct retro_system_info *info);
    void (*retro_get_system_av_info)(struct retro_system_av_info *info);
    void (*retro_set_environment)(retro_environment_t cb);
    void (*retro_set_video_refresh)(retro_video_refresh_t cb);
    void (*retro_set_audio_sample)(retro_audio_sample_t cb);
    void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t cb);
    void (*retro_set_input_poll)(retro_input_poll_t cb);
    void (*retro_set_input_state)(retro_input_state_t cb);
    bool (*retro_load_game)(const struct retro_game_info *game);
    void (*retro_unload_game)(void);
    unsigned (*retro_get_region)(void);
    void (*retro_run)(void);
    void (*retro_reset)(void);
};

/* Module entry: fill in the exports for this core. Returns &exports. */
typedef const struct core_module_exports *(*core_module_entry_t)(
        const struct sf_core_abi *abi);

/* ------------------------------------------------------------------ */
/* Loader API                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const struct core_module_exports *exports;
    uint32_t module_gp;             /* cached KSEG0 _gp of the module */
    uint32_t load_addr;
    uint32_t mem_size;
    char     core_id[SF_CORE_MODULE_ID_MAX];
    char     extensions[SF_CORE_MODULE_EXTS_MAX];
} sf_core_module;

/* Load <id>.bin from /mnt/sda1/cores/ into the reserved slot and call its
 * entry. Returns 0 on success; the module stays loaded until unload. */
int sf_core_module_load(sf_core_module *out, const char *core_id);

/* Unload (best effort): invalidate the module's code range. */
void sf_core_module_unload(sf_core_module *m);

/* $gp trampolines (module_trampolines.S). Call module functions ONLY through
 * these. call0/call1 are for the libretro API (0 or 1 pointer arg). */
void sf_module_call0(void *fn, uint32_t module_gp);
void sf_module_call1(void *fn, uint32_t module_gp, void *a0);

/* Core->host callback wrappers. The frontend registers these with
 * retro_set_*; they swap to the firmware $gp, call the real host callback,
 * and restore the module $gp. Each wrapper takes the real callback as its
 * first argument (placed at a fixed address by the frontend). */
void sf_wrap_video_refresh(void);
void sf_wrap_audio_sample(void);
void sf_wrap_audio_sample_batch(void);
void sf_wrap_input_poll(void);
void sf_wrap_input_state(void);
void sf_wrap_environment(void);

#endif /* SF2000_MODULE_LOADER_H */
