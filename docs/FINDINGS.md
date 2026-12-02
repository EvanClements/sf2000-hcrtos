# SF2000 Firmware Findings

Analysis of the Data Frog **SF2000** handheld game console firmware, from two files:

| File | Size | Role |
|---|---|---|
| `SF2000_XMC_XM25QH40B_4mbit_bugfix.bin` | 524,288 B (512 KiB / 4 Mbit) | Internal SPI NOR flash dump (bootloader + config databases) |
| `bisrv.asd` | 12,624,628 B (~12 MB) | Main firmware ("BIOS") — menu system + emulator cores, loaded from SD card |

---

## 1. SPI NOR dump — `SF2000_XMC_XM25QH40B_4mbit_bugfix.bin`

### 1.1 Identification
- 512 KiB exactly = 4 Mbit, matching the **XM25QH40B** (XMC 4-Mbit SPI NOR flash).
- Real content ends at `0x4A15F`; `0x4A160`–`0x7FFFF` is `0xFF` (erased flash).
- `file` reports plain "data" (no standard container).

### 1.2 Endianness
- **Machine code/data: little-endian.**
- **Section headers: big-endian numeric fields.**

Evidence (disassembly of the first-stage copy loop at `0x808`):

```
0x0808  lui  t0, 0xafc0      ; 0xAFC00000 (SPI flash, KSEG1)
0x080c  ori  t0, t0, 0x5c00   ; 0xAFC05C00 (src = flash offset 0x5C00)
0x0810  lui  t2, 0xa100       ; 0xA1000000 (SDRAM, KSEG1)
0x0814  lui  t1, 0x0003
0x0818  ori  t1, t1, 0x9c00   ; 0x39C00
0x081c  addu t1, t0, t1       ; end = src + 0x39C00 (236,544 B)
0x0820  lw   t3, 0(t0)
0x0824  sw   t3, 0(t2)
0x0828  addiu t0, t0, 4
0x082c  addiu t2, t2, 4
0x0830  bne  t0, t1, -5       ; copy loop
0x084c  lui  t0, 0xa100
0x0850  jr   t0               ; jump to second stage in RAM
```

### 1.3 Architecture
- **MIPS (MIPS32), little-endian** (`mipsel`).
- **SoC: Hichip H1512** — strings `"H1512--0.1.0"`, `"h1512_gpio_pinmux_sel"`, `"HICHIP"`, `"Hichip Bootloader. %s ver.%s"`.
- Bootloader project string `"ICGPAD"`, version `"1.0.2"`, compiled **Jan 15 2022 10:41:59**.

### 1.4 Memory map (from bootloader code)
| Address | Meaning |
|---|---|
| `0xAFC00000` (KSEG1) | SPI flash mapping (first stage runs in place) |
| `0xA1000000` (KSEG1) | SDRAM, phys `0x01000000` — second-stage destination |
| `0xB8800000` | Peripheral register block (e.g. `0xB8800004` status polled before jump) |
| `0x0F001000–0x0F001110` | GPIO / pinmux registers |
| `0x0F03E02C–0x0F03E04C` | Peripheral config (DRAM/clocks) |

### 1.5 Layout
| Offset | Size | Content |
|---|---|---|
| `0x000000` | `0x5C00` (23 KB) | **"bootloader"** — 1st stage, ver `H1512--0.1.0`, `2015-09-24` |
| `0x005C00` | `0x39C00` copied | **2nd stage / main bootloader** — USB / SD / flash drivers |
| `0x02FE00` | `0x200` (512 B) | **"HDCPKey"** — 286 B HDCP key material, ver `00000001` |
| `0x030000` | ~27 KB | **"defaultdb"** — favorites DB (`Fav group 1…32`), ver `1.1.0`, `2022-4-25` |
| `0x038F10` | — | **"userdb"** header, ver `1.0.0`, `2022-4-25` |
| `0x048F90` | ~7.5 KB | userdb data — magic `0x12345678`, `peg_0…peg_6` entries ×6 groups |
| `0x04A160` | to EOF | `0xFF` (erased) |

