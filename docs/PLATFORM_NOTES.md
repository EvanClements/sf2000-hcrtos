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

**All three shim legs (video, audio, input) are now proven on hardware.**
The next milestone is integration, not discovery.

- ✅ Done: the shift-register scan is packaged as the reusable
  **`sf2000_input`** module (`sf2000_input.{c,h}` in the app) — a ~60 Hz
  detached poll thread with per-bit debounce, exposing held-mask and
  edge-consume accessors (see Working recipes). The threading/debounce
  wrapper is **pending on-hardware confirmation** (the mechanism it wraps
  is already confirmed); `avinput_test.c` now drives it as its exercise.
- Next steps (pick one — see Open questions for the trade-offs):
  1. Resolve the **49 Hz panel vs ~60 fps core** timing question (Open
     question 1) — the one remaining unknown blocking a real core.
  2. Begin libretro core integration proper (static-linked core →
     `retro_run()` → fb0/audsink/`sf2000_input`), following prior art's
     `apps-sf2000` build structure (Reference).

## Hardware facts (all confirmed on device unless noted)

- SoC: HiChip HC15xx (B210), MIPS32r1, monolithic FreeRTOS image — app
  and kernel share one address space; app code may call kernel
  functions directly (`cache_flush()`, `avsync_get_stc_ms()`, …).
  24.000 MHz main crystal beside the SoC (read from board photos).
- RAM: **128 MB confirmed** — discrete SK hynix `H5PS1G63`-family DDR
  (1 Gbit) next to the SoC, part marking read from board photos.
  `mmz0` reserved zone ≈41 MB; general heap ≈86 MB (DTS-derived).
- Board: silkscreen **`SF2000_V1.4`**, batch code `1523` (board photos).
- Panel: ST7789V2, native 320×240 @ RGB565, **real refresh ≈49 Hz**
  (measured via vsync-locked flip loop: 49.0–49.2 fps, ±5 ms over 35
  windows). Not 60 Hz.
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
- **A/V jack (2.5 mm) = analog composite video + audio.** Composite
  (CVBS) out is supported and configured: `DIS_DAC_CVBS` (`dis.h`),
  DTS `cvbs-output = <1>` + `tvtype` (`sf2000_min.dts`). The display
  path is switched to the jack by the **AV/LCD GPIO** `PINPAD_R05`
  (`setUpPins()`: low = AV, high = LCD). Derived from source/DTS; not
  yet exercised on device.
- **A hardware UART console exists** (contra the old "no UART"
  assumption — the issue is physical access, not absence): DTS `uart@1`
  `okay` + `stdio`, TX on **`PINPAD_R08`**, RX on `PINPAD_R05` (but R05
  is taken by the AV/LCD switch). `setUpPins()` leaves R08 alone, so
  console `printf` should be live on R08 at TTL. Derived from
  DTS/pinmux/`setUpPins()`, **unverified**; see the UART lead below.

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

Packaged as the **`sf2000_input`** module (`sf2000_input.{c,h}`): a
detached ~60 Hz poll thread owns the scan and debounces per-bit
(`DEBOUNCE_SAMPLES` consecutive polls to commit a change). API:
`sf2000_input_start()` (idempotent, spawns the thread),
`sf2000_input_state()` (current debounced held mask),
`sf2000_input_fetch_pressed()`/`_released()` (rising/falling edges since
last call, cleared on read), `sf2000_input_name(bit)`. State is behind a
`pthread_mutex` (the port lazily inits `PTHREAD_MUTEX_INITIALIZER` on
first lock). A libretro shim polls `sf2000_input_state()` per frame and
maps bits to `RETRO_DEVICE_ID_JOYPAD_*`.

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

### SAR-ADC as the button mechanism — parked after 4 avinput rounds

Hypothesis was: buttons are voltage windows on a resistor ladder read
by the SAR-ADC (from the DTS `adc` node's `adc_ref_voltage = 1890` mV
"no key pressed" comment and `STANDBY_SET_WAKEUP_BY_SARADC`). Verdict:
**those hints are generic-SDK artifacts, not SF2000-specific** — the
buttons are a GPIO shift register instead (confirmed on hardware; see
Working recipes). Round-5 image (per-read handshake) was built but
never flashed; not worth a cycle.

Residual facts (cost rounds 3–4 — keep):
- The ported query driver stack works mechanically: `CONFIG_SAR_ADC=y`
  + `CONFIG_POLL_ADC=y`, DTS `queryadc0` `status="okay"`,
  `read("/dev/queryadc0")` → one byte raw `sar_dout`; register base =
  `ADCCTRL` linker symbol (`kernel/ld.h`).
- In poll mode the SAR does **one conversion then halts**: `sar_dout`
  frozen at power-on value (193/196, varies per boot). Free-running
  init (`repeat_num=0x07`, `sar_en` held) alone does not unfreeze it;
  the KEY driver's ISR ack of `sar_int_st=1` is what releases each
  next conversion. Untested fix in-tree: per-read ack-spin-latch
  handshake in `queryadc_read()` (`hc_15xx_query_adc.c`).

