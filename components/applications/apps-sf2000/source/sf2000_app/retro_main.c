/*
 * retro_main.c -- the libretro harness (main loop) shared by every core.
 *
 * Initializes the retro_shim frontend, registers its callbacks with the
 * linked-in core (the test core when built without FCEUmm, or FCEUmm when
 * BR2_PACKAGE_LIBRETRO_FCEUMM=y), loads a game, and runs the
 * retro_run() -> retro_shim_present() loop forever.
 */
#include <stdio.h>
#include <string.h>

#include "libretro.h"
#include "retro_shim.h"

void retro_main_run(const char *rom_path)
{
    retro_shim_t *shim = NULL;

    printf("[retro] init shim\n");
    if (retro_shim_init(&shim) != 0) {
        printf("[retro] retro_shim_init failed\n");
        return;
    }

    retro_shim_install(shim);

    retro_init();

    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.path = rom_path;   /* NULL is fine for the test core */

    if (!retro_load_game(&game)) {
        printf("[retro] retro_load_game failed (path=%s)\n",
               rom_path ? rom_path : "(null)");
        retro_shim_deinit(shim);
        return;
    }

    printf("[retro] running (rom=%s)\n", rom_path ? rom_path : "(test pattern)");

    while (1) {
        retro_run();               /* core -> video_refresh + audio_batch */
        retro_shim_present(shim);  /* blit + flip + vsync */
    }
}
