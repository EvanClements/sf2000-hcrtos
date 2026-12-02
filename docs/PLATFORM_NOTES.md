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
| Input | ✅ confirmed on hardware | 12-button parallel-load shift register scan (CLK=`PINPAD_L24`, PL=`PINPAD_L23`); full bit map + thumbstick behavior known |
| Libretro shim | ✅ builds & links (FCEUmm core), unflashed on HW | `retro_shim.{c,h}` + `retro_main.c` harness + `retro_test_core.{c,h}`; FCEUmm statically linked (`components/libretro-fceumm/`) |

**All three shim legs (video, audio, input) are proven on hardware.**
The milestone is integration, not discovery.

- **Active test (flashed next): panel retiming.** One DTS variable —
  `de-engine` `VPInitInfo/rgb-cfg/timing-para/output-clock` `8`→`9`
  (6.6 → 9 MHz), totals held at 444×304 → expected ≈66.7 Hz (was 48.9).
  Selector `RUN_FB0_TEST`; its phase-2 vsync-locked loop logs FPS
  directly (`FBIO_WAITFORVSYNC` paces to the real panel refresh).
  Decision tree from `fb0_test.log` FPS + the screen:
  - **~66–67 fps, animation smooth/tear-free** → retiming works; adopt
    9 MHz as the panel default; 60 fps cores now fit under vsync with
    headroom. (UniFrog also reports it cures a rolling-flicker artifact.)
  - **~66–67 fps but tearing/rolling/artifacts** → clock applied, panel
    marginal at 9 MHz on this unit; try tuning porch/sync lengths, else
    revert to `<8>`.
  - **still ~49 fps** → change didn't take (DTB not rebuilt, or
    `output-clock` isn't the governing field); recheck the build.
  - **blank/garbage screen, LED still cycling, log present** → panel
    won't lock at 9 MHz; revert to `<8>` (non-destructive; device still
    boots). 9 MHz not viable here as-is.
  - **fast-blink fail code** → a setup ioctl failed; read the log's
    `FAILED` line (unrelated to timing).
- **Deferred: `RUN_RETRO_TEST` — libretro shim first run.** `retro_shim.{c,h}`
  (frontend bridge) and `retro_test_core.{c,h}` (minimal self-contained core:
  animated 256×224 RGB565 pattern + 440 Hz tone; **A button shifts the palette**)
  are written/committed; `libretro.h` vendored from libretro-common. Build wiring
  is automatic (`sf2000.rtos.mk` globs `*.c` under `sf2000_app/`). Flash after
  the panel-retiming round lands. Decision tree (behavioral; the harness only
  `printf`s for now — no SD log/LED codes yet):
  - **smooth full-screen pattern, steady 440 Hz tone, A button shifts palette**
    → all three legs work through a real core; proceed to static-link a real
    core (FCEUmm first, then gpSP).
  - **pattern windowed/tiny/cropped or wrong colors** → stretch/format path
    issue; log whether `hcge_open()` succeeded (GE vs CPU fallback) and check
    the `hcge_state` src/dst surface setup vs `ge_api.h`.
  - **no tone, or wrong pitch/noise** → audsink path; check the core rate vs
    `AUDSINK_IOCTL_INIT` rate (44100), `SETDUPLICATE(MONO)`, and XFER
    `poll(POLLOUT)` backpressure.
  - **video/audio fine but A button does nothing** → input leg; `sf2000_input`
    poll thread not started or `RETRO_DEVICE_ID_JOYPAD_*` mapping wrong.
  - **crash/hang at startup** → a setup ioctl failed; add SD-log + LED-blink
    reporting to `retro_test_run()` (mirror `fb0_test.c`) and re-flash.
- Deferred one round: **`sf2000_input` module** on-hardware confirmation
  (`RUN_AVINPUT_TEST`).

## Hardware facts (all confirmed on device unless noted)

- SoC: HiChip HC15xx (B210), MIPS32r1, monolithic FreeRTOS image — app
  and kernel share one address space; app code may call kernel
  functions directly (`cache_flush()`, `avsync_get_stc_ms()`, …).
  24.000 MHz main crystal beside the SoC (read from board photos).
