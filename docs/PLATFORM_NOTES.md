# Platform Notes — SF2000 custom firmware (hcrtos)

Living technical record for building a clean custom SF2000 firmware on
hcrtos capable of running libretro cores (vs. the community "multicore"
approach of patching the stock firmware). Facts first, chronology last:
the round-by-round investigation narrative lives in this file's git
history (`git log --follow -p docs/PLATFORM_NOTES.md`), indexed at the
bottom. Maintain this file per `.claude/skills/project-docs/SKILL.md`.

## Current state

| Shim leg | Status | Path |
|---|---|---|
| Video out | ✅ confirmed on hardware | `/dev/fb0`, 320×240 RGB565, double-buffered, vsync-paced, steady 49 fps |
| Audio out | ✅ confirmed on hardware | `/dev/audsink`, S16LE stereo 44.1 kHz push + `poll(POLLOUT)` backpressure |
| Input | 🔄 in progress | SAR-ADC ladder via `/dev/queryadc0`; round 5 flashed next |

- Active test: `avinput_test.c` (selector `RUN_AVINPUT_TEST` in
  `main_sf2000.c`). Next hardware run decides: heartbeat
  `adc_win=[min..max]` spreads → ADC is live, tune press thresholds in
  app; stays pinned (e.g. `[196..196]`) → conversions still frozen at
  register level, try `sar_en` toggling or the `KEY_ADC` driver route.
- After input works: build the button→voltage map (press buttons in a
  known order, read log), then feed it to `CONFIG_KEY_ADC` + DTS
  `key-map` for real evdev events on `/dev/input/event0`.
- Remaining known risk for a real shim: panel refresh is ~49 Hz but
  retro cores target ~60 fps (see Open questions).

## Hardware facts (all confirmed on device unless noted)

- SoC: HiChip HC15xx (B210), MIPS32r1, monolithic FreeRTOS image — app
  and kernel share one address space; app code may call kernel
  functions directly (`cache_flush()`, `avsync_get_stc_ms()`, …).
- RAM: 128 MB total; `mmz0` reserved zone ≈41 MB; general heap ≈86 MB
  (DTS-derived estimates).
- Panel: ST7789V2, native 320×240 @ RGB565, **real refresh ≈49 Hz**
  (measured via vsync-locked flip loop: 49.0–49.2 fps, ±5 ms over 35
  windows). Not 60 Hz.
- fb0 boot config is already 320×240 RGB565 (`r5/g6/b5`);
  `line_length = 640` (= 320×2, no row padding); `smem_len ≈ 10.4 MB`
  (~30 full frames); physical `smem_start` mapped kseg0/cached.
- Buttons + thumbstick are a **SAR-ADC resistor ladder**, not GPIOs
  (128-pad GPIO scan saw zero transitions during a full button sweep).
  Volume wheel is a separate analog path (attenuates speaker output
  directly; works today with no code).
- Speaker: single. Driver-side mono downmix available
  (`AUDSINK_IOCTL_SETDUPLICATE(AUDSINK_PCM_DUPLICATE_MONO)`, works).
- Speaker enable GPIOs (`setUpPins()` in `main_sf2000.c`):
  `PINPAD_R07` low = speaker on; `PINPAD_T07` high. Charging LED:
  `PINPAD_L00`, low = on.
- avsync STC clocks (both IDs) free-run from boot even with no audio
  playing; `avsync_set_stc_ms()` works when called directly.

## Working recipes (proven on hardware — copy these)

### Video: fb0 output (`fb0_test.c` is the reference)

Kernel driver is open source:
`components/kernel/source/drivers/video/hc16xx_fb.c`. Sequence:

1. `open("/dev/fb0", O_RDWR)`
2. `FBIOGET_VSCREENINFO` → set `bits_per_pixel=16`,
   `red/blue.length=5`, `green.length=6` (**green.length==6 selects
   native `HCFB_FMT_RGB565`** in `hcfb_check_var`), `xres/yres=320/240`,
   `yres_virtual = 2*yres` for double buffering → `FBIOPUT_VSCREENINFO`
3. `FBIOGET_FSCREENINFO` → use `line_length` as the row stride
4. Optional 1:1 `HCFBIOSET_SCALE` from `DIS_GET_SCREEN_INFO` (`/dev/dis`,
   `O_RDWR`, `distype=DIS_TYPE_HD` — used by every in-tree caller
   regardless of resolution)
