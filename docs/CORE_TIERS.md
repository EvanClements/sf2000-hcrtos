# Libretro core tiers for the SF2000

Curated from https://docs.libretro.com/guides/core-list/ against the SF2000's
constraints: **HC15xx MIPS32r1 (buggy r2 subset: no seb/seh/wsbh/rdhwr/rotr),
soft-float, ~198–918 MHz, 128 MB RAM, 320×240 RGB565 + GE blitter, single
speaker, no dynamic linker (FreeRTOS + POSIX shim).**

Performance column is an estimate (soft-float MIPS32r1), not measured.

## Core dispatch architecture (prerequisite for multi-core)

Every libretro core exports the same symbols (`retro_init`, `retro_run`, …),
so more than one static core collides at link time. Three stages:

1. **Build-time selection (now)** — one core per build via
   `BR2_PACKAGE_LIBRETRO_<CORE>`; the test core's symbols are `#ifndef HAVE_FCEUMM`
   guarded. Proven with FCEUmm.
2. **Module loader (next milestone)** — build each core as a relocatable
   object/module on the SD card; a loader maps it and exposes the `retro_*`
   entry points as function pointers. Prior art: UniFrog's
   `docs/external-core-loading.md` / `docs/memory-layout.md`.
3. **Launcher + dispatch** — scan `ROMs/<system>/` by extension, pick the core
   module, `retro_load_game()`, run.

## Tier 0 — already proven (stock cores, now static-linkable)

| Core | System | ES-DE folder |
|---|---|---|
| FCEUmm | NES/Famicom | `nes`, `fds` |
| Snes9x 2005 | SNES | `snes` |
| gpSP | GBA | `gba` |
| PicoDrive | MD/Genesis, SMS, Sega CD, 32X | `megadrive`, `mastersystem`, `segacd`, `sega32x` |
| FB Alpha 2012 | Arcade (CPS1/2/3, Neo Geo, …) | `arcade`, `neogeo`, `cps1`, `cps2` |

## Tier 1 — do next (high value, high confidence)

| Core | System | Notes |
|---|---|---|
| Gambatte | GB / GBC | Top pick: tiny, integer, accurate; stock firmware even had GB link strings |
| Genesis Plus GX | MD, SMS, **Game Gear**, SG-1000 | Adds GG; more accurate MD than PicoDrive |
| FB Neo | Arcade | Modern successor to FB Alpha 2012; more drivers + active |
| MAME 2000 | Old arcade (0.37b5) | Light; covers pre-CPS era games FBA lacks |

## Tier 2 — light consoles & handhelds (high confidence)

| Core | System | Notes |
|---|---|---|
| Beetle PCE FAST | PC Engine / TG-16 | Light; big library; `pcengine` |
| Beetle SuperGrafx | SuperGrafx | `supergrafx` |
| Beetle Cygne | WonderSwan / Color | `wonderswan` |
| Beetle NeoPop | Neo Geo Pocket / Color | `ngp` |
| Handy / Beetle Lynx | Atari Lynx | `lynx` |
| vecx | Vectrex | `vectrex` |
| Stella (2014) | Atari 2600 | `atari2600` |
| ProSystem | Atari 7800 | `atari7800` |
| a5200 | Atari 5200 | `atari5200` |
| O2EM | Odyssey2 / VideoPac | `odyssey2` |
| FreeChaF | Fairchild Channel F | `channelf` |
| FreeIntv | Intellivision | `intellivision` |
| Gearcoleco | ColecoVision | `colecovision` |
| SMS Plus GX | SMS / GG | lighter alt to Genesis Plus GX |
| PokeMini | Pokémon Mini | `pokemini` |
| Potator | Watara Supervision | `supervision` |
| Beetle VB | Virtual Boy | `virtualboy` |
| GW | Game & Watch | `gameandwatch` |
| SameBoy / Gearboy / TGB Dual | GB / GBC alts | SameBoy accurate (heavier), Gearboy light, TGB Dual has link cable |

## Tier 3 — 8-bit computers (medium confidence; UI/keyboard work)