- RAM: **128 MB confirmed** — discrete SK hynix `H5PS1G63`-family DDR
  (1 Gbit) next to the SoC, part marking read from board photos.
  `mmz0` reserved zone ≈41 MB; general heap ≈86 MB (DTS-derived).
- Board: silkscreen **`SF2000_V1.4`**, batch code `1523` (board photos).
- Panel: ST7789V2, native 320×240 @ RGB565. Refresh set by DTS
  `de-engine` `timing-para`: `output-clock` (pixel-clock enum) over
  `h-total-len × v-total-len` (444×304). Measured ≈49 Hz at clock 6.6 MHz
  (48.9 calc); **clock 9 MHz → ≈66.7 Hz** (being flashed — see Current
  state; UniFrog runs 9 MHz and reports it also cures rolling flicker).
- fb0 boot config is already 320×240 RGB565 (`r5/g6/b5`);
  `line_length = 640` (= 320×2, no row padding); `smem_len ≈ 10.4 MB`
  (~30 full frames); physical `smem_start` mapped kseg0/cached.
- Buttons are a **12-bit parallel-load shift register**, read by
  bit-banging two pads (CLK=`PINPAD_L24`, PL=`PINPAD_L23`), **confirmed
  on device** — a passive 128-pad GPIO scan saw nothing because a
  shift register's outputs are invisible unless actively latched and
  clocked. Bit → button map (measured, matches prior art's `btn_names`):
  bit0 R, bit1 Y, bit2 X, bit3 L, bit4 A, bit5 B, bit6 SELECT,
  bit7 START, bit8 UP, bit9 DOWN, bit10 LEFT, bit11 RIGHT. Active-low on
  the wire; resting mask = `0x000`. See Working recipes for the scan.
  Physically corroborated by board photos: a 16-pin SOIC (74HC165-class
  package; exact marking illegible) sits on the right button wing with
  parallel traces fanning in from the button contacts.
- The **thumbstick is digital and ganged to direction bits 8–11**
  (measured; diagonals included, e.g. `0x900` = UP+RIGHT). Not analog,
  no second shifter — indistinguishable from the d-pad in software, so
  a joypad shim needs nothing extra.
- Volume wheel is a separate analog path (attenuates speaker output
  directly; works today with no code).
- Speaker: single. Driver-side mono downmix available
  (`AUDSINK_IOCTL_SETDUPLICATE(AUDSINK_PCM_DUPLICATE_MONO)`, works).
- Speaker enable GPIOs (`setUpPins()` in `main_sf2000.c`):
  `PINPAD_R07` low = speaker on; `PINPAD_T07` high. Charging LED:
  `PINPAD_L00`, low = on.
- avsync STC clocks (both IDs) free-run from boot even with no audio
  playing; `avsync_set_stc_ms()` works when called directly.
- **`PINPAD_R05` = LCD backlight gate, not an "AV/LCD switch"** (the
  old `setUpPins()` comment was a mislabel; UniFrog hardware-confirmed):
  GPIO low = backlight ON, high = OFF; muxed to `PWM_2` (`/dev/pwm2`,
  our DTS `pwm@0` already does this) it's the dimming path — don't flip
  back to GPIO while PWM dimming is active. Fits our device (LCD lit
  with R05 low).
- **A/V jack (2.5 mm) = analog composite + audio.** CVBS out supported
  (`DIS_DAC_CVBS`, DTS `cvbs-output=<1>`+`tvtype`); UniFrog's working
  recipe: `/dev/dis` → `DIS_UNREGISTER_DAC` existing SD CVBS DAC →
  `DIS_SET_TVSYS` (`DIS_TYPE_SD`, `TV_NTSC`/`TV_PAL`, interlaced) →
  `DIS_REGISTER_DAC` CVBS DAC 0. No GPIO switch involved. Not yet
  exercised on our unit.
- **A hardware UART console exists** (the real issue is physical
  access): DTS `uart@1` `okay` + `stdio`, TX on **`PINPAD_R08`**, RX on
  R05 (taken by the backlight). `setUpPins()` leaves R08 alone, so
  console `printf` should be live on R08 at TTL. Derived from DTS/
  pinmux, **unverified**; see the UART lead below. (B210 strings label
  the pins `UART2_TX/RX`; the SDK device is `uart1` — same pads.)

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
6. Volume/mute (UniFrog): `AUDSINK_IOCTL_SET_VOLUME` is unsupported —
   apply `SND_IOCTL_SET_VOLUME`/`SET_MUTE` on **`/dev/sndC0i2so`** even
   while pushing via audsink. Order: configure+unmute DAC first, open
   the amp gate (`R07` low) **last** (gate-first exposes DAC idle
   noise). Speaker route is effectively mono-left; if duplicate-stereo
   ever sounds noisy, their stable route is 1-ch S16 + software mono
   mix at gain 1×.

### Input: shift-register button scan (`avinput_test.c` `shifter_scan()`)

Confirmed on hardware. 12 buttons on a 74HC165-style parallel-load
shift register, two bit-banged pads (`hcuapi/gpio.h`). Per scan:

1. `gpio_configure(PINPAD_L24, GPIO_DIR_OUTPUT)`, drive high (CLK idle;
   register shifts on the 1→0 edge). CLK is shared — reassert each scan.
2. `gpio_configure(PINPAD_L23, GPIO_DIR_OUTPUT)`, drive low, `usleep(4)`
   — parallel-loads the 12 button states (PL).
3. `gpio_configure(PINPAD_L23, GPIO_DIR_INPUT)` — the **same pad** now
   carries the serial output.
4. 12×: `pressed = 1 ^ (gpio_get_input(PINPAD_L23) & 1)` (active-low →
   1=pressed) into bit i; then pulse CLK low, `usleep(2)`, CLK high to
   shift the next bit.

Bit map: 0 R, 1 Y, 2 X, 3 L, 4 A, 5 B, 6 SELECT, 7 START, 8 UP, 9 DOWN,
10 LEFT, 11 RIGHT. Thumbstick shares bits 8–11 (see Hardware facts).
Alternate pads if a future unit differs: X60 uses PL=`PINPAD_L25`;
`PINPAD_L26` is a documented second shifter.

Packaged as the **`sf2000_input`** module (`sf2000_input.{c,h}`):
detached ~60 Hz poll thread, per-bit debounce (`DEBOUNCE_SAMPLES`
consecutive polls to commit). API: `sf2000_input_start()` (idempotent),
`sf2000_input_state()` (debounced held mask),
`sf2000_input_fetch_pressed()`/`_released()` (edges since last call,
cleared on read), `sf2000_input_name(bit)`. State behind a
`pthread_mutex` (port lazily inits `PTHREAD_MUTEX_INITIALIZER`). A shim
polls `state()` per frame → `RETRO_DEVICE_ID_JOYPAD_*`.

### Codebase gotchas (each cost a hardware round — do not relearn)

- **Always pass an explicit 3rd ioctl argument, even for `_IO()` cmds.**
  `file_vioctl()` (nuttx `fs_ioctl.c`) unconditionally does
  `va_arg(ap, unsigned long)`; omitting the arg reads garbage `$a2`
  (MIPS o32) — caused real visible side effects. Also `errno = 0`
  before each call you intend to log; stale errno misleads.
- **`MMZ_FLUSH_CACHE` ioctl is not implemented** (`drivers/mmz/mmz.c`
  errors). Use `cache_flush()`/`cache_invalidate()` from `cpu_func.h`
  directly after CPU writes, before any hardware block reads the memory.
- **`DIS_NOTIFY_VBLANK` is unusable from app context**: deterministic
  `EPERM` regardless of open mode/arg. Use fb0's `FBIO_WAITFORVSYNC`.
- `avsync_pause_stc()` is declared in `avsync.h` but **exported by no
  blob** — calling it breaks the link.
- `AUDSINK_IOCTL_SET_VOLUME` fails EFAULT with both pointer and direct
  arg — **resolved by prior art: unsupported ioctl on this path**; use
  the `/dev/sndC0i2so` `SND_IOCTL_SET_VOLUME`/`SET_MUTE` route (audio
  recipe step 6). Default volume audible; hardware wheel exists.
- **Sub-ms `usleep()` scales with the compile-time CPU clock** (CP0
  based). Latent: if runtime SCPU switching is ever adopted (UniFrog
  runs 198–918 MHz), the shifter scan's `usleep(4)/(2)` pulse widths go
  wrong — UniFrog's input died at 918 MHz until they used a clock-aware
  delay helper. Only bites if we touch SCPU.
- Blob `.a` symbol names are scrambled but **imports and strings are
  not**: `nm --undefined-only` + `strings` on
  `components/prebuilts/sysroot/usr/lib/*.a` is the reconnaissance
  method that produced most closed-blob facts here.
- **Unsafe MIPS32r2 instructions**: HC15xx is r1 with a buggy r2 subset
  (UniFrog) — `seb/seh/wsbh/rdhwr` trap, `rotr/rotrv` silently run as
  logical shifts. Build is r1 (`CONFIG_CPU_MIPS32R1=y`; kernel ships a
  software bswap for the missing `wsbh`), but there's **no explicit
  `-mips32` flag** — ISA rides on the `mips-mti-elf` default (can be r2).
  Guard: `tools/check_forbidden_isa.sh` in CI (`build.yml`) disassembles
  the build and now **gates our code** (`FAIL_ON_OURS=1`). Baseline
  2026-07-14 was clean — none of these mnemonics anywhere, incl. the
  vendor blobs (so HiChip also builds r1). The host `gcc -fsyntax-only`
  can't see this (no codegen).

### Diagnostic-test conventions (no *accessible* UART used today)

- Result channels: the LCD/speaker itself; charging LED blink codes
  (`PINPAD_L00`); fsync'd log at `media/mmcblk0p2/<test>.log`. (A real
  UART TX is configured on `PINPAD_R08` but not yet physically tapped —
  see the UART investigation lead; if confirmed it replaces this loop.)