5. `HCFBIOSET_MMAP_CACHE(HCFB_MMAP_CACHE)` then `mmap` the whole
   `smem_len`
6. Per frame: write pixels into back buffer → `cache_flush(buf, size)`
   → `FBIOPAN_DISPLAY` with `yoffset = back*yres` →
   `FBIO_WAITFORVSYNC` (really blocks; paces to 49 Hz) → swap
7. The layer starts blanked: `FBIOBLANK(FB_BLANK_UNBLANK)` after the
   first frame is in memory

### Audio: audsink PCM push (`avinput_test.c` is the reference)

Only in-tree example of the pattern: `hrx_snd_mix()` in apps-hcdemo
`hdmi_rx.c` (full-SDK only). Proven config:

1. `open("/dev/audsink", O_WRONLY)`
2. `AUDSINK_IOCTL_INIT` with `snd_devs=AUDSINK_SND_DEVBIT_I2SO`,
   `sync_type=AVSYNC_TYPE_FREERUN`, pcm: `RW_INTERLEAVED`,
   `SND_PCM_FORMAT_S16`, `codec_id=HC_AVCODEC_ID_PCM_S16LE`, rate 44100,
   2 ch, bitdepth 16, `period_size=4096`, `periods=8`,
   `start_threshold=2` → `ret=0`
3. `AUDSINK_IOCTL_SETDUPLICATE(AUDSINK_PCM_DUPLICATE_MONO)` — (L+R)/2
   on both channels for the single speaker; core keeps outputting stereo
4. Per batch (e.g. 1024 frames ≈ 23 ms): `AUDSINK_IOCTL_XFER`
   (`{data, frames, pitch=0, tstamp_ms=0}`); on `ret<0`,
   `poll(POLLOUT)` and retry — this backpressure paces the caller
5. `AUDSINK_IOCTL_DELAY` reads buffered frames (steady ≈830 at this
   config = healthy)

### Codebase gotchas (each cost a hardware round — do not relearn)

- **Always pass an explicit 3rd ioctl argument, even for `_IO()` cmds.**
  `file_vioctl()` (nuttx `fs_ioctl.c`) unconditionally does
  `va_arg(ap, unsigned long)`; omitting the arg reads garbage `$a2`
  (MIPS o32) — caused real visible side effects. Also `errno = 0`
  before each call you intend to log; stale errno misleads.
- **`MMZ_FLUSH_CACHE` ioctl is not implemented** (`drivers/mmz/mmz.c`
  falls through to error). Use `cache_flush()`/`cache_invalidate()`
  from `cpu_func.h` directly (precedent: LVGL GE driver's `cacheflush`
  macro). Needed after CPU writes before any hardware block reads the
  memory.
- **`DIS_NOTIFY_VBLANK` is unusable from app context**: deterministic
  `EPERM` (~11 ms) regardless of open mode or argument. Use fb0's
  `FBIO_WAITFORVSYNC` instead — it works.
- `avsync_pause_stc()` is declared in `avsync.h` but **exported by no
  blob** — calling it breaks the link.
- `AUDSINK_IOCTL_SET_VOLUME` fails EFAULT with both pointer and direct
  arg. Unresolved; default volume is audible; hardware wheel exists.
- Blob `.a` symbol names are scrambled but **imports and strings are
  not**: `nm --undefined-only` + `strings` on
  `components/prebuilts/sysroot/usr/lib/*.a` is the reconnaissance
  method that produced most closed-blob facts here.

### Diagnostic-test conventions (no UART on the unit)

- Result channels: the LCD/speaker itself; charging LED blink codes
  (`PINPAD_L00`); fsync'd log at `media/mmcblk0p2/<test>.log`.
- One variable per hardware round; make every leg non-fatal so one
  failed subsystem doesn't zero out coverage of the others (learned the
  hard way in avinput round 1).
- Include self-diagnosing data in logs (min/max windows, deltas,
  timings) so a run distinguishes hypotheses without another flash.
- Test selector: `#define RUN_*_TEST` block at the top of
  `main_sf2000.c`; all zero restores stock boot video.