### 1.6 Section header format (64 bytes, big-endian u32 fields)
```
offset 0x00: u32  magic      (0x10000123 code / 0x0001F609, 0x0001FB04, 0x0001FC03 data)
offset 0x04: u32  (size/type related)
offset 0x08: u32  size       (big-endian; e.g. HDCPKey = 0x200)
offset 0x0C: u32  CRC        — or literal "NCRC" (0x4E435243) = "no CRC stored"
offset 0x10: char name[16]
offset 0x20: char version[16]
offset 0x30: char date[16]
```
- `defaultdb` carries a real CRC (`0x447CE7FB`); it did not match common CRC32 variants (zlib/bzip2/CRC32C/mpeg2/posix), so it is a **custom CRC**.
- Debug strings: `"%sCRC error !!!! correct:0x%x, calculate:0x%x"`, `"%smagic number error ..."`.

### 1.7 Bootloader behavior
1. First stage (in flash) configures DRAM/pinmux via a register table ending in `0xDEADDEAD`.
2. Copies `0x39C00` bytes from flash `0x5C00` → SDRAM `0xA1000000`.
3. Polls `0xB8800004` until zero, then jumps to `0xA1000000`.
4. Second stage provides: **USB Mass Storage** (`"HICHIP"`, `"Mass Storage 2.00"`), USB host, **SD/MMC reader** (SDIO + PIO/DMA), **NAND/NOR flash programmer**, and a **firmware-upgrade flow** (reads upgrade file from SD/TF, ≤15 MB, CRC-checks, writes to flash).
5. `"Run Maincode, main_entry = 0x%x!"` — final jump into the main firmware (`bisrv.asd`).

---

## 2. Main firmware — `bisrv.asd`

### 2.1 Identification
- 12,624,628 bytes (`0xC0A2F4`). Distributed as `bisrv-v1.71-10_13.zip` (dated 2023-10-13), so this is **firmware v1.71**.
- This is the **"maincode"** the bootloader loads and jumps to.

### 2.2 Container header (`LCFG`)
- Starts with magic `"LCFG"` followed by `0x1A` fill bytes.
- References `"logo.m2v"` (the boot-animation video) at `0x18`.
- Ends the first header region with an `"End"` marker at `0x17C`.
- A file descriptor follows at `0x180`:
  ```
  0x180: 01 fe 01 01            (flags/version?)
  0x184: 0xC0A0F4               = payload size (file size − 0x200 header)
  0x188: 0x00030000             = code/entry offset (MIPS code begins here)
  0x18C: 0xBB699719             = CRC (custom algorithm, not standard CRC32)
  ```

### 2.3 Architecture (confirms NOR findings)
- Same **MIPS little-endian** code. At `0x30000` a canonical MIPS prologue:
  `addiu sp, sp, -0x268` … `sw ra, 0x264(sp)`.
- **Toolchain banner** at `0xA186BC`:
  > `Libcore version 3.6.1.1@SDK3.AB_20210616 (gcc version 3.4.4 mipssde-6.06.01-20070420) (Administrator@ 2021 17:08:57)`
  - GCC **3.4.4**, **MIPS SDE 6.06.01** toolchain (2007).
  - SDK `3.AB`, Libcore `3.6.1.1`, built 2021-06-16.

### 2.4 Emulation cores (libretro cores + custom frontend)
The firmware embeds **libretro API** functions (`retro_init`, `retro_get_system_av_info`, `retro_get_system_av_info`), but **no RetroArch frontend strings** (no rgui/ozone/xmb/glui). Conclusion: **libretro cores driven by a custom SF2000 frontend**.