- One variable per hardware round; make every leg non-fatal so one
  failed subsystem doesn't zero out coverage of the others (learned the
  hard way in avinput round 1).
- Include self-diagnosing data in logs (min/max windows, deltas,
  timings) so a run distinguishes hypotheses without another flash.
- Test selector: `#define RUN_*_TEST` block at the top of
  `main_sf2000.c`; all zero restores stock boot video.
- Host-side syntax check + full-build commands: see `CLAUDE.md` (Build
  section) — stub-include `gcc -fsyntax-only` recipe and `buildSf.sh`.

## Dead ends (do not retry without new information)

### vidsink/viddec raw-frame push — parked after 14 hardware rounds

Goal was `ioctl(vidsink_fd, VIDSINK_DISPLAY_FRAME, &vframe_info)` as the
core's video path. Verdict: **no pushed frame ever reached the panel.**

Residual facts:
- No open-source caller of `VIDSINK_DISPLAY_FRAME` exists in the SDK;
  every vendor path goes through `/dev/viddec` + closed `libffplayer.a`
  (the blob calls vidsink internally). The push ioctl always returns
  `1`/`errno=0` and blocks ~2 s (enqueue → no consumer → timeout →
  drop); `VIDSINK_CHECK_EOS` carries no signal.
- The black→green "output" after `DIS_SET_WIN_ONOFF` was the display
  engine scanning an uninitialized zeroed YCbCr buffer (zero chroma =
  green) — proven by a control run that pushed nothing.