- Host-side syntax check (no cross-toolchain in most sandboxes):
  `gcc -fsyntax-only -Wall -D__HCRTOS__` with `-I` for
  `include/uapi`, `include`, and a stub dir providing
  `generated/br2_autoconf.h` (`CONFIG_SOC_HC15XX`,
  `CONFIG_INLINE_POLL_NFILE_DESCRIPTORS 5`) and minimal
  `freertos/FreeRTOS.h` typedefs. Full builds: `buildSf.sh` in the
  Ubuntu 18.04 devcontainer (CI runs it on GitHub Actions).

## Dead ends (do not retry without new information)

### vidsink/viddec raw-frame push — parked after 14 hardware rounds

Goal was `ioctl(vidsink_fd, VIDSINK_DISPLAY_FRAME, &vframe_info)` as the
core's video path. Verdict: **no pushed frame ever reached the panel.**

Established facts (the valuable residue):
- No open-source caller of `VIDSINK_DISPLAY_FRAME` exists anywhere in
  the SDK; every vendor path (video *and* stills) goes through
  `/dev/viddec` + closed `libffplayer.a`. The blob calls vidsink
  internally.
- The ioctl always returns `1` (never `0`) with `errno=0`, and blocks
  ~2 s per call: enqueue → wait for a consumer that doesn't exist →
  timeout → drop. `VIDSINK_CHECK_EOS` carries no signal.
- The "output" seen during testing (black→green after
  `DIS_SET_WIN_ONOFF`) was the display engine scanning an uninitialized
  zeroed YCbCr buffer (zero chroma renders green) — proven by a run
  where the app hung before pushing anything and the screen behaved
  identically.
- Bare `VIDDEC_INIT` (minimal MJPEG `video_config`) **hangs forever** —
  the decoder needs setup only closed hcplayer performs.
- Ruled out along the way: cache coherency, scale-rect geometry, buffer
  identity/freshness, fd lifetime, `IMG_SHOW_*` effect modes, global
  img-effect toggle, avsync STC gating (clocks free-run; driving them
  works and changes nothing).
- Relevant blob layout: `vidsink_init` lives in `libviddrv_imagedec.a`
  (with MJPEG/JPEG + `decv_select_h264_decoder`); imports
  `mmz_memalign/mmz_free`, DMA + cache ops, `VE_INTR`,
  `avsync_get_stc_*`. The avsync implementation is exported by
  `libauddrv.a` (STC lives in the audio subsystem).

Would reopen it: blob disassembly, HiChip internal docs/examples, or
the lost `ignatzdraconis` RetroArch-attempt sources.

### Others

- **GPIO button scan**: buttons are not GPIOs (see Hardware facts).
- **evdev out of the box**: nothing registers `/dev/input/event0` in
  this build — no key driver compiled, DTS key nodes disabled. Becomes
  real again once `CONFIG_KEY_ADC` + DTS key-map are added.
- **`DIS_NOTIFY_VBLANK`**, **`MMZ_FLUSH_CACHE`**, **`avsync_pause_stc`**:
  see gotchas above.

## Input investigation (active)

Mechanism: single SAR-ADC channel; buttons are voltage windows on a
resistor ladder (DTS `adc` node: `adc_ref_voltage = 1890` mV = no key
pressed; standby wake uses `STANDBY_SET_WAKEUP_BY_SARADC`
`{channel, min, max}`).

Enablement so far (sources ported from the full-SDK mirror
`EvanClements/hcrtos_sdk`, same lineage; local changes marked in-file):
- `drivers/saradc/`: added `hc_query_adc.c` (dispatcher),
  `hc_15xx_query_adc.c`, `adc_15xx_reg_struct.h`. Makefile/Kconfig were
  already present and byte-identical to upstream.
- Config: `CONFIG_SAR_ADC=y`, `CONFIG_POLL_ADC=y`. DTS: `queryadc0`
  node → `status="okay"`. Interface: `read("/dev/queryadc0")` → one
  byte, raw 8-bit `sar_dout`. Register base = `ADCCTRL` linker symbol
  (`kernel/ld.h`); no uapi header needed.
- Round 3 finding: driver came up clean but `sar_dout` was **frozen at
  the power-on value** (193/196 varies per boot — so one real
  conversion happens, then the SAR halts).