| Core | System | Version / git | Evidence |
|---|---|---|---|
| **FCEUmm** | NES / Famicom | git `7cdfc7e` | `"FCEUmm"`, FCEUX palettes (`asqrealc\|loopy\|quor\|chris\|matt\|pasofami\|crashman\|mess\|zaphod-cv\|...`), `fceumm_palette` |
| **Snes9x 2005** | SNES | `v1.36`, internal name `catsfc` | `"Snes9x 2005"`, `"catsfc_VideoMode"`, `"HiROM"`, `"LoROM"`, `"SuperFX"`, `"S-DD1"`, `"S-RTC"` |
| **gpSP** | Game Boy Advance | `v0.91` (git `261b2db`) | `"[gpSP]: %s"`, `gpsp_boot_mode`, `gpsp_save_method`, `"2 Player Game Boy Link"` |
| **PicoDrive** | Mega Drive / Genesis / 32X / Sega CD / SMS | `1.91` (git `cbc93b6`) | `"PicoDrive"`, extensions `bin\|gen\|smd\|md\|32x\|cue\|iso\|sms`, `picodrive_ramcart` |
| **FBA** | Arcade (CPS1/CPS2/NeoGeo/…) | `v0.2.97.42` (git `621e371`) | `"[FBA] ..."`, `fba-neogeo-mode`, `"cps1frog"`, MVS/AES/UNIBIOS handling |

- Supported ROM extensions include `.zip`, `.cue`, `.mds` (plus per-core lists).
- BIOS files are loaded from `/mnt/sda1/bios/` (e.g. `gba_bios.bin`); arcade BIOS packs `neogeo.zip`, `pgm.zip`.

### 2.5 Embedded resources
| Type | Location | Notes |
|---|---|---|
| MPEG-2 video | `0x11CB6F`, `0x11EF93` (sequence headers) | `logo.m2v` boot animation |
| MP3 | `0x996D0C` (ID3 tag) | background music |
| JPEG | `0xBE9B03` and 3 more | images (UI/thumbnails) |
| BMP | 51 occurrences | bitmaps (fonts/graphics) |
| AAC (ADTS) | 601 frames | menu sound effects |
| GZIP | 21 occurrences | compressed blobs |
| Fonts | referenced at `0x99B844` | `Arial_en.ttf`, `Arial_cn.ttf`, `Arial_kr.ttf` (EN/CN/KR) |

### 2.6 Game database
- Large string table from ~`0x92E000` to ~`0x9B3000` containing ~**6,423 `.bin`** and ~**1,444 `.rom`** filename entries, plus arcade ROM names (`sf2v004.22`, `epr-10181.89`, `uni-bios_1_0.rom`, …).
- Also references `Favorites.bin`, `History.bin` (user data files).
- An embedded filename list (`oldversion.kbe` area, `0x99B7F8`) mixes Windows system names with scrambled extensions (`mfsvr.dll`, `dsreg.dll`, `icm32.dll`, `msdtc.exe`, `efsui.dll`, `hlink.dll`, `dxva2.dll`, …) — likely a filename whitelist/blacklist or a font/keyboard database.

### 2.7 Filesystem mount points
| Mount | Purpose |
|---|---|
| `/mnt/sda1` | SD card (games, `/bios/`, `/pcms/01.pcm` + `02.pcm`, `/UpdateFirmware/Firmware.upk`) |
| `/mnt/rda1` | Internal flash (filesystem `myfs`, device `STO_SFLASH_0`) |

### 2.8 Firmware update
- Update file: `/mnt/sda1/UpdateFirmware/Firmware.upk`.
- Strings `"Update fail."`, `"Update success."`, plus the NOR bootloader's upgrade path (`"Reading upgrade file …"`, `"Not support … greater than 15MB"`).

### 2.9 Frontend features (from strings)
- Menus/settings: language, brightness, volume, save/load state, cheats (`cheat_%03d`, cheat code parsing), favorites (`Favorites.bin`), history (`History.bin`).
- Per-core option keys follow the libretro convention (`fceumm_*`, `gpsp_*`, `picodrive_*`, `fba-*`).

