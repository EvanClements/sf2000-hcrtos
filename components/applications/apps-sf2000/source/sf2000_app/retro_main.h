#ifndef SF2000_RETRO_MAIN_H
#define SF2000_RETRO_MAIN_H

/* Run the linked-in libretro core through retro_shim. rom_path may be
 * NULL for the self-contained test core; a real core needs a ROM path. */
void retro_main_run(const char *rom_path);

/* Load <core_id>.bin from /mnt/sda1/cores/ and run it through retro_shim. */
void retro_main_run_module(const char *core_id, const char *rom_path);

#endif /* SF2000_RETRO_MAIN_H */