- Round 4 finding: free-running init (`repeat_num=0x07`, `sar_en` held)
  alone does NOT unfreeze it. The KEY driver's ISR acks `sar_int_st=1`
  after every conversion — **that ack is what releases the next
  conversion**.
- Round 5 (flashed next): per-read handshake in `queryadc_read()` (ack
  `sar_int_st` → bounded spin until it re-asserts → latch `sar_dout`),
  plus `adc_win=[min..max]` heartbeat. Decision tree in Current state.
- Endgame: log button→voltage map → configure `CONFIG_KEY_ADC` + DTS
  `key-num`/`key-map`/`adc_ref_voltage` → evdev events; the KEY driver
  (`hc_15xx_key_adc.c` in the mirror) also does dynamic baseline
  calibration and persists it via sysdata.

## Reference

- Prior art: `ignatzdraconis` attempted a full RetroArch port on hcrtos
  and parked it ("SDK unfinished", crashes, no debug info) — the
  community pivoted to "multicore" (patching stock firmware; madcock/
  adcockm/kobil). GB300 is a sibling device, same SDK. Community info:
  vonmillhausen.github.io/sf2000 (no button/GPIO internals documented).
- POSIX/threading: FreeRTOS-Plus-POSIX already vendored with a HiChip
  port and enabled (`BR2_PACKAGE_PTHREAD=y`) — pthreads/semaphores/
  timers/mqueues work; no sockets, no full signals. Do not import
  another fork.
- Device nodes: `/dev/fb0` (UI/our video; open `hc16xx_fb.c`),
  `/dev/dis` (output stage: 4 hw layers MAIN/AUXP/GMAS/GMAF, window
  on/off, layer blend order, screen info; open `O_RDWR`),
  `/dev/audsink` (PCM push), `/dev/snd*` (lower-level PCM),
  `/dev/mmz` + `mmz_*()` (DMA-capable allocator), `/dev/queryadc0`
  (raw SAR-ADC), `/dev/vidsink` + `/dev/viddec` (closed decode/display
  pipeline — parked). Headers: `components/kernel/source/include/uapi/hcuapi/`.
- Open vs closed: kernel drivers listed above are source; all
  decode/display-engine/audio-DSP internals are prebuilt blobs in
  `components/prebuilts/sysroot/usr/lib/` (`libviddrv*.a`,
  `libffplayer.a`, `libauddrv.a`, `libge.a`, …). Integration happens
  against ioctl contracts + empirical testing only.
- Pixel formats: `hcuapi/pixfmt.h` re-exports ffmpeg's `AVPixelFormat`
  (`FF_PIX_FMT_*`) plus native `HC_PIX_FMT_*`; fb layer formats in
  `hcuapi/fb.h` (`HCFB_FMT_*`).

## Open questions

1. **49 Hz panel vs ~60 fps cores** (NES/SNES ≈60.1, GBA ≈59.7):
   vsync-locked would run ~18% slow. Options: drive panel faster via
   `DIS_SET_LCD_PARAM`/DTS RGB timing (stock firmware plays 60 fps
   games somehow); free-run + triple buffer; 60→49 pacing with drops.
2. `AUDSINK_IOCTL_SET_VOLUME` calling convention (EFAULT both forms).
3. Whether `KEY_ADC`'s dynamic calibration (sysdata persistence) should
   be adopted as-is or simplified once the voltage map is known.
4. SDL2 port: deferred; it would sit on exactly the fb0/audsink
   integration already proven, so nothing done so far is wasted.

## History index (full narrative: `git log --follow -p docs/PLATFORM_NOTES.md`)

- vidsink rounds 1–14 (parked): 1 gradient only; 2 cache+geometry; 3
  window-enable → black/green; 4 double-buffer; 5 EOS/img-effect; 6–8
  vblank pacing (EPERM); 9 fd-per-push; 10 fresh allocs (+speaker-noise
  artifact); 11 IMG_SHOW_NORMAL; 12 avsync falsified + 2s-block found;
  13 control run — nothing ever displayed; 14 VIDDEC_INIT hang.
- fb0: POC ✅ (first try), phase 2 double-buffer+vsync ✅ (49 fps).
- avinput: 1 no input device, audio untested (test-design bug); 2 audio
  ✅ + SAR-ADC diagnosis; 3 query driver ported, value frozen; 4
  free-run init insufficient → per-read ack handshake (round 5 pending).
