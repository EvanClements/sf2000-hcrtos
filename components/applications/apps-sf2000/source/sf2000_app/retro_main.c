/*
 * retro_main.c -- the libretro harness (main loop) shared by every core.
 *
 * Initializes the retro_shim frontend, registers its callbacks with the
 * linked-in core (the test core when built without FCEUmm, or FCEUmm when
 * BR2_PACKAGE_LIBRETRO_FCEUMM=y), loads a game, and runs the
 * retro_run() -> retro_shim_present() loop forever.
 *
 * Diagnostics follow the project convention (no accessible UART): an fsync'd
 * log at media/mmcblk0p2/retro_test.log plus charging-LED blink codes on
 * PINPAD_L00 (low = on):
 *   1 blink  -- starting
 *   2 blinks -- shim initialized (fb0 + audsink + input)
 *   3 blinks -- core init + ROM loaded
 *   solid on -- run loop alive
 *   fast blink forever -- a setup step failed; read the log's FAILED line
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>

#include "libretro.h"
#include "retro_shim.h"
#include "module_loader.h"

/* C++ ABI symbol normally supplied by crtbegin.o; the hcrtos app links with
 * raw ld (no crtbegin/crtend), so provide it here for C++ cores (Gambatte). */
void *__dso_handle;

#define LOG_PATH "media/mmcblk0p2/retro_test.log"

static FILE *g_log;

static void tlog(const char *msg)
{
    printf("[retro] %s\n", msg);
    if (g_log) {
        fprintf(g_log, "%s\n", msg);
        fflush(g_log);
        fsync(fileno(g_log));
    }
}

static void led_set(bool on)
{
    gpio_configure(PINPAD_L00, GPIO_DIR_OUTPUT);
    gpio_set_output(PINPAD_L00, !on);   /* low = on */
}

static void led_blink(int times, int on_ms, int off_ms)
{
    for (int i = 0; i < times; i++) {
        led_set(true);
        usleep(on_ms * 1000);
        led_set(false);
        usleep(off_ms * 1000);
    }
}

static void fail(const char *step, int err)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "FAILED at: %s (errno=%d)", step, err);
    tlog(buf);
    while (1) {
        led_blink(1, 100, 100);
    }
}

void retro_main_run(const char *rom_path)
{
    retro_shim_t *shim = NULL;
    char buf[256];

    led_set(false);
    g_log = fopen(LOG_PATH, "w");
    tlog("retro_main: starting");
    led_blink(1, 200, 200);

    snprintf(buf, sizeof(buf), "rom_path=%s", rom_path ? rom_path : "(null)");
    tlog(buf);

    if (retro_shim_init(&shim) != 0) {
        fail("retro_shim_init", errno);
    }
    tlog("shim initialized (fb0 + audsink + input)");
    led_blink(2, 200, 200);

    retro_shim_install(shim);

    retro_init();

    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.path = rom_path;   /* NULL is fine for the test core */

    if (!retro_load_game(&game)) {
        snprintf(buf, sizeof(buf), "retro_load_game failed (path=%s)",
                 rom_path ? rom_path : "(null)");
        tlog(buf);
        fail("retro_load_game", -1);
    }
    tlog("core init + ROM loaded");
    led_blink(3, 200, 200);

    tlog("entering run loop");
    led_set(true);   /* solid on: loop alive */

    while (1) {
        retro_run();               /* core -> video_refresh + audio_batch */
        retro_shim_present(shim);  /* blit + flip + vsync */
    }
}

/*
 * Module path: load <core_id>.bin from /mnt/sda1/cores/, register the
 * sf_wrap_* callbacks, and drive the core through the $gp trampolines.
 */
void retro_main_run_module(const char *core_id, const char *rom_path)
{
    retro_shim_t *shim = NULL;
    sf_core_module mod;
    char buf[256];
    unsigned long ok;

    led_set(false);
    g_log = fopen(LOG_PATH, "w");
    tlog("retro_main: starting (module)");
    led_blink(1, 200, 200);

    snprintf(buf, sizeof(buf), "core_id=%s rom_path=%s",
             core_id ? core_id : "(null)", rom_path ? rom_path : "(null)");
    tlog(buf);

    if (retro_shim_init(&shim) != 0) {
        fail("retro_shim_init", errno);
    }
    retro_shim_fill_host_callbacks();
    tlog("shim initialized + host callbacks registered");
    led_blink(2, 200, 200);

    if (sf_core_module_load(&mod, core_id) != 0) {
        fail("sf_core_module_load", errno);
    }
    snprintf(buf, sizeof(buf), "loaded core %s (exts %s)",
             mod.core_id, mod.extensions);
    tlog(buf);

    /* Register host callbacks: pass the sf_wrap_* trampolines, which swap
     * to the firmware $gp and call the real callback from sf_host_cb[]. */
    sf_module_call1((void *)mod.exports->retro_set_environment, mod.module_gp,
                    (void *)sf_wrap_environment);
    sf_module_call1((void *)mod.exports->retro_set_video_refresh, mod.module_gp,
                    (void *)sf_wrap_video_refresh);
    sf_module_call1((void *)mod.exports->retro_set_audio_sample, mod.module_gp,
                    (void *)sf_wrap_audio_sample);
    sf_module_call1((void *)mod.exports->retro_set_audio_sample_batch, mod.module_gp,
                    (void *)sf_wrap_audio_sample_batch);
    sf_module_call1((void *)mod.exports->retro_set_input_poll, mod.module_gp,
                    (void *)sf_wrap_input_poll);
    sf_module_call1((void *)mod.exports->retro_set_input_state, mod.module_gp,
                    (void *)sf_wrap_input_state);

    sf_module_call0((void *)mod.exports->retro_init, mod.module_gp);

    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.path = rom_path;

    ok = sf_module_call1((void *)mod.exports->retro_load_game, mod.module_gp, &game);
    if (!ok) {
        snprintf(buf, sizeof(buf), "retro_load_game failed (path=%s)",
                 rom_path ? rom_path : "(null)");
        tlog(buf);
        fail("retro_load_game", -1);
    }
    tlog("core init + ROM loaded");
    led_blink(3, 200, 200);

    tlog("entering run loop");
    led_set(true);

    while (1) {
        sf_module_call0((void *)mod.exports->retro_run, mod.module_gp);
        retro_shim_present(shim);
    }
}