---

## 3. Summary of key facts
1. **CPU/ISA:** MIPS32, little-endian (`mipsel`); Hichip **H1512** SoC.
2. **Toolchain:** GCC 3.4.4, MIPS SDE 6.06.01 (2007); Libcore 3.6.1.1 / SDK 3.AB (2021).
3. **NOR flash:** first-stage bootloader (runs in place from `0xAFC00000`) + second stage (copied to SDRAM `0xA1000000`) + `HDCPKey`/`defaultdb`/`userdb` data sections; section headers are big-endian with a custom CRC and `"NCRC"` = no-CRC sentinel.
4. **`bisrv.asd`:** `LCFG`-prefixed main firmware; code from `0x30000`; custom frontend driving five libretro cores (FCEUmm, Snes9x 2005, gpSP, PicoDrive, FBA).
5. **Storage:** SD card at `/mnt/sda1`, internal SPI flash at `/mnt/rda1`; firmware updates via `Firmware.upk`.

---

## 4. Phase 1 result — boot contract recovered (Ghidra RE of the 2nd-stage bootloader)

Static analysis of the NOR second-stage (`nor_second_stage.bin`, Ghidra `MIPS:LE:32:default`).

### 4.1 Correct link base
The second stage is **linked at `0x81000000`** (KSEG0 alias of SDRAM `0x01000000`), not the
`0xA1000000` KSEG1 address the first stage uses for the copy. All `lui` immediates in the code
use `0x8100`-`0x8103`, confirming the link base. (The first-stage copy writes physical SDRAM;
`0x81000000` and `0xA1000000` are the cached/uncached aliases of the same memory.)

### 4.2 Main-firmware loader (`FUN_81003d68`)
Decompiled flow:

1. Init hardware, print banner `"Hichip Bootloader. ICGPAD ver.1.0.2"`, compile time `"Jan 15 2022 - 10:41:59"`.
2. Init SD card.
3. Read **`0:BIOS/bisrv.asd`** into a buffer at `0xA0000200` (size returned in a local).
   - Reject if file size ≥ `0xF00001` (15 MB): `"Not support reading firmware files ... greater than 15MB"`.
4. Check `*(u32*)0xA0000200 == 0x4746434C` → that is the 4 ASCII bytes **`"LCFG"`** (LE).
5. On success:
   ```c
   memcpy(0xA0F00000, 0xA0000200, 0x200);                 // save header
   memcpy(0xA0000200, 0xA0000400, file_size - 0x200);     // strip 0x200-byte header
   crc_check(0x80000200, size_field, crc_field);          // CRC over payload
   ```
6. On CRC pass → `FUN_81003d14` → flush caches, `mtc0 zero,$12` (Status=0), `mtc0 zero,$15` (EBase=0),
   `jr 0x80000200`.

### 4.3 CRC algorithm (confirmed, byte-exact)
`FUN_810037ec` (CRC), called as `crc(0xFFFFFFFF, payload, size)`:

```c
uint crc32_mpeg2(uint crc, const uint8_t *p, uint len) {
    while (len--) {
        crc = (crc << 8) ^ table[(crc >> 24) ^ *p++];
    }
    return crc;
}
```
- **CRC-32/MPEG-2**: polynomial `0x04C11DB7`, init `0xFFFFFFFF`, **non-reflected**, **no final XOR**, MSB-first.
- Lookup table is at `0x8102E630` (256 entries).
- Verified against `bisrv.asd`: `crc32_mpeg2(payload) == 0xBB699719 == header[0x18C]` (MATCH).

