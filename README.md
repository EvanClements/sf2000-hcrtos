# sf2000-hcrtos

[![build](https://github.com/EvanClements/sf2000-hcrtos/actions/workflows/build.yml/badge.svg)](https://github.com/EvanClements/sf2000-hcrtos/actions/workflows/build.yml)

A minimal, buildable source tree for building a **clean custom firmware**
for the DataFrog SF2000 handheld — one that can host libretro cores
natively, rather than patching the stock firmware (the community
"multicore" approach). Trimmed down from the full
[hcrtos](https://git.maschath.de/ignatz/hcrtos) SDK (**AmphibiOS**) to only
the files actually needed to build the `sf2000_min` target.

## Project status

The SF2000 has no UART, so every platform capability below was verified by
flashing a diagnostic image and reading back an SD-card log
(`docs/PLATFORM_NOTES.md` has the full technical record):

| Subsystem | Status | Path |
|---|---|---|
| Video out | ✅ working | `/dev/fb0`, 320×240 RGB565, double-buffered, vsync-paced, steady 49 fps |
| Audio out | ✅ working | `/dev/audsink`, S16LE stereo 44.1 kHz push with `poll(POLLOUT)` backpressure |
| Input | ✅ working | 12-button parallel-load shift register, bit-banged on `PINPAD_L23`/`PINPAD_L24` |

All three subsystems a libretro frontend needs — framebuffer video, PCM
audio, and buttons — are confirmed on hardware. The remaining work is
integration (wiring a core's `retro_run()` to these paths) and the panel
refresh-rate question noted below, not further hardware discovery.

## Hardware notes

Findings from the diagnostic rounds. `docs/PLATFORM_NOTES.md` carries the
exact ioctl sequences, register fields, and evidence class for each.

- **SoC / image**: HiChip HC15xx (B210), MIPS32r1. The firmware is a
  single monolithic FreeRTOS image — app and kernel share one address
  space, so app code can call kernel/blob functions directly (verify the
  symbol is exported first). Cache coherency is manual: `cache_flush()` /
  `cache_invalidate()` after CPU writes, before hardware reads.
- **Panel**: ST7789V2, native 320×240 RGB565. Real refresh measured at
  **≈49 Hz** (vsync-locked flip loop, 49.0–49.2 fps), not 60 Hz — a core
  targeting 60 fps needs a pacing decision (drive the panel faster via
  `DIS_SET_LCD_PARAM`/DTS timing, free-run + triple buffer, or drop frames).
- **Video**: `/dev/fb0`, RGB565 selected by `green.length == 6`. Double
  buffering via `yres_virtual = 2*yres` + `FBIOPAN_DISPLAY`;
  `FBIO_WAITFORVSYNC` genuinely blocks and paces the loop.
- **Audio**: `/dev/audsink` PCM push, S16LE stereo 44.1 kHz,
  `AVSYNC_TYPE_FREERUN`, `poll(POLLOUT)` for backpressure. The unit has a
  single speaker; `AUDSINK_IOCTL_SETDUPLICATE(MONO)` downmixes in the
  driver so panned audio isn't lost. (`AUDSINK_IOCTL_SET_VOLUME` returns
  EFAULT in both call forms — unresolved; default volume is audible and
  the hardware volume wheel works.)
- **Buttons**: a 12-bit 74HC165-style parallel-load shift register, not
  wired GPIOs (a passive GPIO scan sees nothing). Read by bit-banging two
  pads — `PINPAD_L23` = parallel-load then serial-out, `PINPAD_L24` =
  clock — active-low. Bit → button: `0 R, 1 Y, 2 X, 3 L, 4 A, 5 B,
  6 SELECT, 7 START, 8 UP, 9 DOWN, 10 LEFT, 11 RIGHT`.
- **Thumbstick**: digital, ganged to the direction bits (8–11), diagonals
  included. Not analog, no separate shifter — indistinguishable from the
  d-pad in software.
- **Volume wheel**: analog, attenuates speaker output directly; works with
  no code.
- **No UART**: diagnostics report via on-screen/audible behavior, charging-
  LED blink codes (`PINPAD_L00`, low = on), and an fsync'd log on the SD
  card. Test images live in `apps-sf2000/source/sf2000_app/` and are picked
  by the `#define RUN_*_TEST` block in `main_sf2000.c` (all zero = stock
  boot).

## What this is

hcrtos is a large, multi-board vendor SDK (HC15xx/HC16xx MIPS32r1 SoCs) built
on a Buildroot-style Kconfig/Makefile system. Most of the tree — other boards,
other applications, alternate configs — is irrelevant to the SF2000. This repo
contains only what's needed for `sf2000_min_bl_defconfig` +
`sf2000_min_defconfig`.

The file list wasn't guessed: it was derived by running a full clean build of
`buildSf.sh` under `strace -f -e trace=file,process`, reconstructing per-process
working directories (to resolve relative-path opens through Kconfig/Make's
fork/exec chains), and keeping every file that was actually read or executed,
cross-referenced against the upstream repo's tracked files. A rebuild of this
trimmed tree reproduces a byte-identical `bisrv.asd`/`sf2000.bin`/`sf2000.out`/
`hcboot.bin` to the full hcrtos checkout, provided it's built at the same
absolute path (the firmware embeds `__FILE__`-style compile-time paths, so a
differently-named checkout directory changes those embedded strings — same
content, different bytes).

## Changes on top of upstream

- **`components/applications/apps-sf2000/source/sf2000_app/`**: hardware
  diagnostics added alongside the stock app — `fb0_test.c` (framebuffer
  video), `avinput_test.c` (audio + shift-register button input),
  `vidsink_test.c` (parked). Selected via the `#define RUN_*_TEST` block
  at the top of `main_sf2000.c`; all zeros restores stock boot behavior.
  The working button input is pure app-side GPIO bit-banging — no kernel
  or DTS change required.
- **`components/kernel/source/drivers/saradc/hc_15xx_query_adc.c`**,
  **`board/hc15xx/common/dts/sf2000_min.dts`**,
  **`configs/sf2000_min_defconfig`**: a SAR-ADC query driver
  (`/dev/queryadc0`, `CONFIG_SAR_ADC` + `CONFIG_POLL_ADC`) from an earlier
  input hypothesis — superseded by the shift-register finding above. Left
  in-tree but inert (nothing opens the device); retained in case the ADC
  is later useful for what it actually senses (battery level is the likely
  candidate, unverified).
- **`components/dtc/dtc.mk`**: added `-Wno-discarded-qualifiers -Wno-error` to
  the host `dtc` build flags. Modern glibc's `memchr`/`strrchr`/`basename`
  prototypes trigger `-Wdiscarded-qualifiers`, which dtc's Makefile promotes to
  `-Werror`, so the host `dtc` tool fails to build on current GCC/glibc
  without this.

Everything else is unmodified upstream source.

## Documentation

- **`docs/PLATFORM_NOTES.md`** — the project's technical memory: current
  state and next-test decision tree, confirmed hardware facts, proven
  call-sequence recipes (fb0 video, audsink audio), dead ends with
  reopen conditions, and open questions. Read this before touching
  platform code.
- **`CLAUDE.md`** — first-minute orientation (build, test workflow, key
  paths, top gotchas), aimed at coding agents but useful to humans too.
- **`.claude/skills/project-docs/SKILL.md`** — the maintenance contract
  that keeps the two files above fact-first and within size budget.

## Building in a container (recommended)

The native dependency list below is a real source of friction: upstream's
`install-dependencies.sh` is apt-based and assumes an old Ubuntu host with
Python 2 still packaged, and building on a modern host (tried: Arch/CachyOS)
hits breakage that doesn't exist on the OS generation this SDK actually
targets — the host `dtc` build fails under newer glibc's const-correct
`memchr`/`strrchr`/`basename` prototypes, and there's no clean modern
equivalent of the `fdt` Python package on distros that dropped Python 2.

`.devcontainer/` pins an Ubuntu 18.04 image (matching the toolchain's own
`...Ubuntu-18.04.5...` naming) with all dependencies and the toolchain
preinstalled, so `install-dependencies.sh` and the toolchain download never
need to be run by hand, and none of the above breakage occurs in the first
place.

**VS Code**: open the repo, "Reopen in Container" when prompted (or run the
*Dev Containers: Reopen in Container* command). The `postCreateCommand` prints
the toolchain version once the container's ready as a sanity check.

**Plain Docker**, without VS Code:

```sh
docker build -t sf2000-hcrtos-dev .devcontainer
docker run --rm -it -v "$PWD":/workspace -w /workspace sf2000-hcrtos-dev bash
# inside the container:
./buildSf.sh
```

The toolchain is downloaded during `docker build`, not baked into a pushed
image — if you build and push your own image to a registry, keep it that way
rather than redistributing the toolchain tarball itself.

## Prerequisites (native / non-container build)

- MIPS32 MTI bare-metal GCC toolchain (Codescape GNU Tools Package
  2019.09-03-2), extracted to `/opt/mips32-mti-elf/2019.09-03-2/`.
- Host build tools: gcc, flex, bison, gperf, make, python3 (with the `fdt`
  package — see below), swig, dos2unix, ninja, gdb, re2c, ctags, lzip, tree,
  pkgconf, cmake, automake, lzop, doxygen, graphviz, libssl, genromfs, lzma,
  mtools, mtd-utils, rsync, rar.
  - On Arch/CachyOS these come from pacman except `genromfs`, `rar`, and
    `python-fdt`, which are AUR packages (`paru -S genromfs rar python-fdt`).
    Note: as of this writing the `python-fdt` AUR PKGBUILD is broken (wrong
    extracted-directory name and a stale upstream tarball checksum) — you may
    need to build it manually with `makepkg` after patching those two lines.
  - On Debian/Ubuntu, `install-dependencies.sh` in the upstream hcrtos repo
    covers this via `apt`.
- Network access (the build downloads `dtc`, `zlib`, and `opencore-amr` source
  tarballs on first run if not already cached in `dl/`).

## Building

```sh
export PATH=/opt/mips32-mti-elf/2019.09-03-2/bin:$PATH
./buildSf.sh
```

This runs, in order:

```sh
make O=bl sf2000_min_bl_defconfig   # bootloader config
make O=bl all                       # builds hcboot.bin
make sf2000_min_defconfig           # main firmware config
make all                            # builds sf2000.bin/sf2000.uImage
gcc -o crc crc.c && ./crc output/images/sf2000.bin output/images/bisrv.asd
cp output/images/bisrv.asd .
```

The final artifact, **`bisrv.asd`**, is the exact filename the stock SF2000
bootloader expects on the SD card.

To rebuild from scratch, remove the generated `bl/` and `output/` directories
(both gitignored) and rerun `buildSf.sh`.

## Credits

Upstream SDK and AmphibiOS project by Ignatz, Osaka, and xTxNinjaZx (Kev) —
see [git.maschath.de/ignatz/hcrtos](https://git.maschath.de/ignatz/hcrtos).
