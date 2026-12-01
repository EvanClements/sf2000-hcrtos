/*
 * retro_test_core.c -- a minimal self-contained libretro core + test harness.
 *
 * Purpose: prove the retro_shim.c pipeline end-to-end on hardware without
 * pulling in a real (large) emulator core yet. The "core" renders an animated
 * 256x224 RGB565 test pattern (exercises the 256x224 -> 320x240 stretch path)
 * and emits a 440 Hz sine tone (exercises the audsink path). Buttons are read
 * through the shim's input_state so a button visibly changes the pattern.
 *
 * It implements the libretro core API (the retro_* symbols a frontend calls)
 * and also hosts retro_test_run(), the main loop, so the whole thing is one
 * file dropped into sf2000_app/ (auto-globbed by sf2000.rtos.mk).
 *
 * Select it from main_sf2000.c with  #define RUN_RETRO_TEST 1.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "libretro.h"
#include "retro_shim.h"

#define CORE_W  256
#define CORE_H  224

/* ------------------------------------------------------------------ */
/* Core state                                                         */
/* ------------------------------------------------------------------ */

static retro_environment_t        env_cb;
static retro_video_refresh_t      video_cb;
static retro_audio_sample_t       audio_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t         input_poll_cb;
static retro_input_state_t        input_state_cb;

static uint16_t fb[CORE_W * CORE_H];
static unsigned frame_no;
static double   phase;    /* audio phase accumulator (radians) */

/* ------------------------------------------------------------------ */
/* libretro core API                                                  */
/* ------------------------------------------------------------------ */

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
    /* Accept RGB565; the shim also handles 0RGB1555/XRGB8888 if the core
     * insists, but RGB565 is the fb0-native format. */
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
    info->valid_extensions = "";   /* not content-driven */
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

    /* A pressed button shifts the palette so input is visibly wired. */
    bool btn = input_state_cb &&
               input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A);

    /* Animated test pattern: moving white bar over a hue-shifting field. */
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
                px = 0xFFFF;   /* white bar */
            fb[y * CORE_W + x] = px;
        }
    }

    if (video_cb)
        video_cb(fb, CORE_W, CORE_H, CORE_W);   /* pitch in pixels */

    /* 440 Hz sine, mono duplicated to stereo, one frame's worth. */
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

/* ------------------------------------------------------------------ */
/* Test harness (called from main_sf2000.c when RUN_RETRO_TEST is 1)  */
/* ------------------------------------------------------------------ */

void retro_test_run(void)
{
    retro_shim_t *shim = NULL;

    printf("[retro_test] init shim\n");
    if (retro_shim_init(&shim) != 0) {
        printf("[retro_test] retro_shim_init failed\n");
        return;
    }

    retro_shim_install(shim);

    retro_init();

    if (!retro_load_game(NULL)) {
        printf("[retro_test] retro_load_game failed\n");
        retro_shim_deinit(shim);
        return;
    }

    printf("[retro_test] running (A button shifts palette)\n");

    while (1) {
        retro_run();               /* core -> video_refresh + audio_batch */
        retro_shim_present(shim);  /* blit + flip + vsync */
    }
}