### 4.4 `bisrv.asd` header map (0x200 bytes, stripped by bootloader)
| Offset | Size | Field | Value (stock) | Validated by bootloader? |
|---|---|---|---|---|
| `0x000` | 4 | magic `"LCFG"` | `4C 43 46 47` | **yes** (`== 0x4746434C`) |
| `0x004` | 0x17C | LCFG config section (logo.m2v ref, `"End"`, …) | stock layout | no |
| `0x180` | 4 | flags | `01 FE 01 01` | no |
| `0x184` | 4 | **payload size** (u32 LE) | `0x00C0A0F4` | **yes** (CRC length) |
| `0x188` | 4 | code offset | `0x00030000` | no (this revision) |
| `0x18C` | 4 | **CRC-32/MPEG-2 of payload** (u32 LE) | `0xBB699719` | **yes** |
| `0x190` | 0x70 | padding (zeros) | — | no |

- Entry point is hardcoded to **`0x80000200`** = first byte of the payload (file offset `0x200`).
- In the stock image, file `0x200–0xFFF` is zero padding (a NOP sled); the crt0 code begins at `0x1000`
  (CP0 Config/Status setup), and the main application code is around `0x30000` (the `0x188` field).
- CRC covers `payload[0 : header[0x184]]`, i.e. file `[0x200 : 0x200 + size]`.
- Constraints: total file < 15 MB; payload size < `0x4000001` (64 MB + 1).

### 4.5 Deliverables produced
- `pack_bisrv.py` — pack/unpack/verify `bisrv.asd` images (implements the CRC and header).
  - `python3 pack_bisrv.py verify bisrv.asd` → `RESULT: VALID`
  - Round-trip (unpack→pack) is **byte-identical** to the original.
- `hello.S` — minimal MIPS-LE payload (writes `0x12345678` to `0x80007FFC`, then loops), assembled
  with `clang --target=mipsel-none-elf -march=mips32`, linked with `ld.lld -Ttext 0x80000200`.
  - Packed to a **valid** `bisrv.asd` that passes bootloader validation.

### 4.6 What this unblocks
A custom firmware now only needs to be a MIPS-LE payload at file offset `0x200`, wrapped with
`pack_bisrv.py`. The bootloader will accept and execute it. Remaining unknown for full CFW:
display/framebuffer base + video pipeline, button matrix, audio DAC/I2S, and SDIO — to be recovered
from `bisrv.asd` or the bootloader drivers next.

---

## 5. Related project review — `sf2000-hcrtos/` (assists CFW directly)

`sf2000-hcrtos/` is a trimmed, buildable copy of the **hcrtos ("AmphibiOS") vendor
SDK** for the HC15xx/HC16xx SoCs, plus the SF2000 app. This is the same SDK the
stock firmware was built from — and it builds a clean `bisrv.asd` from source
(`buildSf.sh`: bootloader → `hcboot.bin`, main image → `sf2000.bin` → `crc.c` →
`bisrv.asd`).

### 5.1 Independent confirmation of the Phase 1 boot contract
`crc.c` (used by the build to produce `bisrv.asd`) is a second, independent
implementation of exactly what §4 recovered:
- `CRC-32/MPEG-2` (poly `0x04C11DB7`, init `0xFFFFFFFF`, non-reflected, no xorout)
- `IMAGE_START = 0x1000` (code begins at payload offset 0x1000; `0x200–0xFFF` zero NOP sled)
- `LCFG_HEADER_SIZE = 0x200`
- writes `"LCFG"` @0, size (LE u32) @0x184, CRC (LE u32) @0x18C

So `pack_bisrv.py` (§4.5) and `crc.c` are two implementations of the same format —
the header/CRC understanding is now double-sourced.

### 5.2 What the repo already provides (Phase 3 = done)
| Subsystem | Status | Interface |
|---|---|---|
| Video | ✅ on hardware | `/dev/fb0` 320×240 RGB565, double-buffered + vsync (49 fps) |
| Audio | ✅ on hardware | `/dev/audsink` S16LE 44.1 kHz push + `poll(POLLOUT)` |
| Input | ✅ on hardware | 12-button shift register (`PINPAD_L24`=CLK, `PINPAD_L23`=PL), full bit map |

