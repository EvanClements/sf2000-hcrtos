/*
 * core_module_entry.c -- per-module glue: exports table, heap, C++ support.
 *
 * Linked into every core module. Provides:
 *   - core_module_entry(): run the module's global constructors, fill the
 *     libretro exports table from the linked core's retro_* symbols.
 *   - _sbrk(): newlib heap backed by the module's reserved .heap section.
 *   - __dso_handle: C++ ABI symbol (hcrtos links raw ld, no crtbegin.o).
 */
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#include "module_loader.h"

/* ------------------------------------------------------------------ */
/* C++ global constructors (.ctors)                                    */
/* ------------------------------------------------------------------ */

extern unsigned long __CTOR_LIST__[];

static void run_ctors(void)
{
    unsigned long nptrs = __CTOR_LIST__[0];
    unsigned int i;

    if (nptrs == (unsigned long)-1) {
        for (nptrs = 0; __CTOR_LIST__[nptrs + 1] != 0; nptrs++)
            ;
    }
    /* Entries 1 and 2 are the list terminator and the frame dummies. */
    for (i = nptrs; i >= 1; i--) {
        if (i == 2 || i == 1)
            continue;
        ((void (*)(void))__CTOR_LIST__[i])();
    }
}

void *__dso_handle;

/* ------------------------------------------------------------------ */
/* Libretro exports                                                    */
/* ------------------------------------------------------------------ */

static const struct core_module_exports exports = {
    .retro_init                = retro_init,
    .retro_deinit              = retro_deinit,
    .retro_api_version         = retro_api_version,
    .retro_get_system_info     = retro_get_system_info,
    .retro_get_system_av_info  = retro_get_system_av_info,
    .retro_set_environment     = retro_set_environment,
    .retro_set_video_refresh   = retro_set_video_refresh,
    .retro_set_audio_sample    = retro_set_audio_sample,
    .retro_set_audio_sample_batch = retro_set_audio_sample_batch,
    .retro_set_input_poll      = retro_set_input_poll,
    .retro_set_input_state     = retro_set_input_state,
    .retro_load_game           = retro_load_game,
    .retro_unload_game         = retro_unload_game,
    .retro_get_region          = retro_get_region,
    .retro_run                 = retro_run,
    .retro_reset               = retro_reset,
};

void core_module_set_abi(const struct sf_core_abi *abi);

const struct core_module_exports *core_module_entry(const struct sf_core_abi *abi)
{
    core_module_set_abi(abi);
    run_ctors();
    return &exports;
}