- Bare `VIDDEC_INIT` (minimal MJPEG config) hangs forever.
- Ruled out: cache coherency, scale-rect geometry, buffer identity,
  fd lifetime, `IMG_SHOW_*`/img-effect modes, avsync STC gating.
- Blob layout: `vidsink_init` in `libviddrv_imagedec.a`; avsync
  exported by `libauddrv.a` (STC lives in the audio subsystem).

**Partially explained by UniFrog (2026-07):** real MP4/H.264
decode+display works through `/dev/viddec` — but needs DTS MMZ +
`viddec.kshm_size` reservations (likely why our bare `VIDDEC_INIT`
hung) and `DIS_TYPE_HD` geometry with a 1920×1080 source canvas + dest
rect (`VIDDEC_SET_DISPLAY_RECT`+`DIS_SET_ZOOM`; a 320×240 dest shows a
tiny top-left rectangle). Stays parked: it's a decode path, not a
raw-frame push, and libretro needs neither; reopen for media playback.

### SAR-ADC as the button mechanism — parked after 4 avinput rounds

Hypothesis was: buttons are voltage windows on an ADC resistor ladder
(DTS `adc` node's `adc_ref_voltage = 1890` mV comment,
`STANDBY_SET_WAKEUP_BY_SARADC`). Verdict: **generic-SDK artifacts, not
SF2000-specific** — buttons are the GPIO shift register (confirmed;
Working recipes). Round-5 image (per-read handshake) built, never
flashed.