Exact ioctl recipes, register fields, and gotchas are in `docs/PLATFORM_NOTES.md`.
The open-source drivers are in `components/kernel/source/drivers/` (fb:
`video/hc16xx_fb.c`, etc.); decode/display/audio-DSP internals are closed blobs in
`components/prebuilts/sysroot/usr/lib/`.

### 5.3 SoC/board facts (from repo docs)
- **HC15xx (B210), MIPS32r1**, 128 MB DDR (SK hynix H5PS1G63), 24 MHz crystal,
  board rev `SF2000_V1.4`.
- **MIPS32r1 ISA gotcha**: `seb/seh/wsbh/rdhwr` trap, `rotr/rotrv` silently
  mis-execute. CI gates this with `tools/check_forbidden_isa.sh`.
- Panel ST7789V2, native 320×240 RGB565, **real refresh ≈49 Hz** (retiming to
  ≈66.7 Hz via DTS pixel clock is the active experiment).
- No accessible UART — diagnostics via LED blink codes + SD-card log.

### 5.4 Current milestone = integration, not discovery
The repo's own status: all three shim legs (video/audio/input) are proven; the
next work is wiring libretro cores' `retro_run()` to them. Two documented
architectures:
1. **Static-link** — prior art `bnister/sf2000_hcrtos_RetroArch` (RetroArch compiled
   into `apps-sf2000`, cores statically linked).
2. **SD-loaded modules** — prior art `axgdev/UniFrog` (own loader + module ABI,
   MuOS-style frontend).

### 5.5 App source
`components/applications/apps-sf2000/source/sf2000_app/` contains the stock
**LVGL** launcher (menu/emulator host: `com_api.c`, `glist.c`, `key.c`,
`media_player.c`, `main_sf2000.c`) plus the new diagnostics (`fb0_test.c`,
`avinput_test.c`, `sf2000_input.c`) selected by `RUN_*_TEST` defines.

### 5.6 Build
- Toolchain: MIPS32 MTI **Codescape GNU Tools 2019.09-03-2** (bare-metal), via the
  Ubuntu 18.04 devcontainer (`.devcontainer/`); `docker` is available locally.
- `./buildSf.sh` inside the container produces `bisrv.asd`.
- CI (`.github/workflows/build.yml`) builds in Docker and uploads the `bisrv.asd` artifact.

### 5.7 Implication for the roadmap
Phase 3 (drivers) is **already solved** by this repo; my earlier plan to RE the
framebuffer/audio/input from `bisrv.asd` is unnecessary. The open work is:
build the SDK → integrate libretro cores (static-link first) → resolve the
49 Hz-vs-60 fps pacing question → frontend/menu polish.

---

## 6. Prebuilt binary RE — `components/prebuilts/sysroot/usr/lib/`

### 6.1 Headline: the hardware contract is mostly open source
The `.a` blobs are **userspace wrappers**. The register maps, ioctl numbers, and
device nodes they drive are defined in open source:
- `components/kernel/source/drivers/` — fb (`video/hc16xx_fb.c`), **ge** (`ge/ge.c`),
  mmc, usb, saradc, …
- `components/kernel/source/include/uapi/hcuapi/` — **55 ioctl headers**
  (fb.h, ge.h, dis.h, audsink.h, viddec.h, vidsink.h, mmz.h, pinpad.h, …)
- `components/kernel/source/include/kernel/ld.h` — full interrupt map
- `board/hc15xx/common/dts/sf2000_min.dts` — register base addresses

So most "RE the blob" is unnecessary — read the driver + uapi header instead.