Would reopen it: the shifter protocol failing on our unit; or wanting
the ADC for whatever it actually senses here (battery level is the
usual candidate — unverified).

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

Hypothesis: a genuine serial console is already live and just needs a
physical tap. Evidence (derived from DTS + HC15xx pinmux + `setUpPins()`,
**not yet confirmed on hardware**): `uart@1` is `okay` and is `stdio`;
its TX is `PINPAD_R08` (`PINMUX_R08_UART1_TX`); `setUpPins()` never
reconfigures R08, so console `printf` output should be transmitting there
at TTL levels. R05 (UART1 RX) is taken over as the AV/LCD switch, so
input isn't available, but TX-only is enough to read boot/debug logs.

Next probe (needs the case opened — deferred until then): locate the R08
pad/test point on the PCB, attach a USB-TTL adapter (RX + GND) and try
common bauds (115200 first). If boot text appears, this supersedes the
LED-code + SD-log workflow for all future rounds. If R08 isn't
reachable, fall back to soft-serial over the audio jack (FSK via audsink
→ `minimodem`) or a visual console over CVBS. Not worth a firmware
change until the pad is located.

All three shim legs (video, audio, input) are otherwise confirmed on
hardware; their proven sequences live in Working recipes. See Current
state for integration next-steps and Open questions for the 49 Hz-panel-
vs-60 fps-core timing question.

## Reference

- **Prior art — Osaka's RetroArch-on-hcrtos port (found, reviewed
  2026-07):** github.com/bnister (bnister = Osaka, an AmphibiOS
  author). Working driver set, same monolithic-app architecture as
  ours:
  - `bnister/sf2000_hcrtos_RetroArch` branch `sf2000` — the RetroArch
    fork. Platform files: `gfx/drivers/sf2000_gfx.c` (fb0 + **hcge
    hardware stretch-blit**: `hcge_open`/`hcge_set_state`/
    `hcge_stretch_blit`/`hcge_engine_sync` from `hcge/ge_api.h`,
    formats `HCGE_DSPF_RGB16/RGB32`, `PHY_ADDR()` on both src and dst,
    `cache_flush(frame, pitch*height)` before blit "fixes artifacts";
    single front buffer, no pan/vsync pacing),
    `audio/drivers/sf2000_audio.c` (**`/dev/sndC0i2so`** raw snd path:
    `SND_IOCTL_HW_PARAMS` S16LE/2ch/`AVSYNC_TYPE_FREERUN`,
    `period_size=1536`, `periods=4`, `SND_IOCTL_AVAIL_MIN=1536`,
    `SND_IOCTL_XFER` + `poll(POLLOUT)` retry, `START`/`DROP`/`HW_FREE`
    — alternative to our proven audsink recipe),
    `input/drivers_joypad/sf2000_joypad.c` (the shift-register scan —
    see Active investigation), `frontend/drivers/platform_sf2000.c`
    (SD paths under `/media/mmcblk0p2/retroarch/`, `FRONTEND_ARCH_MIPS`,
    fake `sysconf()`), `Makefile.sf2000` (+`.salamander`).
  - `bnister/sf2000_hcrtos` branch `retroarch` — SDK side: RetroArch
    compiled **into** the app via `apps-sf2000` (`Makefile.src.rtos`
    includes `RetroArch/Makefile.sf2000` + `cores/Makefile`, collects
    `CSRCS` into `obj-y`; `main.rtos.c` starts `rarch_main(0,NULL,NULL)`
    on a pthread with 64 KB stack after the same `setUpPins()` we use).
    Cores link statically (`cores/` dir; `sf2000_hcrtos_tgbdual` is a
    worked example of porting one).
  - `bnister/sf2000_multicore` — the stock-firmware loader lineage
    (madcock/adcockm/kobil pivot). GB300 is a sibling device, same SDK.
  - Community info: vonmillhausen.github.io/sf2000.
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
3. hcge stretch-blit (prior art's scaler, `libge.a` + `hcge/ge_api.h`):
   adopt for arbitrary core resolutions → fb0? Needs on-device test;
   open sub-question whether it can target the *back* buffer so we keep
   our pan+vsync double buffering (prior art blits to the front).
4. ~~What does the thumbstick connect to?~~ **Resolved (measured):**
   digital, ganged to direction bits 8–11; not analog, no second
   shifter. See Hardware facts.
5. What does the SAR-ADC actually sense on this board (battery level?)
   — parked with the driver work (see Dead ends).
6. SDL2 port: deferred; it would sit on exactly the fb0/audsink
   integration already proven, so nothing done so far is wasted.

## History index (full narrative: `git log --follow -p docs/PLATFORM_NOTES.md`)

- vidsink rounds 1–14 (parked): 1 gradient only; 2 cache+geometry; 3
  window-enable → black/green; 4 double-buffer; 5 EOS/img-effect; 6–8
  vblank pacing (EPERM); 9 fd-per-push; 10 fresh allocs (+speaker-noise
  artifact); 11 IMG_SHOW_NORMAL; 12 avsync falsified + 2s-block found;
  13 control run — nothing ever displayed; 14 VIDDEC_INIT hang.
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