Residual facts (cost rounds 3–4):
- Ported query driver works mechanically: `CONFIG_SAR_ADC=y` +
  `CONFIG_POLL_ADC=y`, DTS `queryadc0` `okay`; `read("/dev/queryadc0")`
  → one raw `sar_dout` byte; register base = `ADCCTRL` (`kernel/ld.h`).
- In poll mode the SAR does **one conversion then halts** (`sar_dout`
  frozen at 193/196 power-on value). Free-run init alone doesn't
  unfreeze it — the KEY driver's ISR ack of `sar_int_st=1` releases
  each next conversion. Untested in-tree fix: per-read ack-spin-latch
  in `queryadc_read()` (`hc_15xx_query_adc.c`).

Would reopen it: wanting the ADC for what it actually senses — the
battery-level candidate is now corroborated by the B210 design strings
(`XADC8B_IN` near `VBAT1`/`VBAT2`; UniFrog flags the same lead for
battery telemetry). Still unverified on this board.

### Others

- **GPIO button scan (passive)**: no transitions on any of 128 pads —
  residual fact: shift-register outputs are invisible to passive scans;
  you must drive latch+clock (see Working recipes).
- **evdev out of the box**: nothing registers `/dev/input/event0` in
  this build — no key driver compiled, DTS key nodes disabled. Only
  relevant again if we adopt a kernel-side input driver.
- **`DIS_NOTIFY_VBLANK`**, **`MMZ_FLUSH_CACHE`**, **`avsync_pause_stc`**:
  see gotchas above.

## Active investigation(s)

### Hardware UART on `PINPAD_R08` (would replace the flash-and-read-SD loop)

Hypothesis: the serial console is already live and just needs a
physical tap (evidence in Hardware facts — TX on `PINPAD_R08`,
TX-only since R05/RX is the backlight; **unverified**).

Next probe (needs the case opened — deferred until then): locate the
R08 pad/test point, attach a USB-TTL adapter (RX + GND), try 115200
first. Boot text appearing supersedes the LED-code + SD-log workflow.
If R08 isn't reachable: soft-serial over the audio jack (FSK via
audsink → `minimodem`) or a CVBS visual console. No firmware change
worth making until the pad is located.

**No-solder alternative proven by UniFrog: the SDK "file UART"** —
console → `/log.txt` on SD (our `fileuart` node is disabled). Keys:
lazy append after mount, `fsync()`+close per drain, and **seek-to-end
before every append** (HCRTOS FAT `O_APPEND` silently overwrites).

All three shim legs (video, audio, input) are otherwise confirmed on
hardware; their proven sequences live in Working recipes. See Current
state for integration next-steps and Open questions for the 49 Hz-panel-
vs-60 fps-core timing question.

## Reference

- **Prior art — Osaka's RetroArch-on-hcrtos port (found, reviewed
  2026-07):** github.com/bnister (bnister = Osaka, an AmphibiOS
  author). Working driver set, same monolithic-app architecture as
  ours:
  - `bnister/sf2000_hcrtos_RetroArch` branch `sf2000`: drivers —
    `sf2000_gfx.c` (fb0 + hcge stretch-blit, `PHY_ADDR()`, front buffer
    no vsync), `sf2000_audio.c` (`/dev/sndC0i2so`, period 1536×4),
    `sf2000_joypad.c` (shifter scan), `platform_sf2000.c`.
  - `bnister/sf2000_hcrtos` branch `retroarch`: SDK side — RetroArch
    compiled into `apps-sf2000` via `CSRCS`→`obj-y`; `rarch_main` on a
    64 KB-stack pthread; cores link statically (`sf2000_hcrtos_tgbdual`
    example). `sf2000_multicore` = stock-patching lineage. GB300 is a
    sibling device. Community: vonmillhausen.github.io/sf2000.