### 6.2 Library inventory
| Archive | Symbols | Purpose |
|---|---|---|
| `libge.a` | **readable** | 2D engine userspace driver (DirectFB-style) |
| `liblnx.a` | readable | Linux kernel compat layer (kfifo, idr, bitmap, softirq, dma) |
| `libmmc.a` + `libmmchosthc15.a` | readable | Linux MMC/SD block layer + HC15 host |
| `libffplayer.a` | readable | ffmpeg-style media player (header `ffplayer.h`) |
| `libefuse.a` | readable | efuse OTP (`efuse_raw_*`) |
| `libntfs.a` | readable | NTFS filesystem |
| `libusbdrv.a` | readable | USB device/host stack |
| `libauddrv.a` | **partial** | audio + avsync/STC; downmix fns readable, DSP internals scrambled |
| `libviddrv.a` | **scrambled** (1803 syms) | display engine (DE) driver |
| `libviddrv_{h264,mpeg2,mpeg4,vc1,vp8,rv,imagedec}dec.a` | scrambled | hardware video decoders |
| `libdsc.a` | scrambled | display stream compression |
| `aplugin/*.a` | mixed | audio codec plugins (AAC/AMR/FLAC/MP3/Opus/PCM/RA/Vorbis/WMA) |

### 6.3 Symbol scrambling
- Scrambled names are **base64 of a hash** (16-byte ≈ MD5, 32-byte ≈ SHA-256),
  irreversible — e.g. `3mzfazj/Vh2VgS2gx6chkA==` → 16 random bytes.
- **Imports (`nm -u`) and strings are NOT scrambled** — that's the recon path.
- libauddrv is mixed: C++ mangled `downmix_*` symbols are readable; internal DSP
  names are scrambled (selective obfuscation).

### 6.4 GE (2D blitter) — fully recovered, no disasm needed
`/dev/ge` contract (`uapi/hcuapi/ge.h` + open `drivers/ge/ge.c` + `ge_api.h`):

- ioctls: `HCGE_REQUEST_IRQ/FREE_IRQ/RESET/SYNC_TIMEOUT/GET_CMDQ_BUFINFO/
  SET_CLOCK/GET_GE_REGISTER` + `FIOC_MMAP` (mmaps the command queue).
- GE regs (base from DTS): `+0x00` ctrl (bit31 SW-mem, bit17 HQ IRQ),
  `+0x04` start (bit1 start-HQ), `+0x08` irq status (bit31 idle),
  `+0x10` HQ first ptr, `+0x14` HQ last ptr.
- System regs (`0xb8800000`): `+0x7c` GE clock (198/148/225/238 MHz, bits18-19),
  `+0x80` GE reset (bit4).
- Command queue: circular buffer (default 0x3C000 B) with a `cmdq_node_ctx`
  header (`is_finish`, `serial_num`, `phy_addr_start`, `point_wrap_addr`,
  `clut_tbl[256]`).
- Accelerated ops: **Blit, StretchBlit, FillRectangle** (DrawRectangle is slow).
- Userspace API (`ge_api.h`): `hcge_open/close`, `hcge_set_state`,
  `hcge_blit/stretch_blit/fill_rect/draw_rect`, `hcge_engine_sync`.
  `hcge_state` carries src/dst surface (format, size, phys, pitch), blitting
  flags (alpha blend, colorkey, rotate90/180/270, flip H/V), blend mode,
  clip rect, and a 16.16 affine matrix.

**⇒ answers PLATFORM_NOTES open question #3**: the hcge stretch-blit path for
scaling core output (e.g. 256×224 → 320×240) is `hcge_open` → set src=core
buffer / dst=fb0 back buffer in `hcge_state` → `hcge_stretch_blit` →
`hcge_engine_sync`, with `HCGE_DSRO_SMOOTH_UP/DOWNSCALE` for interpolation.