| Core | System | Notes |
|---|---|---|
| fMSX | MSX / MSX2 | light; `msx` |
| Caprice32 / CrocoDS | Amstrad CPC | `cpc` |
| Fuse | ZX Spectrum | `zxspectrum` |
| EightyOne | ZX81 | `zx81` |
| VICE x64 | Commodore 64 | use `x64` (not `x64sc` — lighter) |
| Frodo | C64 | light alt |
| Atari800 | Atari 8-bit | `atari8bit` |
| Theodore | Thomson MO/TO | `thomson` |
| EmuSCV / CoolbarEmu | Super Cassette Vision / CreatiVision | niche |
| Galaksija | Galaksija | niche |

## Tier 4 — game engines / ports / fantasy consoles (high value, no "ROM" needed)

| Core | Game / Platform | Notes |
|---|---|---|
| NXEngine | Cave Story | **320×240 native** — perfect panel match; C++, supply freeware data |
| 2048 | 2048 | trivial sanity-check core |
| Retro8 | PICO-8 (subset) | partial compat; simple carts only on soft-float |
| TIC-80 | TIC-80 fantasy console | open-source Lua console; better "PICO-8-like" than Retro8 |
| PrBoom / boom 3 | Doom | light-ish; needs WAD |
| TyrQuake | Quake 1 | needs PAK |
| Mr.Boom | Bomberman clone | trivial |
| Dinothawr | puzzle game | trivial |
| ChaiLove | 2D Lua framework | |
| Lutro | LÖVE subset | |
| EasyRPG | RPG Maker 2000/2003 | |
| ScummVM | point-and-click (SCUMM) | C++; keyboard-heavy games |
| REminiscence | Flashback | |
| Cannonball | OutRun | |
| XRick | Rick Dangerous | |
| ECWolf | Wolfenstein 3D | |
| Jump 'n Bump | | |
| Super Bros War | Mario fangame | |
| LowRes NX / WASM-4 | fantasy consoles | |

## Tier 5 — stretch goals (borderline performance, C++/dynarec)

| Core | System | Verdict |
|---|---|---|
| PCSX ReARMed | PS1 | MIPS dynarec path exists (ran on GCW Zero MIPS32r2); our r1+soft-float is a downgrade — 2D titles may work |
| mGBA | GBA | more accurate than gpSP, heavier |
| Nestopia | NES | more accurate than FCEUmm, heavier |
| Snes9x 2010 | SNES | heavier than 2005 |
| Mesen-S | SNES | very accurate, likely too slow |
| NeoCD | Neo Geo CD | |
| DOSBox / DOSBox-SVN | DOS | x86 dynarec on MIPS = very slow; experimental only |
| VirtualXT | PC/XT | cycle-accurate 8088; maybe, low value |
| PUAE | Amiga | C++, borderline |
| Hatari | Atari ST | C++, borderline |
| VICE x64sc | C64 (accurate) | heavy |
| blueMSX | MSX | heavier than fMSX |

## Bonus — music

| Core | Formats | Notes |
|---|---|---|
| Game Music Emu | NSF, SPC, GBS, VGM, … | chiptune player, light |

## Excluded (impossible / out of scope on this SoC)

N64 (Mupen64Plus-Next, ParaLLEl N64), PS2 (LRPS2), PSP (PPSSPP), Dreamcast
(Flycast, Redream), Saturn (YabaSanshiro, Yabause, Beetle Saturn), GameCube/Wii
(Dolphin), 3DS (Citra, Panda3DS), PS3 (RPCS3), Vita (Vita3K), Switch, Xbox
(xemu), Xbox 360 (Xenia Edge), 3DO (4DO, Opera), Jaguar (Virtual Jaguar), CD-i
(SAME CDI), PC-FX (Beetle PC-FX), Sega Model 3 (Supermodel), Macintosh
(Minivmac), X68000 (PX68k), PC-98 (Neko Project II), PCem, QEMU, linuxloader.
Also excluded as non-games: FFmpeg, Radio, Pocket CDG, ROM Cleaner, RemoteJoy,
SquirrelJME, Play!.
