/*
 * retro_test_core.c -- a minimal self-contained libretro core.
 *
 * Renders an animated 256x224 RGB565 test pattern and emits a 440 Hz sine
 * tone, so the retro_shim pipeline can be proven on hardware before a real
 * emulator core is linked. The A button shifts the palette (input check).
 *
 * This file only defines the libretro core API (the retro_* symbols a
 * frontend calls). The harness lives in retro_main.c. When a real core is
 * statically linked (any BR2_PACKAGE_LIBRETRO_* -> -DHAVE_REAL_CORE), this
 * file compiles to nothing so its retro_* symbols don't collide with the
 * real core's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "libretro.h"

#ifndef HAVE_REAL_CORE

#define CORE_W  256
#define CORE_H  224

static retro_environment_t        env_cb;
static retro_video_refresh_t      video_cb;
static retro_audio_sample_t       audio_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t         input_poll_cb;
static retro_input_state_t        input_state_cb;

static uint16_t fb[CORE_W * CORE_H];
static unsigned frame_no;
static double   phase;    /* audio phase accumulator (radians) */

void retro_set_environment(retro_environment_t cb) { env_cb = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { audio_cb = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_init(void)
{
    enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
    if (env_cb)
        env_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);

    frame_no = 0;
    phase = 0.0;
    memset(fb, 0, sizeof(fb));
}

void retro_deinit(void) {}

void retro_get_system_info(struct retro_system_info *info)
{
    memset(info, 0, sizeof(*info));
    info->library_name    = "sf2000 test core";
    info->library_version = "0.1";
    info->valid_extensions = "";
    info->need_fullpath   = false;
    info->block_extract   = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    memset(info, 0, sizeof(*info));
    info->geometry.base_width   = CORE_W;
    info->geometry.base_height  = CORE_H;
    info->geometry.max_width    = CORE_W;
    info->geometry.max_height   = CORE_H;
    info->geometry.aspect_ratio = (float)CORE_W / (float)CORE_H;
    info->timing.fps            = 60.0;
    info->timing.sample_rate    = 44100.0;
}

bool retro_load_game(const struct retro_game_info *game)
{
    (void)game;
    return true;
}

void retro_unload_game(void) {}
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void retro_reset(void) { frame_no = 0; }

void retro_run(void)
{
    if (input_poll_cb)
        input_poll_cb();

    bool btn = input_state_cb &&
               input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A);

    uint32_t bar_x = (frame_no * 3) % CORE_W;
    for (unsigned y = 0; y < CORE_H; y++) {
        for (unsigned x = 0; x < CORE_W; x++) {
            uint16_t px;
            if (btn) {
                px = (uint16_t)((x * 31 / CORE_W) << 11 | (y * 63 / CORE_H) << 5 |
                                ((x + y) * 31 / (CORE_W + CORE_H)));
            } else {
                px = (uint16_t)(((x * 31 / CORE_W) << 11) |
                                ((y * 63 / CORE_H) << 5) |
                                (31 - (x * 31 / CORE_W)));
            }
            uint32_t dx = (x >= bar_x) ? x - bar_x : x + CORE_W - bar_x;
            if (dx < 24)
                px = 0xFFFF;
            fb[y * CORE_W + x] = px;
        }
    }

    if (video_cb)
        video_cb(fb, CORE_W, CORE_H, CORE_W);

    size_t frames = (size_t)(44100.0 / 60.0);
    static int16_t audio_buf[4096];
    for (size_t i = 0; i < frames; i++) {
        int16_t s = (int16_t)(sin(phase) * 12000.0);
        audio_buf[2 * i]     = s;
        audio_buf[2 * i + 1] = s;
        phase += 2.0 * 3.141592653589793 * 440.0 / 44100.0;
        if (phase > 2.0 * 3.141592653589793)
            phase -= 2.0 * 3.141592653589793;
    }
    if (audio_batch_cb)
        audio_batch_cb(audio_buf, frames);

    frame_no++;
}

#endif /* !HAVE_REAL_CORE */