### 6.5 libviddrv.a (display engine) — characterized via imports/strings
- Imports reveal structure: `DE_INTR`, `DE4K_INTR`, `HDMI_INTR`, `HRX_INTR`,
  `IHB_VIN_INTR`, `JPEG_ENCODER_INTR`, `DMA0_INTR`; `hc_hdmi_i2cs_initialize/
  deinit` (DDC/EDID); `hc_clk_enable/disable`; `kshm_*` (kernel shared memory);
  `fdt_*` (device tree); `avsync_get/set_stc_ms`; `cache_flush/invalidate`.
- String register refs: `0xB8810F80`, `0xB8860000`.
- Strings: HDMI/VIC/3D/4K (`_4K_VIC_3D_structure`, `_3D_OSD_Disparity`),
  audio formats (`AAC_COMPRESS`, `AC3_COMPRESS`) — i.e. the DE + HDMI TX driver.

### 6.6 SoC peripheral map (from `kernel/ld.h` interrupts + DTS)
DE, DE4K, GE, H264 dec, VIN, HDMI (TX/RX/PHY), JPEG enc, SD/MMC (+DMA),
DMA0/1, UART0-3, I2C0-3, SPI, SAR-ADC, USB0/1 (MC+DMA), I2S/PCM/PDM/TDM,
RTC, WDT, IRC, MAC, DESCRAMBLER, MIPI, TSG/DEMUX/TSI (transport stream).
Register region: `0xb8800000–0xb887xxxx` (KSEG1) / `0x1884xxxx` phys aliases
(matches the NOR-dump bootloader's `0xB8800000` peripheral window).

---

## 7. Draft — libretro shim (`retro_shim.{c,h}`)

Created under `sf2000-hcrtos/components/applications/apps-sf2000/source/sf2000_app/`.

**Design** — a singleton frontend bridging a libretro core to the proven paths:

| Leg | Path |
|---|---|
| Video | core frame → fb0 (320×240 RGB565, double-buffered, `FBIOPAN_DISPLAY` + `FBIO_WAITFORVSYNC`); **hcge stretch-blit** when `/dev/ge` opens, else CPU nearest-neighbour + format convert |
| Audio | `audio_sample_batch` → `/dev/audsink` (S16LE stereo, lazy init at core rate, `AUDSINK_IOCTL_XFER` + `poll(POLLOUT)`, `SETDUPLICATE(MONO)`) |
| Input | `sf2000_input` 12-bit mask → `RETRO_DEVICE_ID_JOYPAD_*` |
| Env | `SET_PIXEL_FORMAT` (RGB565/0RGB1555/XRGB8888), `GET_CAN_DUPE`, `SET_GEOMETRY`/`SET_SYSTEM_AV_INFO`, `GET_*_DIRECTORY`, `GET_LOG_INTERFACE` |

**Details**
- `virt_to_phys()` strips kseg0/kseg1 for the hcge DMA src/dst addresses.
- CPU path converts 0RGB1555/XRGB8888 → RGB565; GE path leaves conversion to the blitter (`HCGE_DSPF_RGB16/ARGB1555/RGB32`).
- Cache coherency: `cache_flush` after CPU fb writes and before GE reads; `cache_invalidate` after GE (DMA) writes.
- Audio speaker gate (R07 low / T07 high) opened in `audio_init`.

**Syntax check**: passes `gcc -fsyntax-only` against repo headers + a stub `libretro.h`.

**Remaining before it runs on hardware**
1. Vendor the real `libretro.h` (single header from libretro-common) — the stub was for the check only.
2. Wire `retro_shim.c` into `apps-sf2000` (`sf2000_app.mk` / `Makefile.src.rtos`).
3. Static-link a core (prior art: Osaka's `sf2000_hcrtos_RetroArch`) or add a module loader (UniFrog's ABI).
4. Audio resampler if a core runs ≠ 44.1 kHz (audsink is fixed-rate).
5. Frame pacing: current draft vsync-paces every `retro_run()` (correct for 60 fps on 49/66.7 Hz panel); tune after the panel-retiming result lands.
6. Verify `hcge` phys-address assumptions on the real core buffer allocation.