- **Prior art — UniFrog (found, reviewed 2026-07):**
  github.com/axgdev/UniFrog — an *active, mature* native-hcrtos
  firmware with a MuOS-style frontend and **SD-loaded libretro core
  modules** (own loader + module ABI, `docs/external-core-loading.md`,
  `docs/memory-layout.md`) — the main architectural alternative to our
  static-link plan. Its `docs/` tree is the richest SF2000 hardware
  record found so far (`sf2000-hardware-findings.md`, plus backlight/
  audio/AV/clock/storage notes; fetch raw from the repo as needed).
  Findings already routed into this file: panel retiming (9 MHz →
  66.7 Hz), R05 = backlight + PWM2, audsink-volume answer + amp-gate
  order, CVBS recipe, file-UART logging, viddec DTS reservations,
  usleep clock-scaling gotcha, `XADC8B_IN` battery lead. Not yet mined
  (fetch their `docs/` raw when needed): SCPU 198–918 MHz profiles, GE
  benchmarks (fill ~10× CPU), MIPS32r2-subset toolchain (`seb/rotr`
  broken), wireless-controller RF protocol (MSYSIO bit-bang, full bit
  map), SD bus profiles, 512-byte audio periods cheapest.
- POSIX/threading: FreeRTOS-Plus-POSIX already vendored with a HiChip
  port and enabled (`BR2_PACKAGE_PTHREAD=y`) — pthreads/semaphores/
  timers/mqueues work; no sockets, no full signals. Do not import
  another fork.
- Device nodes: `/dev/fb0` (our video; `hc16xx_fb.c`), `/dev/dis`
  (output stage: 4 hw layers, window on/off, screen info; `O_RDWR`),
  `/dev/audsink` + `/dev/sndC0i2so` (PCM), `/dev/mmz`+`mmz_*()` (DMA
  allocator), `/dev/ge` (2D accel), `/dev/pwm2` (backlight),
  `/dev/queryadc0` (raw SAR-ADC), `/dev/vidsink`+`/dev/viddec` (closed
  decode — parked). Headers: `.../uapi/hcuapi/`.
- Open vs closed: kernel drivers are source; all decode/display-engine/
  audio-DSP internals are prebuilt blobs in `components/prebuilts/
  sysroot/usr/lib/` (`libviddrv*.a`, `libffplayer.a`, `libauddrv.a`,
  `libge.a`). Integrate against ioctl contracts + empirical testing.
- Libretro integration (app code, open): `sf2000_app/retro_shim.{c,h}`
  (frontend bridge), `sf2000_app/retro_test_core.{c,h}` (minimal core +
  `retro_test_run()` harness), `sf2000_app/libretro.h` (vendored from
  libretro-common). Selected by `RUN_RETRO_TEST` in `main_sf2000.c`.
- Pixel formats: `hcuapi/pixfmt.h` re-exports ffmpeg's `AVPixelFormat`
  (`FF_PIX_FMT_*`) plus native `HC_PIX_FMT_*`; fb layer formats in
  `hcuapi/fb.h` (`HCFB_FMT_*`).

## Open questions

1. **49 Hz panel vs ~60 fps cores** — retiming to 9 MHz/≈66.7 Hz is
   **being flashed now** (Current state). Sub-question after it lands:
   exact clock/totals for ≈60 Hz, vs pacing 60 fps cores on 66.7 Hz.
2. ~~`AUDSINK_IOCTL_SET_VOLUME`~~ **Resolved (prior art):** unsupported
   ioctl; use `/dev/sndC0i2so` `SND_IOCTL_SET_VOLUME`/`SET_MUTE`
   (audio recipe step 6). Needs a one-time on-device check.
