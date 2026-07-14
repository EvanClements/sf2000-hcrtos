# CLAUDE.md — sf2000-hcrtos

Minimal buildable hcrtos SDK tree for the DataFrog SF2000 handheld
(HiChip HC15xx, MIPS32r1, monolithic FreeRTOS image). Goal: a clean
custom firmware that can host libretro cores. Deep technical state
lives in `docs/PLATFORM_NOTES.md` — read its **Current state** section
before touching platform code.

## Build

- `./buildSf.sh` inside the Ubuntu 18.04 devcontainer (`.devcontainer/`);
  produces `bisrv.asd` (the flashable firmware). CI runs the same via
  GitHub Actions.
- No cross-toolchain in most sandboxes: syntax-check app code with
  `gcc -fsyntax-only -Wall -D__HCRTOS__` + `-I components/kernel/source/include/uapi`
  + `-I components/kernel/source/include` + a stub include dir providing
  `generated/br2_autoconf.h` (`CONFIG_SOC_HC15XX`,
  `CONFIG_INLINE_POLL_NFILE_DESCRIPTORS 5`) and a minimal
  `freertos/FreeRTOS.h`.

## Hardware-test workflow

- Diagnostics live in `components/applications/apps-sf2000/source/sf2000_app/`
  (`fb0_test.c`, `avinput_test.c`, `vidsink_test.c`), selected by the
  `#define RUN_*_TEST` block at the top of `main_sf2000.c` (exactly one
  = 1; all 0 restores stock boot video).
- No **accessible** UART today, so tests report via: on-screen/audible
  behavior, charging-LED blink codes (`PINPAD_L00`, low = on), and an
  fsync'd log at `media/mmcblk0p2/<test>.log` on the SD card. (A real
  UART1 TX is configured on `PINPAD_R08` and likely live at runtime, but
  hasn't been physically tapped — see the UART lead in PLATFORM_NOTES; if
  confirmed it replaces this loop.)
- The human flashes `bisrv.asd`, runs the test, and reports what they
  saw/heard plus the log. Design one variable per flash cycle, make
  every subsystem's failure non-fatal, and put a decision tree for the
  log's possible outcomes in `docs/PLATFORM_NOTES.md` first.

## Key paths

- `components/kernel/source/include/uapi/hcuapi/` — ioctl contracts
- `components/kernel/source/drivers/` — open-source kernel drivers
  (fb: `video/hc16xx_fb.c`; saradc; mmz; input)
- `components/prebuilts/sysroot/usr/lib/` — closed vendor blobs
  (recon via `nm --undefined-only` + `strings`; names scrambled,
  imports/strings readable)
- `board/hc15xx/common/dts/sf2000_min.dts` — board DTS
- `configs/sf2000_min_defconfig` — kernel/app config

## Conventions (top gotchas — full registry in PLATFORM_NOTES.md)

1. Always pass an explicit 3rd argument to `ioctl()`, even for `_IO()`
   commands, and zero `errno` before calls you log.
2. Cache coherency is manual: `cache_flush()`/`cache_invalidate()`
   (`cpu_func.h`) after CPU writes, before hardware reads. The
   `MMZ_FLUSH_CACHE` ioctl is not implemented.
3. Monolithic image: app code may call kernel/blob-exported functions
   directly — but verify the symbol is actually exported (`nm`) first.
4. vidsink/viddec are a parked dead end; video goes through fb0.

## Docs

- `docs/PLATFORM_NOTES.md` — technical memory; update per
  `.claude/skills/project-docs/SKILL.md` after every hardware round.
