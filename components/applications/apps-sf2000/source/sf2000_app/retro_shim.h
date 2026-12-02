/*
 * retro_shim.h -- libretro frontend shim for the SF2000 (hcrtos).
 *
 * Bridges a libretro core's callbacks to the SF2000's proven hardware
 * paths (see docs/PLATFORM_NOTES.md):
 *
 *   video  : core framebuffer -> /dev/fb0 (320x240 RGB565, double-buffered,
 *            vsync-paced) -- CPU or hcge stretch-blit
 *   audio  : core S16 samples  -> /dev/audsink (S16LE stereo, poll backpressure)
 *   input  : sf2000_input module (shift-register scan) -> RETRO_DEVICE_ID_JOYPAD_*
 *
 * Single frontend instance (static singleton): the libretro callbacks have
 * fixed signatures with no user-data pointer, so the shim state is a file
 * global in retro_shim.c.
 *
 * Typical main loop:
 *
 *   retro_shim_t *shim;
 *   retro_shim_init(&shim);
 *   retro_shim_install(shim);                 // registers our callbacks w/ core
 *
 *   retro_init();
 *   if (!retro_load_game(rom_path)) { ... }
 *
 *   while (running) {
 *       retro_run();          // core calls video_refresh + audio_batch here
 *       retro_shim_present(shim);   // blit + flip + vsync
 *   }
 *
 *   retro_unload_game();
 *   retro_deinit();
 *   retro_shim_deinit(shim);
 *
 * Dependencies:
 *   - libretro.h (vendored from libretro-common; single public header)
 *   - hcuapi/{fb,dis,audsink}.h, hcge/ge_api.h, cpu_func.h, sf2000_input.h
 */
#ifndef SF2000_RETRO_SHIM_H
#define SF2000_RETRO_SHIM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "libretro.h"

typedef struct retro_shim retro_shim_t;

/* Open /dev/fb0 (320x240 RGB565, double-buffered), mmap it, open /dev/dis
 * and set 1:1 scale, and start the input poll thread. Audio is initialized
 * lazily on the first audio callback (needs the core's sample rate).
 * Returns 0 on success, <0 on failure. */
int  retro_shim_init(retro_shim_t **out);

/* Tear down audio, unmap/close fb0, stop the input thread. */
void retro_shim_deinit(retro_shim_t *s);

/* Register this shim's callbacks with the core (retro_set_environment,
 * retro_set_video_refresh, retro_set_audio_sample, retro_set_audio_sample_batch,
 * retro_set_input_poll, retro_set_input_state). */
void retro_shim_install(retro_shim_t *s);

/* Fill sf_host_cb[] (module_loader.h) with this shim's callbacks so a
 * loaded core module can call them through the sf_wrap_* trampolines. */
void retro_shim_fill_host_callbacks(void);

/* Present the last frame the core rendered: blit/scale into the fb0 back
 * buffer, cache-flush, FBIOPAN_DISPLAY, FBIO_WAITFORVSYNC. Audio is pushed
 * to /dev/audsink directly from the audio callbacks (same thread as the
 * core), so present() only handles video. */
void retro_shim_present(retro_shim_t *s);

/* Block until the next vertical blank. Useful when the core must run
 * slower than the panel (video pacing decisions live in the app). */
void retro_shim_wait_vsync(retro_shim_t *s);

/* True once the core has produced at least one frame. */
bool retro_shim_frame_ready(const retro_shim_t *s);

/* Current core geometry (as reported via SET_GEOMETRY / SET_SYSTEM_AV_INFO). */
void retro_shim_get_geometry(const retro_shim_t *s, unsigned *w, unsigned *h,
                             float *fps, unsigned *sample_rate);

#endif /* SF2000_RETRO_SHIM_H */