3. hcge stretch-blit for arbitrary core resolutions → fb0 back buffer
   (keeping our pan+vsync)? UniFrog's presenter combines GE stretch +
   vsync + y-pan, so evidently yes; needs our own on-device check.
4. ~~thumbstick~~ **Resolved:** digital, direction bits 8–11 (Hardware
   facts).
5. What does the SAR-ADC sense here? Battery candidate corroborated
   (`XADC8B_IN`/`VBAT`, Dead ends); unverified.
6. SDL2 port: deferred; sits on the proven fb0/audsink paths.

## History index (full narrative: `git log --follow -p docs/PLATFORM_NOTES.md`)

- vidsink rounds 1–14 (parked): gradient; cache+geometry; window-enable
  → black/green; double-buffer; EOS/img-effect; vblank pacing (EPERM);
  fd-per-push; fresh allocs; IMG_SHOW_NORMAL; avsync falsified +
  2s-block; control run (nothing displayed); VIDDEC_INIT hang.
- fb0: POC ✅ (first try), phase 2 double-buffer+vsync ✅ (49 fps).
- avinput: 1 no input device, audio untested (test-design bug); 2 audio
  ✅ + SAR-ADC hypothesis; 3 query driver ported, value frozen; 4
  free-run init insufficient → per-read ack handshake built.
- Prior-art review (no flash): found Osaka's working RetroArch port →
  buttons are a GPIO shift register; SAR-ADC-as-buttons parked, round-5
  image shelved unflashed; hcge blit + `/dev/sndC0i2so` recipes noted.
- avinput shifter round ✅: shift-register scan confirmed on hardware —
  clean per-button edges, full 12-bit map (bit0 R … bit11 RIGHT), and
  thumbstick shown to be digital + ganged to direction bits 8–11.
  Input leg solved; all three shim legs now proven.
- `sf2000_input` module (no flash yet): scan packaged into a debounced
  ~60 Hz poll-thread with held-mask + edge API; `avinput_test.c`
  refactored to consume it. Pending on-hardware confirmation.
- A/V-jack + UART code review (no flash): found composite (CVBS) out is
  supported and switched to the jack by `PINPAD_R05`; and a real UART1
  console TX is configured on `PINPAD_R08` (R05 = RX, taken by the AV
  switch) — "no UART" corrected to "no accessible UART". UART tap
  deferred until the case is opened to find the R08 pad.
- Board-photo review (no flash): 128 MB RAM confirmed (SK hynix
  H5PS1G63, 1 Gbit DDR), 24 MHz crystal, board rev SF2000_V1.4, and a
  16-pin SOIC shift register spotted on the button wing —
  physical corroboration of the input mechanism.
- UniFrog prior-art review (no flash): panel 49 Hz explained + 9 MHz/
  66.7 Hz retiming answer; R05 = backlight (not AV switch — code
  comment mislabel); audsink-volume mystery resolved (use snd ioctls);
  CVBS recipe; file-UART SD console lead; viddec DTS-reservation
  explanation for the round-14 hang; usleep clock-scaling gotcha.
- Panel-retiming round (flashed next): DTS `output-clock` 8→9
  (6.6→9 MHz), `RUN_FB0_TEST` reused to measure the new refresh.
- libretro shim (no flash): `retro_shim.{c,h}` frontend bridge (fb0/hcge +
  audsink + `sf2000_input`), `retro_test_core.{c,h}` minimal core, vendored
  `libretro.h`; `RUN_RETRO_TEST` selector added. Build wiring automatic via
  `*.c` glob.
- libretro shim build-verified (no flash): devcontainer + `buildSf.sh` succeeded;
  `bisrv.asd` 2.66 MB CRC-valid; `retro_shim`/`retro_test_core` symbols linked;
  MIPS32r1 ISA scan clean; entry `0x80001000`.
- FCEUmm static-link (no flash): vendored `components/libretro-fceumm/` (506
  sources, builds `libfceumm.a`); `retro_main.c` shared harness + `RUN_RETRO_FCEUMM`
  selector; `bisrv.asd` 4.28 MB CRC-valid; MIPS32r1 ISA scan clean. Flashing needs a
  `.nes` at `RETRO_ROM_PATH` (`/mnt/sda1/game.nes`).
