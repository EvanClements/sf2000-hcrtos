# Platform Notes: toward a clean custom firmware

Working notes for building a custom SF2000 firmware capable of running
libretro cores (and other "programs"), as opposed to patching the stock
proprietary firmware (the community's existing "multicore" approach). This
is a living document — update it as findings change or get superseded.

File paths below are repo-relative. A `(full hcrtos only)` tag means the
file belongs to a different app not included in this trimmed repo's build
(see the main `README.md` for why) — go find it in a full upstream hcrtos
checkout if you need to read it.

## Project goal

Build a leaner, from-scratch custom firmware on hcrtos (this repo), rather
than continuing the community's "multicore" approach of patching the stock
proprietary SF2000 firmware. Immediate focus: scope what it takes to get a
libretro core's `video_refresh_cb`/`audio_sample_batch_cb`/input polling
onto real hardware, driven by the existing `hcuapi` device layer.

## Prior art (read before re-deriving any of this from scratch)

- The SF2000 community (via `ignatzdraconis` — the same "Ignatz" credited in
  this repo's lineage) already attempted a full RetroArch port on hcrtos.
  Reported blockers: "the SDK was unfinished and of low quality — core
  features like video and audio drivers were missing," frequent crashes
  with "no useful debugging information," and builds that ran the device
  hot. The effort was **parked**, and the team pivoted to patching the
  stock firmware instead (this became the "multicore" project), reasoning
  that the contractor-built stock firmware already has working audio/video
  drivers.
  Source: [vonmillhausen/sf2000 documentation site](https://vonmillhausen.github.io/sf2000/).
- Our own findings below (see "The video-frame-push gap") suggest the
  "missing drivers" complaint may not mean the drivers don't work — see
  that section. Worth getting the actual `ignatzdraconis` GitLab
  RetroArch-branch code/notes before repeating any of this investigation.
- The "multicore" project (`madcock`/`adcockm`/`kobil` on GitHub) hijacks
  the stock firmware's existing GBA emulator execution shell to run other
  libretro cores, rather than reimplementing a frontend. It's the
  currently-working, currently-used community approach — a fallback if the
  clean-firmware route stalls the way the RetroArch attempt did.
- `GB300` (`nummacway/gb300`, `tzubertowski/gb300_multicore`) is a
  vertical-form-factor sibling device, same lineage/SDK — not a separate
  hardware target.

## POSIX / threading layer — already solved

`components/pthread/source/FreeRTOS-Plus-POSIX/` is AWS's
`Lab-Project-FreeRTOS-POSIX` (same upstream project Infineon's
`freertos-posix` fork also derives from), **already vendored, with a
HiChip-specific port already present**
(`include/portable/hichip/FreeRTOS_POSIX_portable.h`), and **actively
enabled** in the target build (`BR2_PACKAGE_PTHREAD=y` in
`configs/sf2000_min_defconfig`).

Coverage: pthread create/mutex/cond/rwlock/barrier/TLS, POSIX semaphores,
POSIX timers, mqueue (~80% of the POSIX threading API — this is the AWS
project's own stated ceiling, true of any fork of it). Not covered, and out
of scope for this library specifically: sockets (separate FreeRTOS+TCP
territory) and full POSIX signal semantics. File I/O is handled separately
by the vendored NuttX VFS + newlib + `hcuapi`, not by this library.

**Conclusion: do not import Infineon's (or any other) FreeRTOS+POSIX fork.**
It would be strictly redundant and would lose the HiChip port already done
here.

## Video pipeline

### Device nodes and their roles

| Device | Header | Role |
|---|---|---|
| `/dev/fb0` (+ `/dev/fb1`?) | `hcuapi/fb.h` | Per-layer framebuffer: scale, position, brightness/contrast/hue/saturation, palette. `HCFB_MAX_LAYER_NUM = 2`. This is what LVGL renders through (`components/liblvgl/source/lv_drivers/display/fbdev_rtos.c`, `FBDEV_PATH "/dev/fb0"`) — the **UI overlay layer**. |
| `/dev/vidsink` | `hcuapi/vidsink.h` | Generic decoded-frame *sink*: `ioctl(fd, VIDSINK_DISPLAY_FRAME, &vframe_info)` pushes one frame (pixel format, w/h, up to 4 plane pointers + pitches, rotation/mirror, src/dst scale area). This is the **video content layer**, separate from the fb0 UI layer. Also: `VIDSINK_ENABLE_IMG_EFFECT`/`DISABLE_IMG_EFFECT`, `VIDSINK_CHECK_EOS`. |
| `/dev/dis` | `hcuapi/dis.h` | Global display config: aspect mode, TV mode, rotate (`DIS_SET_ASPECT_MODE`, `DIS_SET_ZOOM`). Distinct from both of the above — controls output-stage behavior, not per-frame content. |
| `/dev/mmz` (via `mmz_*()` calls, not necessarily a plain fd) | `hcuapi/mmz.h` | Reserved/DMA-capable memory zone allocator: `mmz_malloc`/`mmz_memalign`/`mmz_zalloc`/`mmz_free`, plus `MMZ_FLUSH_CACHE` for cache coherency. |
| `/dev/viddec` (name `VIDDEC_DEVICE_NAME`) | `hcuapi/viddec.h` | **Not relevant to a libretro core.** This is the *compressed-bitstream* decoder: `VIDDEC_INIT` takes a `struct video_config` (codec ID, extradata, picture size — H.264/MPEG-style init). Decodes compressed video packets into raw frames, which presumably get pushed to `vidsink` internally by the closed blob. A libretro core already has raw rendered pixels, so this whole device is bypassed entirely — no compressed bitstream to decode. |

Config confirmed **active** on the real SF2000 build
(`configs/sf2000_min_defconfig`): `CONFIG_VIDEO_SUPPORT=y`,
`CONFIG_VIDEO_DECODER_SUPPORT=y`, `CONFIG_VIDEO_SINK_SUPPORT=y`,
`CONFIG_AVSYNC_SUPPORT=y`. Disabled (correctly, no HDMI on this device):
`CONFIG_VIDEO_HDMI_TX_SUPPORT`, `CONFIG_VIDEO_VINDVP_SUPPORT`. Also off:
`CONFIG_PQ_SUPPORT` (picture-quality post-processing) — simpler pipeline,
one less thing to worry about.

### `/dev/dis` in more detail — real layer count and a real vsync hook

`hcuapi/dis.h` turns out to be more directly useful than "just aspect
mode/rotate":

- **`enum DIS_LAYER`**: `DIS_LAYER_MAIN`, `DIS_LAYER_AUXP`, `DIS_LAYER_GMAS`,
  `DIS_LAYER_GMAF` — **4 hardware layers**, not 2. (`fb.h`'s
  `HCFB_MAX_LAYER_NUM = 2` is a separate concept — likely just how many
  `/dev/fb*` device nodes exist, each addressing one of these hardware
  layers, not the hardware's total layer capacity.) `DIS_SET_LAYER_ORDER`
  (`struct dis_layer_blend_order`) configures blend/z-order among them.
  This makes "menu overlay on top of running game" look very plausible —
  there's real layer capacity for it, more than initially assumed.
- **`DIS_NOTIFY_VBLANK`** — a real vsync/vblank notification ioctl exists.
  Directly relevant to the open question about `VIDSINK_DISPLAY_FRAME`'s
  timing contract: a sensible core loop is probably "wait for
  `DIS_NOTIFY_VBLANK`, then push the next frame," rather than pushing frames
  as fast as possible and hoping for the best.
- **`DIS_GET_DISPLAY_INFO`** (`struct display_info`) returns raw buffer
  addresses (`mf_buf`, `y_buf`, `c_buf`) and sizes for a given layer, plus
  `pic_width`/`pic_height`/`rotate_mode`/`status`. This hints at a possible
  **alternate integration path**: querying/writing the display's active
  buffer directly (e.g. via `mmap`) rather than going through
  `VIDSINK_DISPLAY_FRAME` at all. Unconfirmed whether this is actually
  usable that way or just a read-only status/debug query — worth testing
  alongside the main `vidsink` path.
- `DIS_SET_LCD_PARAM` (`struct dis_rgb_timing_param`) configures the same
  RGB panel timing (h/v front/sync/back porch, clock) visible in the board
  DTS — confirms `/dev/dis` is the "physical panel" controller, a third
  distinct concern from `vidsink` (content) and `fb0` (per-layer
  scale/position/color).

Module registration/init sequence lives in
`components/kernel/source/drivers/av/avinit.c` — it's a Kconfig-gated
table (`module_driver(vidsink, vidsink_init, ...)` etc.), not something an
app orchestrates manually. Device nodes just show up at boot if the config
bit is set.

### Pixel formats

`hcuapi/pixfmt.h` re-exports ffmpeg's `AVPixelFormat` enum wholesale as
`enum FFPixelFormat` (`FF_PIX_FMT_*`) — this is what `vframe_info.pixfmt`
takes. Also defines a second, HiChip-native `hc_pixelformat_e`
(`HC_PIX_FMT_*`) used elsewhere (display-engine/GE-level configs, not
`vframe_info`).

Relevant mappings for a libretro core's `retro_pixel_format`:
- `RETRO_PIXEL_FORMAT_RGB565` → `FF_PIX_FMT_RGB565` (`FF_PIX_FMT_RGB565LE`
  on this little-endian target)
- `RETRO_PIXEL_FORMAT_XRGB8888` → `FF_PIX_FMT_0RGB32` (check endianness
  mapping carefully — ffmpeg's `RGB32`-family macros are endian-swapped by
  design, see `pixfmt.h`'s `FF_PIX_FMT_NE()` macro)
- `RETRO_PIXEL_FORMAT_0RGB1555` → `FF_PIX_FMT_RGB555LE`

The LCD panel itself (`ST7789V2`, per `sf2000_min.dts`) is native
**320×240 @ 16bpp**. `fb0`'s DTS node confirms this exactly:
`bits_per_pixel = 16; xres = 320; yres = 240;` — i.e., RGB565 is the
"free" format requiring no conversion for on-screen output. Whether
`vidsink`'s internal scaler/blitter (closed-source, see below) also wants
RGB565 specifically for zero-copy, or converts server-side regardless,
is unconfirmed — see open questions.

### Memory layout (from `board/hc15xx/common/dts/sf2000_min.dts`)

- `CONFIG_MEMORY_SIZE = 0x08000000` → **128 MB total RAM**.
- One `mmz0` reserved zone exists (`HCRTOS_MMZ0_OFFSET`/`_SIZE`,
  `blocklog = 12` i.e. 4 KB blocks), sized by macros combining AVC (H.264)
  decode buffers (`MAX_WIDTH=2160, MAX_HEIGHT=1088`, up to
  `MAX_TOTAL_FB_NUM=10` reference frames), motion-vector storage, and
  (since `CONFIG_DUAL_OUTPUT_SUPPORT=1`) a VC framebuffer. Back-of-envelope
  from the macros: **mmz0 ≈ 41–42 MB**, leaving
  `HCRTOS_SYSMEM_SIZE = CONFIG_MEMORY_SIZE - HCRTOS_MMZ0_SIZE` ≈ **~86 MB**
  for the general system heap (FreeRTOS + apps + ffmpeg + everything else).
  These are DTS-macro-derived estimates, not runtime-measured — verify on
  real hardware before relying on them for allocator sizing.
- `fb0`'s own backing buffer is **not** mmz0-backed:
  `buffer-source = "system"` (plain heap `malloc`, not
  `mmz0`) — contrary to an earlier assumption in this investigation that
  all frame-facing buffers must be mmz-allocated. `extra-buffer-size =
  0x9CA000` (~10.2 MB) is reserved on top for fb0.
  **Open question**: does `vidsink`'s per-frame `pixels[]` buffers (supplied
  fresh by the caller on each `VIDSINK_DISPLAY_FRAME` call, unlike fb0's
  driver-owned backing store) need to come from `mmz0` specifically, or is
  plain heap memory acceptable there too? Not yet confirmed either way —
  worth an empirical test before assuming.

### The video-frame-push gap

**Correction to an earlier claim in this investigation**: `apps-hcdemo`'s
`hdmi_in/hdmi_rx.c` does **not** call `VIDSINK_DISPLAY_FRAME` — it uses a
*hardware-level* routing bypass (`HDMI_RX_SET_VIDEO_DATA_PATH` with
`HDMI_RX_VIDEO_TO_DE`), which feeds the display engine directly from the
HDMI capture block without any CPU-driven frame copy. That's not usable as
a reference for a libretro core (which needs to push CPU-resident frames
each turn), and it was a false lead from a grep match on the file's
*audio* code (`AUDSINK_IOCTL_XFER`), not its video code.

**Searched the entire tree for real, exact `VIDSINK_DISPLAY_FRAME` callers:
there are none.** Every application-level file that references `vidsink`
only toggles `VIDSINK_ENABLE_IMG_EFFECT`/`DISABLE_IMG_EFFECT` (a picture
transition effect), e.g. `components/hccast/source/common/hccast_media.c`
`(full hcrtos only)` and `components/hc-examples/source/ffplayer_examples.c`
`(full hcrtos only)`. The actual per-frame push, for every normal
video-playback code path in this SDK, happens **entirely inside the
closed-source `libffplayer.a`/`libviddrv.a`** (see below) — there is no
open-source reference implementation of the core call pattern anywhere in
this tree.

This reframes the abandoned RetroArch attempt's "video and audio drivers
were missing" complaint: `audsink`'s raw-PCM-push pattern *does* have a
real, working, source-visible example
(`hrx_snd_mix()` in `apps-hcdemo/.../hdmi_rx.c` `(full hcrtos only)` — open
`/dev/audsink`, `AUDSINK_IOCTL_INIT`, loop `AUDSINK_IOCTL_XFER` with
`poll(POLLOUT)` backpressure when it returns not-ready). But **no
equivalent exists for video**. Whoever attempted RetroArch before us likely
had to reverse-engineer `VIDSINK_DISPLAY_FRAME`'s real calling convention
from the header alone too, with only the closed blob's behavior (crashes,
no debug info) to learn from. This is the single riskiest unknown in the
whole plan — budget real hardware-testing time for it, and don't assume
the header contract is the complete story (alignment requirements, timing
constraints, and buffer-source expectations could all be undocumented
outside the closed blob).

### Binary reconnaissance: what the closed blobs' import tables reveal

The closed blobs' *internal* symbol names are deliberately obfuscated
(random strings like `ikFwofTeYyaMmZlSDDJxmXJUZdwKubUw` — presumably by
whatever `build/tools/hcprecomp2` does as part of HiChip's own build
pipeline before shipping the SDK). Their linkable entry points
(`vidsink_init`, `audsink_driver_init`) stay readable, since the linker
needs to resolve them by name. But the *imports* — external functions
these blobs call out to — are never obfuscated, since they're resolved
against other libraries at link time. Dumping those with
`mips-mti-elf-nm --undefined-only <lib.a> | grep -v <scrambled-name-pattern>`
gives real, confirmed architectural facts without needing to decompile
anything:

- `vidsink_init` actually lives in **`libviddrv_imagedec.a`**, not
  `libviddrv.a` — it's bundled together with `decv_select_h264_decoder`,
  `jpeg_enc_*`, and `mpeg2_drv_isr`. **Vidsink is not an isolated generic
  frame sink** — it's part of the same library as codec-selection/JPEG
  logic, which raises the possibility of implicit shared state or
  decode-pipeline assumptions baked into what looks like a generic
  "push a frame" call. Worth testing whether a bare `VIDSINK_DISPLAY_FRAME`
  call works with zero other initialization, or whether it silently
  expects some codec-selection state to exist first.
- **`mmz_memalign`/`mmz_free` are real imports of the video path** —
  confirms buffers should very likely be `mmz`-allocated, not plain heap,
  resolving one of the open questions below.
- **DMA and cache management are real, active concerns**: `dma_open`/
  `dma_copy`/`dma_wait`, `hc_osal_cache_flush`/`hc_osal_cache_invalidate`,
  `vPortCacheInvalidate` are all imported. A pushed frame likely goes
  through a hardware DMA transfer, not a plain `memcpy`.
- **It's interrupt-driven** (`VE_INTR` imported) — frame processing may
  complete asynchronously relative to the ioctl call returning, not
  necessarily synchronously-blocking.
- `vidsink_init` also calls into `/dev/dis` directly (`hc_dis_ioctl`,
  `hc_dis_win_mode`) — confirms the `vidsink` → `dis` coupling assumed in
  the device table above.
- On the audio side (`libauddrv.a`, `audsink_driver_init`):
  - **A resampler is built in** (`resample_process`/`resample_flush`) —
    good news, since a libretro core's native audio rate (e.g. ~32 kHz for
    SNES) won't usually match the hardware's fixed output rate exactly,
    and we won't need to resample ourselves before handing off to
    `audsink`.
  - **Per-format sample conversion routines exist for every PCM depth**
    (`audsink_copy_s16`/`_s24`/`_s32`/`_u8`/etc.) — the driver really does
    handle format conversion internally, not just per the header's stated
    intent.
  - The registration API (`snd_soc_register_card`/`_dai`/`_platform`) is
    modeled directly on **Linux ALSA SoC (ASoC)** naming conventions —
    useful if anyone on the project has Linux sound-driver background.
  - `poll_setup`/`poll_wait`/`__pollwait` confirm `poll()` backpressure
    (as used in the `hrx_snd_mix()` reference example) is a real,
    driver-native mechanism, not just an app-level convention.
  - Cache management again present (`vPortCacheFlush`).

### Binary reconnaissance, part 2: embedded source paths and debug strings

`strings` on the `.a` (not just `nm`) surfaces more: even though the
*compiled symbol names* are scrambled, the compiler's own
`-ffunction-sections`/debug metadata still embeds the **real, original
section/function name** (e.g. `.rodata.vidsink_init.str1.4`), and the
build embedded full **original source file paths** as literal strings
(likely from `__FILE__`/assert macros — the same phenomenon we exploited
to reproduce byte-identical builds when trimming this repo). This
reconstructs HiChip's actual internal source layout for this plugin
group:

```
plugins/imagedec/
├── image_dec/           (still-image decode: imagedec_bmp.c, imagedec_dedrv.c, imagedec_transcode.c)
├── image_effect/         (imagedec_common.c, imagedec_dma.c, imagedec_show.c, imagedec_trans.c)
├── libmjpgdec/            (motion-JPEG codec: viddec_mjpg_{dec,de,scaler,queue,surface,frm_mgr,mem,reg,parse,stream}.c)
└── vidsink/
    └── vidsink.c          (vidsink_init lives here)
```

`vidsink.c` sits as a **peer** to `image_dec`/`image_effect`/`libmjpgdec`
within an "imagedec" (image decoder) plugin group — not a standalone
module. Read literally, this whole plugin group was likely built
originally for still-image/thumbnail display (camera/photo-frame-style
products) and `vidsink.c` is the shared "put a decoded frame on screen"
logic that the H.264/general video path (`decv_select_h264_decoder`,
also in this same `.a`, see above) reuses. That's good news for a
libretro core's purposes — a core's rendered frame is just another
"frame producer" analogous to these — but the shared-plugin-group
structure also means `vidsink_init` may assume some global state normally
set up by whichever decoder subsystem happens to run first, which the
header alone can't tell us.

Debug/format strings recovered (survive symbol scrambling since string
literals generally aren't obfuscated):

- `free_memory_size = 0x%lx frame_num=%ld` — strongly suggests an
  **internal, bounded frame-buffer pool** (tracking free size and a frame
  count), not "any `mmz`-allocated pointer the caller hands in." This
  lines up with the DTS's `MAX_TOTAL_FB_NUM = 10` frame-buffer budget
  baked into the `mmz0` sizing math (see Memory layout, above). **Open
  question sharpened, not resolved**: does the caller need to
  request/obtain a buffer *from* this pool (via some other, not-yet-found
  API) rather than just `mmz_memalign`-ing its own and pointing
  `vframe_info.pixels[0]` at it?
- `Show mode fail %d` — an ioctl/call can fail with a mode-related error
  code; `vframe_info.mode` (`enum IMG_DIS_MODE`) is very likely what this
  refers to.
- `scan_type=%d v_scale=%d h_scale=%d` and `%s en:%d h::%d v:%d` — internal
  scan-type (progressive/interlaced?) and scale-factor debug prints,
  consistent with `vframe_info`'s `src_area`/`dst_area` scaling fields.

### Open source vs. closed source boundary

The actual silicon-facing driver code is **prebuilt, closed-source vendor
blobs** in `components/prebuilts/`:

- `libviddrv.a` + per-codec decode libs (`libviddrv_h264dec.a`,
  `_mpeg2dec`, `_mpeg4dec`, `_vc1dec`, `_vp8dec`, `_imagedec`, `_hdmirx`)
- `libge.a` (2D graphics/blit/scale engine)
- `libffplayer.a` (the whole `hcplayer`/`ffplayer.h` high-level player —
  header-only in-tree: `components/prebuilts/sysroot/usr/include/ffplayer.h`)
- Audio-side equivalents: `libauddrv.a`, `libauddsp.a`, `lib3a.a` (AEC/AGC/ANS)

**Practical implication**: this is integration work against a fixed ioctl
contract, not driver bring-up / register-level reverse engineering. Good
news for scope; bad news in that we can't fix bugs inside the blob if we
hit any, and we can't confirm behavior beyond what the header documents and
what we test empirically.

What *is* open source and readable: `components/kernel/source/drivers/av/avinit.c`
(module registration/init sequencing), `components/kernel/source/drivers/video/fb.c`
(the fb0 layer driver — kernel side), the whole `hcuapi/*.h` ioctl contract,
and the DTS board description.

## Audio pipeline

### Device nodes

| Device | Header | Role |
|---|---|---|
| `/dev/audsink` | `hcuapi/audsink.h` | Raw PCM/bitstream push, decode-agnostic. `AUDSINK_IOCTL_INIT` (buffer size, output device bitmask `AUDSINK_SND_DEVBIT_{I2SO,PCMO,SPO,DDP_SPO}`, `AVSYNC_TYPE_*` sync mode, `struct snd_pcm_params`) then `AUDSINK_IOCTL_XFER` (`struct audsink_xfer { data, frames, pitch, tstamp_ms }`) per batch. Also: `_PAUSE`/`_RESUME`/`_DRAIN`/`_FLUSH`/`_DROP`/`_SET_VOLUME`/`_DELAY` (returns `snd_pcm_uframes_t` of buffered latency). |
| `/dev/snd*` (e.g. `/dev/sndC1spin`) | `hcuapi/snd.h` | Lower-level PCM device access (`SND_IOCTL_HW_PARAMS`, `SND_IOCTL_XFER`, EQ/twotone/LR-balance controls). `audsink` appears to be the higher-level, sync-aware wrapper most apps should use instead of talking to `/dev/snd*` directly. |

Confirmed active: `CONFIG_AUDIO_I2SO_SUPPORT=y` (I2S output — matches the
DTS's I2S + PWM-DAC audio path). `CONFIG_AUDIO_PCMO_SUPPORT` is **not**
set.

### Formats

`snd.h`'s `SND_PCM_FORMAT_*` covers the usual PCM depths/signedness
(S8/U8/S16/S24/S32, float, a-law/mu-law, ADPCM, etc.) — `SND_PCM_FORMAT_S16`
is the obvious target for a libretro core's 16-bit stereo audio.
`struct snd_pcm_params` also carries `period_size`/`periods`
(dmabuf size = channels × period_size × periods) and a `start_threshold`
(number of periods buffered before auto-starting playback) — both will need
tuning against whatever latency a given core's audio batching produces.

### Reference example — this one exists and works

`hrx_snd_mix()` in `apps-hcdemo/.../hdmi_in/hdmi_rx.c` `(full hcrtos only)`
is a complete, working, source-visible example of the exact pattern needed
for `audio_sample_batch_cb`:

```c
// open once, init once:
fd = open("/dev/audsink", O_RDWR);
ioctl(fd, AUDSINK_IOCTL_INIT, &cfg);   // struct audsink_init_params

// per audio batch:
struct audsink_xfer xfer = { .data = buf, .frames = n, .tstamp_ms = pts };
struct pollfd pfd = { .fd = fd, .events = POLLOUT | POLLWRNORM };
do {
    ret = ioctl(fd, AUDSINK_IOCTL_XFER, &xfer);
    if (ret < 0) poll(&pfd, 1, 100);   // backpressure: buffer's full, wait
} while (ret < 0);
```

(Simplified from the real code, which also chunks large transfers at
`MAX_TRANSFER_SIZE` and advances the data pointer/timestamp between
chunks — see the source for the full loop.)

## Roadmap

- ~~**Now**: scope the video-frame-push integration via `/dev/vidsink`.~~
  **Done — outcome: vidsink/viddec path parked after 14 hardware rounds
  (closed-blob machinery, see the investigation log below); video output
  is instead CONFIRMED WORKING through the open-source fb0 path**
  (320×240 RGB565, mmap + cache_flush — see the fb0 sections below).
- ~~**Now**: fb0 phase 2 — double-buffered `FBIOPAN_DISPLAY` +
  `FBIO_WAITFORVSYNC` animation with FPS measurement.~~ **Done —
  confirmed on hardware: steady 49.0–49.2 fps, tear-free, pan+vsync
  both real. Video output leg complete.** (Note: panel refresh is
  ~49 Hz, not 60 — see the phase-2 section for the 60 fps-core pacing
  question this raises.)
- ~~**Now**: audio via `audsink`.~~ **Done — confirmed on hardware:
  tone audible, ring buffer steady, backpressure pacing correct (see the
  avinput round-2 section below).** Two of three shim legs (video +
  audio) now proven.
- **Now**: input via SAR-ADC. Diagnosed on hardware — the SF2000's
  buttons + thumbstick are a **SAR-ADC resistor ladder, not GPIOs**.
  Driver now ported + enabled: `CONFIG_SAR_ADC`/`CONFIG_POLL_ADC`,
  `queryadc0` DTS node on, avinput reads `/dev/queryadc0` to discover
  the button→voltage map (avinput round-3 section below). Awaiting the
  hardware test.
- **Later, explicitly deferred, not forgotten**: an SDL2 port. SDL2's
  backend model (`SDL_VideoDevice`/`SDL_AudioDevice`) would need this exact
  same fb0/`audsink` integration underneath — whichever of
  {direct libretro shim, SDL port} gets built first, the other becomes a
  thinner adapter on top of the same driver-integration work. Nothing done
  now is wasted either way.

## First real-hardware result (vidsink_test.c, round 1)

Ran the diagnostic from "The video-frame-push gap" on actual SF2000
hardware. Result: the charging LED went solid (main loop reached, at least
one `VIDSINK_DISPLAY_FRAME` call returned), but the LCD showed a smooth,
continuous rainbow-banded gradient rectangle instead of the intended solid
red/green/blue/white cycling. Two findings came out of chasing this:

- **`MMZ_FLUSH_CACHE` is a dead end in this build.** `hcuapi/mmz.h` declares
  the ioctl, but `components/kernel/source/drivers/mmz/mmz.c`'s `mmz_ioctl()`
  never implements that `case` — it falls through to the default
  "unsupported" branch (`ret = -1`). Since this is a monolithic RTOS image
  (app code and kernel code link into one binary, no separate address
  space), the correct move is calling the kernel's own `cache_flush()`/
  `cache_invalidate()` (`cpu_func.h`) directly on the `mmz`-backed buffer
  before the ioctl — exactly the pattern `components/liblvgl/.../hcge/
  lv_gpu_hichip.h`'s `cacheflush()` macro already uses for the GE hardware
  block, for the identical reason (CPU writes need to be evicted from
  D-cache before other hardware reads the same physical memory). Added to
  `vidsink_test.c`.
- **The zeroed `src_area`/`dst_area` assumption is now suspect.** The
  gradient's shape — smooth interpolated color bands, not blocky/scrambled
  leftover framebuffer content — is the textbook signature of a scaler
  stretching a degenerate (0×0) source rectangle across the full
  destination, rather than reading the actual 320×240 solid-color buffer.
  `vidsink_test.c` previously left both `av_area` structs zeroed on the
  assumption that `preview_enable = false` makes them unused; that
  assumption is now the leading suspect. Changed the test to set both
  explicitly to the full frame rect and re-test.

The SD card log (`media/mmcblk0p2/vidsink_test.log`) settled the "did the
ioctl even succeed" question: every single push (13 in a row, colors
cycling correctly through red/green/blue/white) logged `ret=1 errno=0` —
consistently non-negative with no errno set, i.e. `VIDSINK_DISPLAY_FRAME`
is not failing outright. That rules out an outright call rejection and
confirms the remaining problem is downstream of a "successful" call —
exactly the two hypotheses above (cache coherency, degenerate scale
rect). Notably, `framebuf` is allocated once outside the loop and
overwritten in place each iteration; if the writes never reach DRAM before
the hardware reads it, the hardware would see the same stale memory
contents on every push regardless of which color was actually written,
matching a gradient that doesn't visibly change between pushes despite the
log showing the color argument cycling correctly. Round 2 (both fixes
above applied) is the next real-hardware test.

## Round 2 result: same gradient, same ret=1/errno=0 — wrong layer, not wrong data

Round 2 (cache flush + explicit `src_area`/`dst_area`) changed **nothing**:
identical gradient, identical `ret=1 errno=0` on every push. Two
independent, well-motivated content/geometry fixes having zero visible
effect is itself the important data point — it means the bug isn't in the
pushed buffer at all, it's further upstream: `vidsink_init` (per the
binary-recon notes above) calls into `/dev/dis` itself, but nothing
guarantees the specific hardware window/layer it targets is actually
switched on for display.

Found a real, working, source-visible example of exactly that switch:
`api_dis_show_onoff()` in `components/applications/apps-sf2000/source/
sf2000_app/com_api.c` opens `/dev/dis` and issues `DIS_SET_WIN_ONOFF`
(`struct dis_win_onoff { distype, layer, on }`) for `distype=DIS_TYPE_HD,
layer=DIS_LAYER_MAIN`. Searched every caller of it: only ever invoked with
`on=false`, during standby-entry (`api_system_standby()`) — never
explicitly turned on anywhere in app code. That means the normal boot path
(LVGL/`fb0` init, or logo playback) is expected to be what turns it on,
and `vidsink_test_run()` skips all of that by design (it runs in place of
`playVideo()`, before `api_lvgl_init()`). `DIS_TYPE_HD` is used uniformly
by every other in-tree caller regardless of actual panel resolution
(`fbdev.c`, `fbdev_rtos.c`, `showlogo.c`, `keystone_sw_fix.c` all use it
for this same 320×240 panel) — it's a logical output-path selector, not
tied to physical resolution.

Added an explicit `DIS_SET_WIN_ONOFF(DIS_TYPE_HD, DIS_LAYER_MAIN, on=true)`
call to `vidsink_test.c`, opening `/dev/dis` right after `/dev/vidsink`,
before the push loop starts. Round 3 is the next real-hardware test.

## Round 3 result: real content finally, but it freezes on the second frame

Round 3 (`DIS_SET_WIN_ONOFF`) was the first real behavior change on
hardware: gradient, then a black frame, then a solid green frame — which
then stuck forever. The log still showed the color argument cycling
correctly through red/green/blue/white with `ret=1 errno=0` on every push,
so the app-level loop kept running and kept calling
`VIDSINK_DISPLAY_FRAME` successfully by its own contract; the panel just
stopped updating after the second frame actually landed.

The likely cause: the single `framebuf` allocated in `vidsink_test_run()`
was reused (overwritten in place) for every push, so `vf.pixels[0]` was
the literal same pointer on every single call — only the bytes at that
address differed between iterations. Per the binary-recon notes above,
`vidsink.c`'s plugin group (`imagedec`) was originally built for
still-image/thumbnail display, where "push once to one static buffer" is
the natural usage pattern. It's plausible the driver keys "is this a new
frame" off the incoming pointer/struct fields rather than diffing memory
contents, latches onto an address once, and stops re-scanning it on
subsequent calls that look structurally identical — explaining a freeze on
whatever content happened to be at that address when the driver last
actually looked, regardless of what the app wrote there afterward.

Fix: double-buffer. `vidsink_test.c` now allocates two separate `mmz`
buffers up front and alternates between them every push
(`framebufs[color_idx % NUM_BUFS]`), so every call hands the driver a
genuinely different physical address instead of the same one with
different bytes behind it. Round 4 is the next real-hardware test.

## Round 4 result: double-buffering falsified, freeze is unrelated to buffer identity

Round 4 (double-buffering) reproduced **exactly** the round 3 sequence —
gradient, black, solid green, frozen forever. Identical outcome with two
alternating physical addresses instead of one static one. This falsifies
the "driver dedupes on repeated pointer" hypothesis outright: buffer
identity isn't the variable that matters here. Worth recording as a ruled
out cause, not just a fix that happened to not help.

Two new observations from this run, logged for later even though neither
changes the freeze diagnosis:

- **Distortion in the bottom half of the screen before the gradient
  appears.** This happens before `vidsink_test_run()` does anything at
  all (before `/dev/vidsink` is even opened) — almost certainly a
  boot-time/panel-warmup artifact from an earlier stage (bootloader logo,
  kernel init, or the panel's own power-on transient), not something this
  diagnostic's code path can affect. Out of scope for this investigation
  unless it recurs after the freeze itself is fixed.
- **A more pronounced diagonal pattern while green was filling the
  screen**, more visible than in round 3. Two competing explanations,
  neither confirmed: (a) a real stride/pitch mismatch where the display
  engine scans each row using a different stride than the `640`-byte
  (`TEST_W * 2`) pitch we declare, drifting into adjacent memory —
  plausibly *more* visible now that a second same-sized buffer sits
  adjacent in the `mmz` pool for it to drift into; or (b) ordinary panel
  dithering/column-inversion, which commonly shows up as diagonal or
  checkerboard banding specifically on flat, fully-saturated colors like
  pure green, and would be a harmless hardware characteristic rather than
  a bug. Not chasing this yet — it's much easier to characterize once
  frames are actually updating continuously instead of being frozen on
  one sample.

The freeze itself always lands on the same *position* in the sequence —
color index 1 (green), never index 2 or 3 — across both single- and
double-buffer rounds. That's consistent with the pipeline accepting
(`ret=1 errno=0`) and fully processing exactly the first couple of pushes
and then stalling internally, rather than anything content- or
address-dependent. Two remaining candidates, both cheap to test and
previously unused API surface:

- `VIDSINK_ENABLE_IMG_EFFECT` / `VIDSINK_DISABLE_IMG_EFFECT` — a *global*
  transition-effect toggle on `/dev/vidsink`, separate from the
  per-frame `img_effect` field this test already zeroes
  (`IMG_SHOW_NULL`). If some prior init left this switched on, vidsink
  may be treating our pushes as steps of an animated transition
  (fade/slide/shutter) rather than independent static frames — and a
  transition state machine stalling after its first couple of steps would
  look exactly like what we're seeing. Added an explicit
  `VIDSINK_DISABLE_IMG_EFFECT` call right after opening `/dev/vidsink`,
  before anything else.
- `VIDSINK_CHECK_EOS` — added as a read-only diagnostic (logged every
  push, no behavior change) to see whether the driver's own idea of
  "end of stream" flips around the same point the panel stops updating,
  which would confirm the stall is driver-side rather than our pushes
  silently going nowhere.

Also fixed a logging bug while in there: the `DIS_SET_WIN_ONOFF` log line
never reset `errno` before that ioctl call (unlike the main push loop,
which does), so the `errno=2` seen in the round-4 log was very likely
stale from an earlier syscall, not something that ioctl actually set —
`ret=0` (real success for that ioctl's convention) is what to trust from
that log line. Now resets `errno = 0` immediately before the call like
everywhere else.

Round 5 is the next real-hardware test.

## Round 5 result: EOS/img_effect ruled out, ioctl status is blind to the stall

Round 5 changed nothing visually — identical gradient/black/green/frozen
sequence, confirmed by direct comparison against rounds 3/4. The log
(57 pushes over ~114 seconds) is the more important result: every single
push logged `ret=1 errno=0 eos_ret=0 eos=0`, and `VIDSINK_DISABLE_IMG_EFFECT`
/ `DIS_SET_WIN_ONOFF` both logged clean `ret=0 errno=0`. Two things this
rules out:

- **`VIDSINK_DISABLE_IMG_EFFECT` wasn't the fix.** It's called, it
  succeeds, the freeze is unchanged.
- **`VIDSINK_CHECK_EOS` carries no signal.** It's flat `0` for all 57
  pushes — the driver's own end-of-stream flag never flips, whether the
  push visibly landed (the first one or two) or vanished into the stall
  (the following 55).

The bigger takeaway: **the ioctl layer cannot distinguish the push that
worked from the pushes that didn't.** `ret`/`errno`/`eos` are bit-for-bit
identical across all 57 calls. Whatever is actually stalling is invisible
to every status this driver reports back to userspace — four rounds of
content/geometry/buffer-identity/effect-toggle changes have now been
tried and falsified without shifting this. That argues for looking one
level up from vidsink's own accounting, rather than more vidsink ioctl
parameters.

One old open question fits that description and had never actually been
tried: *"What's the right way to pace frame pushes — free-run as fast as
possible, or gate on something? `DIS_NOTIFY_VBLANK` exists, suggesting
'wait for vblank, then push' is the intended pattern."* Combined with the
binary-recon finding that vidsink is interrupt-driven (`VE_INTR` import) —
frame completion may not be synchronous with the ioctl call returning —
it's plausible vidsink's internal queue/commit step only advances when
something actually drains a vblank event, and a caller that free-runs on
`sleep()` without ever touching `DIS_NOTIFY_VBLANK` leaves that mechanism
completely idle after whatever initially primes it.

Round 6: keep the `/dev/dis` fd open (previously closed right after the
window-enable call) and call `DIS_NOTIFY_VBLANK` once per loop iteration,
logging its `ret`/`errno` and measured elapsed time. The elapsed-time
measurement matters independent of any other result: if the call returns
instantly, it's not actually blocking on vsync and this whole theory is
wrong fast; if it blocks for roughly one panel refresh period, that's
real evidence frame delivery is meant to be paced by it.

## Round 6 result: DIS_NOTIFY_VBLANK failed every call — and why, in our own code

Same gradient → black → green → frozen sequence again, so vblank pacing
as attempted didn't fix anything — but `DIS_NOTIFY_VBLANK` itself never
actually worked: every single call logged `ret=-1 errno=1` (EPERM), with a
suspiciously consistent ~11ms elapsed rather than an instant rejection.
User also noted a new symptom: the frozen green now visibly dimmed/
flickered every couple of seconds, roughly matching the loop's per-push
cadence — plausibly a side effect of this failing call itself rather than
evidence of real vsync pacing.

Root cause turned out to be in our own test code, not the hardware:
`ioctl(dis_fd, DIS_NOTIFY_VBLANK)` and `ioctl(fd, VIDSINK_DISABLE_IMG_EFFECT)`
were both called with only two arguments. `int ioctl(int, int, ...)` is a
real variadic function (`sys/ioctl.h`), and the actual dispatch —
`file_vioctl()` in `components/kernel/source/third_party/nuttx/fs/vfs/
fs_ioctl.c` — unconditionally does `va_arg(ap, unsigned long)` for
*every* ioctl, regardless of whether the request code is documented as
taking data (`_IOW`/`_IOR`) or not (`_IO`). Calling a variadic function
without the argument the callee reads via `va_arg` is undefined behavior;
on MIPS o32 that reads whatever garbage happens to be sitting in `$a2` at
the call site. `VIDSINK_DISABLE_IMG_EFFECT`'s handler apparently ignores
that argument (it returned clean `ret=0` both times regardless), but
`llav_dis`'s handler for `DIS_NOTIFY_VBLANK` (`components/kernel/source/
drivers/av/avinit.c` registers it as `llav_dis_init`, closed-source —
no `dis.c` exists in this tree) evidently does inspect it, and
consistently-garbage `$a2` read as a permission failure. The ~11ms delay
before returning EPERM is still unexplained (a real, useful signal to
watch once the argument is fixed — does it change or disappear?).

Fixed both call sites to pass an explicit `0` third argument. Round 7 is
the next real-hardware test — the open question is whether
`DIS_NOTIFY_VBLANK` actually succeeds now, and if so, whether pacing
pushes on it (rather than free-running on `sleep()`) is what the freeze
was waiting on all along.

## Round 7 result: garbage argument confirmed real, but wasn't the actual cause of EPERM

Passing the explicit `0` argument made the visible flicker go away —
confirms the missing-vararg bug from round 6 was real and worth fixing —
but `DIS_NOTIFY_VBLANK` still failed with the exact same `ret=-1 errno=1`
(EPERM) on every one of 38 calls, still at a consistent ~11ms. So the
argument value was never what was being rejected; something else about
the call is denied outright, deterministically.

Found a likely candidate by checking every other real `/dev/dis` caller
in the tree: `fbdev.c` (×2), `fbdev_rtos.c`, `keystone_sw_fix.c`,
`showlogo.c`, and `com_api.c`'s own `DIS_SET_ZOOM`-adjacent caller all
open it `O_RDWR`. The one `O_WRONLY` outlier is `api_dis_show_onoff()` —
the very function this test's `/dev/dis` open was modeled on in round 3 —
and that function only ever issues `DIS_SET_WIN_ONOFF`, a one-shot "set"
call, never a blocking wait/notify. `DIS_NOTIFY_VBLANK` is conceptually
the opposite: a read-side wait for an event. Switched the open call to
`O_RDWR` for round 8.

## Round 8 result: O_RDWR made no difference either — DIS_NOTIFY_VBLANK abandoned for now

Identical outcome: same gradient → black → green → frozen sequence, and
`DIS_NOTIFY_VBLANK` still failed with the exact same `ret=-1 errno=1`
elapsed_ms=11 on all 38 calls, bit-for-bit unchanged from round 7. Neither
the ioctl argument (round 7) nor the fd's open mode (round 8) moved this
at all, across two full real-hardware test cycles. Treating
`DIS_NOTIFY_VBLANK` as a dead end for this investigation for now — either
it's not usable from this context at all, or it needs some setup we
haven't found and haven't got more cheap ideas left to try blindly.
Removed it from `vidsink_test.c` (along with the `dis_fd`-stays-open
plumbing it needed) to keep the test focused.

Stepping back: rounds 2, 4, 5, and 6-8 have now ruled out buffer content,
geometry, buffer identity, the img_effect global toggle, and vblank
pacing — none of them budged the freeze off color index 1, and the
vidsink ioctl status (`ret`/`errno`/`eos`) has never once varied between
the push that visibly lands and the ones after it that don't. One thing
has never actually been tested in any round so far: `fd` for
`/dev/vidsink` has stayed open across every single push in the whole
investigation. Binary recon at the very start of this effort found
`vidsink.c`'s plugin group (`imagedec`) was originally built for
still-image/thumbnail display — a domain where the natural usage pattern
is "open the device, show exactly one picture, close it," repeated per
picture, not "open once, stream N pictures through the same fd."

Round 9: open and close `/dev/vidsink` fresh around each individual push
instead of once for the whole run, testing that usage-pattern theory
directly.

## Round 9 result: open/close-per-push had no effect — the freeze is remarkably specific

Identical outcome again: same gradient → black → green → frozen sequence,
same `ret=1 errno=0 eos_ret=0 eos=0` on every push (9 logged this time).
The one-picture-per-open-session theory is falsified — fd lifetime isn't
the variable either.

Worth stating precisely what's now been ruled out and what hasn't,
because the freeze turns out to be more specific than "gets stuck after
two pushes": **across every single round so far — single buffer, double
buffer, fixed or reopened fd — the first color to actually reach the
screen is always green (color index 1), never red (index 0)**, and
nothing ever changes again after that. It isn't "shows the first frame,
then gets stuck repeating it" — the first frame is always silently
skipped, and exactly one specific later frame (always the second one
pushed) is what latches, permanently.

That pattern — exactly two "slots" worth of hardware update, ever,
regardless of content, address, or calling convention — lines up with a
detail recovered in the very first binary-recon pass and not revisited
since: the debug string `free_memory_size = 0x%lx frame_num=%ld`,
suggesting an internal, bounded frame-buffer pool. Every fix tried so far
(rounds 2, 4, 5, 6-8, 9) has varied *how the ioctl is called* — content,
geometry, buffer address, global flags, fd lifetime — but none of them
have varied *how the underlying mmz allocations are managed*. Round 4's
"double buffering" reused the same two fixed allocations for the entire
run; if vidsink's frame pool is actually tracking distinct mmz
allocations (it imports both `mmz_memalign` *and* `mmz_free`) rather than
just the ioctl calls, then reusing the same two addresses forever would
look identical to it as reusing one — it already has both physical
addresses it will ever see.

Round 10: stop reusing fixed allocations. Free each rotating slot's
buffer and `mmz_memalign` a genuinely fresh one before every push that
reuses that slot, so vidsink receives an allocation it has never seen
before on every single call — closer to what a real decode-then-free
streaming caller would actually do.

## Round 10 result: fresh allocations ruled out too — but the speaker made a new noise

Zero visual change again (5 pushes logged, same flat
`ret=1 errno=0 eos_ret=0 eos=0`). The internal-pool-keyed-on-mmz-
allocations theory is falsified. Reverted the free/realloc churn: besides
not helping, freeing memory an asynchronous engine may still be scanning
is a use-after-free hazard.

The genuinely new data point came from the user's ears, not the log:
**once frozen, a high-pitched noise came from the speaker every couple of
seconds** — i.e. at the push cadence. Round 10 was the first round with
per-push `mmz_free`/`mmz_memalign` churn, and also the first with this
symptom. Most plausible reading: each push triggers real DMA/display-
engine activity whose switching noise couples electrically into the audio
amp — meaning **the hardware is doing real per-push work**; frames are
being ingested and processed, then discarded or held before reaching the
panel. The stall is at the display-commit stage, not frame ingestion.

## Round 11: the one vframe_info field we never set — img_effect.mode

Stepping through `struct vframe_info` field by field looking for anything
still passed as memset-zero on every push, one stands out:
`img_effect.mode`. Zero is `IMG_SHOW_NULL` — a **distinct** enum value
from `IMG_SHOW_NORMAL` (1), which is the one actually documented as "No
display style". Three findings converge on this being wrong:

- `api_logo_show()` (`com_api.c`) — the only working in-tree caller of
  this display path — sets `img_effect.mode = IMG_SHOW_NORMAL`
  explicitly rather than leaving it zeroed.
- `Show mode fail %d` was among the debug strings recovered from the
  closed blob in the original binary recon — the show-mode value has a
  real failure path inside the driver.
- The recovered imagedec source layout has a dedicated show stage
  (`image_effect/imagedec_show.c`) — a null/unhandled mode stalling that
  stage after the initial frames would look exactly like every round's
  symptom, while leaving every ioctl returning success.

Also considered and parked for now: the avsync angle
(`CONFIG_AVSYNC_SUPPORT=y`; `hcuapi/avsync.h` exposes
`AVSYNC_TYPE_FREERUN` and direct kernel-side `avsync_*()` functions
callable from app code in this monolithic build — a sync-gated sink
showing its first frame(s) then holding everything against a
never-advancing STC clock would also match the symptom). But
`vframe_info` carries no PTS field for sync to act on, and `sync_mode`
lives in `viddec`'s `struct video_config`, which this path bypasses — so
the img_effect theory is both better-grounded and cheaper to test first.

Round 11: set `vf.img_effect.mode = IMG_SHOW_NORMAL` (everything else
unchanged; round 10's churn reverted back to two fixed buffers).

## Round 11 result: img_effect falsified; the speaker noise was round 10's churn

No visual change (13 pushes, same flat log). Two takeaways: the
`IMG_SHOW_NULL`-vs-`NORMAL` theory is falsified (kept `IMG_SHOW_NORMAL`
anyway since it matches the only working in-tree caller), and — because
round 11 also had round 10's free/realloc churn reverted — the user
reported **no audible noise this time**, confirming the round-10 speaker
noise was tied to the per-push `mmz_free`/`mmz_memalign` churn against an
engine still reading those buffers, not to anything fundamental.

Every way of *calling* `VIDSINK_DISPLAY_FRAME` is now exhausted: content,
cache handling, geometry, buffer identity, allocation freshness, fd
lifetime, global effect toggle, per-frame effect mode, window enable,
vblank pacing. Eleven rounds, one unchanged symptom.

## Round 12: the avsync theory, now with hard symbol-table evidence

Went back to the parked avsync candidate and checked the blobs' symbol
tables (`nm` on the prebuilt `.a` files) instead of guessing:

- **`libviddrv_imagedec.a` — the library containing `vidsink_init` —
  imports `avsync_get_stc_ms`/`avsync_get_stc_tick`/`avsync_ms_to_stc_tick`/
  `avsync_stc_tick_to_ms`.** The vidsink display path genuinely consults
  the STC clock.
- **`libauddrv.a` exports the entire avsync implementation** (11 `T`
  symbols: `avsync_driver_init`, `avsync_get/set_stc_*`,
  `avsync_video_update_stc`, …). `avinit.c`'s weak-stub comment says it
  outright: the real `avsync_set_stc_ms` lives in the audio driver, and
  the weak no-op stub exists only for logo-only builds without audio.
  **The STC is advanced by the audio subsystem.**
- With no audio running, the STC plausibly never advances. A sink doing
  "hold each frame until the STC reaches its display time" would show
  its first frame or two immediately (typical first-frame fast path /
  prebuffer behavior) and then hold every subsequent frame forever —
  with every ioctl returning success and real per-push hardware work
  still happening. That matches all eleven rounds *and* both incidental
  observations (per-push DMA noise, no error anywhere).
- Caution from the same `nm` pass: `avsync_pause_stc` is declared in
  `avsync.h` but **not exported by any blob** — calling it would be an
  undefined reference at link time. Only the exported functions are
  usable.

Round 12 is designed to A/B within a single hardware run:

1. **Read-only**: log `avsync_get_stc_ms()` for both STC IDs on every
   iteration. If the clock is already advancing on its own, the theory
   dies right there in the log without wasting the round.
2. **Intervention from push #4 onward** (freeze is well-established by
   push #2): drive the clock forward manually with
   `avsync_set_stc_ms(AVSYNC_STCID_0, color_idx * 2000)`. If the panel
   starts changing colors at exactly push #4, that's the smoking gun.

These are direct kernel-function calls, legal from app code in this
monolithic image — same precedent as `cache_flush()`.

## Round 12 result: avsync falsified — but the STC log exposed a hidden 2s block per push

Same freeze on screen, but the log finally carried real signal:

- **Both STCs were free-running from boot** (`10330 → 14350 → 18350 → …`
  with no audio playing). "Frames held against a stopped clock" is
  falsified at part 1.
- **The `avsync_set_stc_ms` intervention demonstrably worked**: at push
  #5, `stc0` read `11999` (the `8000` we set plus normal advance) while
  `stc1` continued unperturbed — and nothing changed on screen. Falsified
  at part 2 as well. The set-intervention is removed again (it was inert
  without a decoder session, but might not be alongside round 13's viddec
  init, where `sync_mode` becomes meaningful); the per-push STC reads
  stay.
- **The hidden gem: the STC deltas between consecutive pushes are
  ~4000ms, but the loop only sleeps 2000ms.** Roughly two full seconds
  per iteration are unaccounted for — the pixel fill, cache flush, and
  SD fsync can't cost that. Almost certainly `VIDSINK_DISPLAY_FRAME`
  itself blocks ~2s per call: a driver waiting on an internal resource
  (a free display slot?) and giving up on a timeout. That also recasts
  `ret=1`, which we've been reading as success since round 1: **we have
  never once seen `ret=0`.** `1` may well mean "timed out / dropped".

## Round 13: initialize viddec first — nothing in the vendor stack pushes frames without it

The blob recon pass for round 12 also settled an architectural question:
`HC_AVCODEC_ID_RAWVIDEO` exists in `codec_id.h`, but **no blob implements
a rawvideo decoder** (`decv_select_h264_decoder` is the only
decoder-selection export). More importantly: every vendor code path that
displays anything — video *and* still images (the MJPEG decoder lives in
the same `libviddrv_imagedec.a` as vidsink) — goes through `/dev/viddec`
first. **Nothing in the entire stack ever calls `VIDSINK_DISPLAY_FRAME`
without a decoder session initialized.** And `viddec` has the lifecycle
ioctls vidsink conspicuously lacks: `VIDDEC_START`/`VIDDEC_PAUSE`.

Hypothesis: the display-side frame pump — whatever pops the next frame
off the display queue on vsync and frees the slot — is enabled by
`VIDDEC_INIT` + `VIDDEC_START`, not by anything vidsink does on its own.
Without it, exactly two DE buffers fill through the immediate-show path,
and every subsequent push waits ~2s inside the ioctl for a slot that
never frees, times out, and reports `1`. One story that fits all twelve
rounds, the 2s block, the per-push DMA noise, and the perpetual absence
of `ret=0`.

Round 13 changes:
- Open `/dev/viddec`, `VIDDEC_INIT` with a minimal `struct video_config`
  (`codec_id = HC_AVCODEC_ID_MJPEG` — bundled in the same library as
  vidsink; 320×240; `sync_mode = AVSYNC_TYPE_FREERUN`), then
  `VIDDEC_START`, before the push loop. No data is ever fed to the
  decoder — the question is purely whether its init wires up the frame
  pump. The fd stays open for the whole run.
- Time each `VIDSINK_DISPLAY_FRAME` call (`push_ms` in the log) to
  directly confirm or refute the inferred 2s block.
- `frame_rate`/`quick_mode` left zeroed: their units/semantics are
  unverifiable with ffplayer closed-source, and inventing values would
  confound the experiment.

## Round 13 result: the accidental control experiment — no push has EVER displayed

Round 13's log ends after the `DIS_SET_WIN_ONOFF` line. No viddec result
line, no `mmz_memalign OK`, **zero pushes executed** — one of
`open("/dev/viddec")` / `VIDDEC_INIT` / `VIDDEC_START` hung or killed the
task (the single combined log line couldn't say which; now fixed with a
log line before and after every call).

And yet the screen showed the exact same gradient → black → green →
freeze sequence, confirmed against rounds 3–12. **With zero pushes.**
That's an accidental control experiment, and it overturns the core
assumption held since round 3:

- **The black → green sequence comes from `DIS_SET_WIN_ONOFF` alone.**
  It first appeared in round 3 — the same round that call was added.
  Enabling the MAIN layer evidently starts the display engine scanning
  an uninitialized (zeroed) internal YCbCr buffer, and all-zero chroma
  renders as green — the classic "green screen" of blank YUV. It was
  never our RGB565 `0x07E0` green.
- **No `VIDSINK_DISPLAY_FRAME` push has ever reached the panel, in any
  round.** There was no "first frame skipped, second frame latches" —
  there was never anything. Every conclusion of the form "the freeze
  lands at color index 1" was pattern-matching on an artifact.
- The ~2s block per push (round 12's STC deltas) and the never-once-seen
  `ret=0` now read coherently: **enqueue, wait ~2s for a consumer that
  doesn't exist, time out, drop.** vidsink's frame queue has no
  consumer in our configuration — the consumer is presumably created by
  the decoder/player machinery we're not running (and whose bare
  `VIDDEC_INIT` hangs when called cold, per this same round).

Strategic implications, recorded for the next session:

1. **The fb0 path is the proven, open-source, already-working
   alternative.** The stock UI renders through `/dev/fb0` via LVGL
   (`fbdev_rtos.c`), the kernel-side driver is fully in-tree and readable
   (`components/kernel/source/drivers/video/hc16xx_fb.c`), and the
   panel's native 320×240@RGB565 exactly matches a libretro core's
   natural output. Pushing core frames through fb0 (direct buffer write
   + pan/flip, as LVGL does) does not depend on any closed blob
   behavior. This is now the recommended unblocking path for the
   project's actual goal, with vidsink relegated to a
   nice-if-it-ever-works video-layer option.
2. If the vidsink investigation continues, the next question is not "how
   to call DISPLAY_FRAME" (13 rounds say the call is fine) but "what
   creates the queue consumer." The instrumented viddec block in round
   14 will at least identify which call hangs, and whether it fails
   cleanly with the right errno instead when given different config.
3. The round-1/2 "rainbow gradient" (pre-window-enable state) is also an
   artifact of scanning garbage — unrelated to our buffer contents, per
   the same control logic.

## Round 14 result: VIDDEC_INIT is the hang — vidsink/viddec path parked

The instrumented log pinpointed it: `viddec: open OK fd=5, calling
VIDDEC_INIT ...` is the final line. **`VIDDEC_INIT` blocks forever**, even
with a minimal MJPEG config — the blob's decoder init needs machinery we
can't conjure blind (this is where hcplayer does its heavy lifting:
kshm feeds, decode tasks, whatever else). Screen behavior (same
gradient → black → green with zero pushes) re-confirms the round-13
control finding.

The vidsink/viddec route is hereby **parked**, with 14 rounds of
findings recorded above for whoever picks it up again. The two open
threads if anyone does: (a) what creates vidsink's queue consumer, and
(b) what `VIDDEC_INIT` blocks on — both likely answerable only by
disassembling the blobs or obtaining HiChip's internal docs/examples
(e.g. via the `ignatzdraconis` RetroArch-attempt code, still unlocated).

## The fb0 proof-of-concept (current focus)

Per the strategic pivot above, `fb0_test.c` now exists alongside
`vidsink_test.c` (selector defines at the top of `main_sf2000.c`:
`RUN_FB0_TEST` / `RUN_VIDSINK_TEST`). It follows the **working** LVGL
driver's call sequence (`fbdev_rtos.c`) against the **open-source**
kernel driver (`hc16xx_fb.c`), no blobs involved:

1. `open("/dev/fb0")`;
2. `FBIOGET_VSCREENINFO` → log the boot-time config;
3. request 320×240 **RGB565** via `FBIOPUT_VSCREENINFO` —
   `hc16xx_fb.c` maps `bits_per_pixel==16 && green.length==6` directly
   to `HCFB_FMT_RGB565`, a native hardware format (confirmed by reading
   the driver source, lines ~531–532). The LVGL config uses
   ARGB1555/4444 instead because the UI layer wants per-pixel alpha over
   video; a libretro core wants opaque fullscreen RGB565, which is
   exactly what a core outputs — zero conversion;
4. `FBIOGET_FSCREENINFO` → `smem_len`/`line_length` (row stride is
   respected when filling — the driver may pad);
5. 1:1 `HCFBIOSET_SCALE` derived from `DIS_GET_SCREEN_INFO`, same as
   `fbdev_calc_scale()` in the working driver;
6. `HCFBIOSET_MMAP_CACHE(HCFB_MMAP_CACHE)` + `mmap`, cached writes with
   explicit `cache_flush()` after each fill — the same
   flush-after-CPU-write pattern the LVGL GE path uses;
7. fill the mapped buffer with a solid color, then
   `FBIOBLANK(FB_BLANK_UNBLANK)` after the **first** fill — the layer
   starts blanked, and the working driver unblanks only after its first
   flush;
8. loop: red/green/blue/white every 2s, everything logged (fsync'd) to
   `media/mmcblk0p2/fb0_test.log`, same LED blink codes as the vidsink
   test.

Success = the LCD visibly cycles colors. That would confirm the
project's video-output path end-to-end: a libretro core's
`video_refresh_cb` becomes "write RGB565 into the mapped fb0 buffer,
flush cache" — with double-buffering via `FBIOPAN_DISPLAY` +
`FBIO_WAITFORVSYNC` (both present in `kernel/fb.h`, and
`hc16xx_fb.c` implements pan) as the immediate follow-up once basic
output is proven.

## ✅ fb0 POC CONFIRMED WORKING ON HARDWARE — the project has its video output path

Tested on the real SF2000: the LCD visibly and consistently cycles
red/green/blue/white. (The gradient→black beforehand is the pre-test
boot state, as established by the round-13 control finding.) The log is
pristine and worth recording in full detail:

- **The boot-time fb0 config was already 320×240 RGB565**
  (`r5/g6/b5`) — the format request was an identity operation. A
  libretro core's RGB565 output needs zero conversion on this device.
- `line_length = 640` — exactly `320 × 2`, **no row padding**. A core's
  frame can be `memcpy`'d row-contiguous.
- `smem_len = 10,418,176` (~10.4 MB, matching the DTS
  `extra-buffer-size`) — room for ~30 full frames; double/triple
  buffering is trivial.
- `smem_start = 0x003ef000` (physical), mapped at `0x803ef000`
  (kseg0/cached — consistent with `HCFB_MMAP_CACHE` + explicit
  `cache_flush()` being the right coherency model).
- `HCFBIOSET_SCALE(320/240 → 320/240)` (identity) and
  `FBIOBLANK(UNBLANK)` both returned clean 0.

After 14 fruitless rounds against the closed blobs, the open-source
path worked on the **first attempt** — a strong argument for the
"integrate against readable source only" doctrine going forward.

## fb0 phase 2: double-buffered, vsync-paced animation (next hardware test)

`fb0_test.c` extended for what a libretro core actually needs. The
build now runs two slow color cycles (phase 1 behavior, kept as a
built-in regression check — if colors show but animation doesn't, the
break is in pan/vsync, not base output), then switches to full-speed
double-buffered animation:

- `yres_virtual = 2 × yres` (two stacked buffers — the same layout
  LVGL's `LV_USE_DUAL_FRAMEBUFFER` mode uses; `hcfb_check_var` only
  requires `yoffset + yres ≤ yres_virtual`).
- Per frame: draw a moving white bar over dark blue into the back
  buffer (motion makes tearing visible), `cache_flush`, flip via
  `FBIOPAN_DISPLAY` (`hcfb_pan_display` reprograms the hardware
  scan-out base from `yoffset`), pace via `FBIO_WAITFORVSYNC`
  (`hcfb_waitforvblank`), swap.
- FPS measured and logged every 120 frames (per-frame SD fsync logging
  would throttle the loop and wreck the measurement). Pan/vsync
  failures log once each rather than spamming.

Success = smooth, tear-free motion at a plausible panel rate
(~50–60 fps). A wildly-off FPS or visible tearing is diagnostic either
way. After this, the remaining libretro-shim pieces are input polling
(`/dev/input`-style, `hcuapi/input.h`) and audio via `audsink` (which
has a working in-tree reference pattern already documented above).

## ✅ fb0 phase 2 CONFIRMED: double-buffered vsync-paced animation works

Hardware-tested: slow color fills good, motion visibly smooth. The log
is unambiguous — 4200+ frames, `pan_ok=1 vsync_ok=1` on every report,
and an absolutely steady **49.0–49.2 fps** (120 frames per ~2443 ms,
variance under ±5 ms across 35 consecutive windows). The driver
accepted `yres_virtual = 480` (flip layout) as-is.

Conclusions:

- `FBIOPAN_DISPLAY` + `FBIO_WAITFORVSYNC` both genuinely work — flips
  are hardware-latched and vsync blocking is real (the steadiness of
  the number is itself the proof: a free-running loop would drift).
- The full per-frame CPU cost (draw 320×240 + `cache_flush` + flip +
  wait) fits comfortably inside one refresh at this resolution.
- **The panel's actual refresh rate is ~49 Hz, not 60.** That's the
  vsync-locked ceiling. New open question logged below: most retro
  cores target ~60 fps (NES/SNES ≈ 60.1, GBA ≈ 59.7), so a vsync-locked
  shim would run games ~18% slow (with matching audio pitch drop if
  audio is clocked off video). Options to investigate, in rough order:
  (a) drive the panel faster via `DIS_SET_LCD_PARAM` / DTS RGB timing
  (`dis_rgb_timing_param` exposes the pixel clock and porches — the
  stock firmware plays ~60 fps-native games somehow, so the panel may
  tolerate more); (b) don't vsync-lock — free-run with tear-avoidance
  via triple buffering; (c) frame-pace 60→49 with occasional drops
  (audio stays correct, video judders slightly).

**The video-output leg of the libretro shim is done.** Remaining legs:
input polling (`hcuapi/input.h`) and audio out (`audsink`, working
reference pattern above).

## Combined audio + input POC (next hardware test)

`avinput_test.c` covers the two remaining shim legs in one flash cycle
(selector: `RUN_AVINPUT_TEST` in `main_sf2000.c`).

**Audio**: `/dev/audsink` raw-PCM push, following the SDK's one working
source-visible reference (`hrx_snd_mix()`, documented above):
`AUDSINK_IOCTL_INIT` once (I2SO device bit — the SF2000's I2S+PWM-DAC
path; `AVSYNC_TYPE_FREERUN` — the vidsink STC lesson applied
preemptively; S16LE interleaved stereo @44.1 kHz; 4 KB × 8 periods,
start threshold 2), then `AUDSINK_IOCTL_XFER` per ~23 ms batch with the
reference's `poll(POLLOUT)` backpressure loop. Plays a continuous
square-wave tone — integer-only math, unambiguous when heard.
`AUDSINK_IOCTL_SET_VOLUME(80)` is attempted and logged but non-fatal
(scale semantics undocumented — first thing to revisit if silent).
A heartbeat log every ~256 batches includes `AUDSINK_IOCTL_DELAY`
(buffered frames) — direct visibility into ring behavior for later
latency tuning.

**Input**: `/dev/input/event0` evdev polling, exactly as the stock UI's
`key.c` does it (compact hcrtos `input_event {type, code, value}`).
**Every event is logged raw** — deliberately unfiltered, because the
SF2000 pad's actual button→keycode mapping is unknown and this log is
how we learn it. The mapping table is a deliverable of this test.

**Cross-wiring for cardless verification**: each button press advances
the tone through C4→E4→G4→C5. Buttons audibly changing pitch = both
legs confirmed without pulling the SD card.

Expected outcomes worth distinguishing:
- Tone + pitch changes: both legs done; read the log for the keycode
  map.
- Tone but no pitch change: audio fine; input dead — check whether
  `event0` even exists (log will show the open failing) or events
  arrive with unexpected type/value.
- No tone but LED solid: audio path accepts data but nothing audible —
  volume semantics, speaker-enable GPIO (`PINPAD_R07`/`T07` in
  `setUpPins()`), or PWM-DAC config are the suspects, in that order.
- `XFER stuck` lines in the log: the ring never drains — audsink's
  consumer side isn't running; would echo the vidsink pattern and be
  a real (if unwelcome) finding.

## avinput round 1 result: no input device exists in this build; audio untested (my bug)

The round-1 log killed two birds with one line each:

- `open(/dev/input/event0)` → **ENOENT**. Structural, not a fluke: this
  trimmed build has **no button input path at all**. `CONFIG_DRV_INPUT=y`
  (the evdev core) and the IR remote stack are on, but
  `CONFIG_DRV_GPIO_KEY` is off, the gpio-key driver's *source* isn't
  referenced by the trimmed input Makefile at all, and the SF2000 DTS
  has no key node (`irc` and `adc` nodes are `status="disabled"`).
  Nothing ever registers an input device.
- The audio path got **zero test coverage** because my `fail()` on the
  input open hard-loops — before the first `AUDSINK_IOCTL_XFER` was
  ever issued. The reported silence proves nothing about audio. Test
  design bug, fixed for round 2: input failures are non-fatal.
- Bonus findings: `AUDSINK_IOCTL_INIT` returned clean `ret=0` (the init
  parameters are accepted), `AUDSINK_IOCTL_SETDUPLICATE(MONO)` works
  (`ret=0`), and `AUDSINK_IOCTL_SET_VOLUME(&vol)` fails with EFAULT —
  the driver evidently doesn't take a caller pointer for that cmd
  (round 2 also tries the direct-value form).

## avinput round 2: GPIO-scan input discovery + audio actually running

Since the pad's buttons are just GPIOs on a monolithic image, no driver
is needed: poll `gpio_get_input()` directly. The button→pinpad map is
undocumented anywhere public (checked the community docs and searchable
code), so round 2 *discovers* it empirically:

- **Read-only scan of all 128 pinpads** per audio batch (~23 ms —
  comfortably faster than a human press). No `gpio_configure()` calls —
  reading can't disturb the LCD/SD/I2S lines the way reconfiguring
  could.
- **Startup baseline**: sample every pad for ~200 ms; anything that
  fluctuates on its own (active bus lines) gets masked, as do the four
  pads `setUpPins()`/the LED code actively drive. What survives is the
  watch list.
- **Every stable level change is logged** with the pad's bank name
  (`L`/`B`/`R`/`T` + index) and press/release direction — pressing each
  button once, in a known order, turns the log into the button→pad map.
  That map is the deliverable.
- Late-noise guard: any pad that transitions >100 times gets masked
  mid-run (each log line costs an SD fsync, which would otherwise
  starve the audio ring).
- Presses still advance the tone C4→E4→G4→C5 for cardless verification,
  and the evdev path is kept (non-fatal) in case a future config
  enables a real input driver.

## ✅ audio leg CONFIRMED; ✅ buttons diagnosed as SAR-ADC, not GPIO (avinput round 2 result)

**Audio: working, and cleanly.** The tone was audible, and the log is
textbook: `AUDSINK_IOCTL_INIT ret=0`, `first XFER accepted: ret=0`
(a *real* success code — contrast vidsink's eternal, meaningless
`ret=1`), and heartbeats showing `buffered_frames` rock-steady at
~830–833 across 768+ batches. That steadiness is the proof the
producer/consumer loop is balanced: the ring drains at exactly the
consumption rate and `poll(POLLOUT)` backpressure is pacing us
correctly. `SETDUPLICATE(MONO)` works (`ret=0`). **The audio leg of the
shim is done.** (Loose end, parked: `AUDSINK_IOCTL_SET_VOLUME` rejects
both the pointer and direct-value argument forms with EFAULT — some
third calling convention, or it's gated on state we don't set. The
default level is audible, so this is a later polish item, not a
blocker.)

**Buttons are on a SAR-ADC resistor ladder, not GPIOs — definitively.**
The GPIO scan watched 123 of 128 pads and saw **zero** transitions
across a full button sweep *and* two complete thumbstick rotations. That
plus four independent in-tree signals nails the mechanism:

- The board DTS has an `adc` node (`devpath = "/dev/adc"`) with
  `adc_ref_voltage = <1890>` commented *"voltage value(mV) when no any
  key pressed"* — the signature of an ADC key ladder (many buttons
  encoded as distinct voltages on one analog line).
- A sibling `queryadc0` node (`devpath = "/dev/queryadc0"`) — a raw
  ADC-voltage query interface.
- `com_api.c`'s standby code calls `STANDBY_SET_WAKEUP_BY_SARADC` with a
  `struct standby_saradc_setting { channel, min, max }` and comments
  *"we can wake up by 2 ways: ir and sacadc key"* — buttons wake the
  device via SAR-ADC voltage *windows*, confirming buttons ARE saradc.
- `drivers/saradc/Kconfig` offers exactly the expected drivers:
  `CONFIG_KEY_ADC` ("key adc driver"), `CONFIG_POLL_ADC` ("poll adc
  driver"), `CONFIG_TOUCH_ADC`.

The analog thumbstick fits the same story: two ADC channels (X/Y axes),
so it needs the ADC path too — a GPIO scan was never going to see it.

**Blocker for the input leg — a genuine scope expansion:** the trimmed
tree deliberately omits the SAR-ADC driver. Present: only
`saradc/hc_saradc_clk_init.c` (clock setup). **Absent**: the driver core
(`saradc.c`), the key/query/touch sources (`hc_key_adc.c`,
`hc_query_adc.c`, `hc_touch_adc.c`), and any ADC uapi header. The
configs are off (`# CONFIG_SAR_ADC is not set`,
`# CONFIG_DRV_ADC is not set`) and the DTS `adc`/`queryadc0` nodes are
`status = "disabled"`. This is expected — the trim keeps only files an
actual build compiled, and this build never enabled ADC.

**Planned enablement (needs upstream sources this repo excludes):**
1. Pull the upstream `saradc/` driver sources + ADC uapi header from a
   full hcrtos checkout into the trimmed tree.
2. Enable `CONFIG_SAR_ADC` + `CONFIG_POLL_ADC` (the raw-query path is
   the right POC — it reads voltage directly, so we can *discover* the
   per-button voltage table empirically instead of needing thresholds
   up front, exactly as the GPIO scan was meant to discover pad
   assignments).
3. Enable the `queryadc0` DTS node (`status = "okay"`).
4. Rewrite avinput's input leg to read `/dev/queryadc0` and log voltage;
   pressing each button in a known order yields the button→voltage map.
5. Later, feed those thresholds into `CONFIG_KEY_ADC` + the DTS to get
   proper evdev events (`/dev/input/event0`), which the *first* avinput
   version already knows how to consume.

## avinput round 3: SAR-ADC query driver ported and enabled (next hardware test)

Executed the plan above. A full same-lineage hcrtos SDK was mirrored to
`EvanClements/hcrtos_sdk` and added to the session; the SAR-ADC sources
were ported from it. Details worth keeping:

- **Ported 3 files** into `components/kernel/source/drivers/saradc/`:
  `hc_query_adc.c` (SoC dispatcher — `#include`s the 15xx impl),
  `hc_15xx_query_adc.c` (the HC15xx driver), and
  `adc_15xx_reg_struct.h` (register overlay). The `Makefile` and
  `Kconfig` already in the trimmed tree were **byte-identical** to
  upstream — the composite-object build machinery
  (`saradc-$(CONFIG_POLL_ADC) += hc_query_adc.o`) was already present
  and just needed the sources + config.
- **No ADC uapi header exists or is needed.** `/dev/queryadc0`'s entire
  interface is `read()` → one byte. The register base isn't in the DTS
  either — the driver uses `ADCCTRL`, a linker-provided symbol already
  declared in our `kernel/ld.h`, cast onto `saradc_1512_reg_t`. So the
  port needed nothing beyond those 3 files.
- **Config**: `configs/sf2000_min_defconfig` — `CONFIG_SAR_ADC=y` (was
  `# not set`; it only gates whether the saradc Kconfig options are
  settable) + `CONFIG_POLL_ADC=y` (compiles `hc_query_adc.o` into the
  composite). `KEY_ADC`/`TOUCH_ADC` left off.
- **DTS**: `queryadc0` node `status` disabled → `okay`.
- **The driver reads one channel's `sar_dout`** (8-bit). It doesn't set
  `sar_inpsel_core`, so it reads the default input channel. Open
  assumption: the SF2000's button ladder is on that default channel. If
  the log shows a dead-flat baseline no matter what's pressed, the
  buttons are on a different channel and the driver needs an `inpsel`
  tweak (or the `KEY_ADC` driver, which handles channel selection).
- **avinput input leg rewritten**: opens `/dev/queryadc0`, captures the
  resting `sar_dout` as baseline over ~200 ms, then reads one byte per
  audio batch (~23 ms) with debounce (a value staying >3 LSB from the
  last committed value for 2 consecutive reads commits as a new state).
  Each new state logs its raw value and delta-from-baseline; moving away
  from baseline counts as a press (advances the tone, and *is* the
  button→voltage datum), returning is a release. Heartbeat now also logs
  `adc_now`/`adc_base`.

Boot-hang watch: the query driver's module init writes SAR-ADC
registers (`hc_1512_adc_reg_init`). This is the vendor's shipped
`POLL_ADC` configuration verbatim, so it should be safe, but if the LED
never even reaches its first blink, suspect an init-order/clock-gate
fault at boot and check whether the clk-init module runs first.

Deliverable of the run: pressing each button in a known order (d-pad
U/D/L/R, A/B/X/Y, L/R, Start/Select, then work the stick) turns the log
into the button→voltage map that feeds the eventual `KEY_ADC` evdev
path.

## Round 3 result: driver works but read a FROZEN value — fixed to free-running

The SAR-ADC driver came up cleanly (no boot hang): `queryadc0 OK:
resting sar_dout baseline = 193`. But the value never moved — `adc_now`
stayed exactly 193 through every heartbeat, across a full button sweep,
both stick rotations, and the volume wheel. (The volume wheel *did*
audibly change the tone volume — it's a separate hardware volume path,
not our ADC read.)

A constant value, not jitter, means a **frozen single conversion**, not
a wrong channel. Confirmed by reading the KEY_ADC driver
(`hc_15xx_key_adc.c`): it reads `sar_dout` on the **same** default
channel (neither driver touches `sar_inpsel_core`) and *does* detect
the button ladder — because it runs the SAR **free-running**
(`repeat_num = 0x07`, `sar_en` held on, sampling each conversion). The
ported query driver used the stock POLL config (`repeat_num = 0x01`),
which latched one conversion at probe time; every later read returned
that stale power-on resting code.

Fix (local change to `hc_15xx_query_adc.c`'s `hc_1512_adc_reg_init`,
clearly marked non-upstream): mirror the KEY driver's proven
continuous-conversion init — `repeat_num = 0x07`, `debounce = 0x05`,
`sar_en = 1`, interrupt left off since we poll. So the buttons were on
the right channel all along; the driver just wasn't re-sampling. Round
4 (same button-sweep test procedure) is the next hardware run.

## Round 4 result: still frozen — the conversion needs an explicit ack per read

The free-running init alone didn't fix it: `sar_dout` still read a flat
constant (196 this run vs 193 last run — the slight per-boot difference
confirms it *does* do one real conversion at power-on, then stops). So
the SAR isn't truly continuous even with `repeat_num = 0x07`.

Re-reading the KEY driver's ISR closely found the missing piece: it
writes `sar_int_st = 1` at the **end of every interrupt**. That status
write is the *acknowledgement that releases the SAR to begin the next
conversion*. The converter does one conversion, raises `sar_int_st`, and
then waits for that bit to be acked before starting the next. In poll
mode the interrupt is disabled, so nothing ever acks it — one
conversion, then halt, forever. Exactly the frozen value we see.

Fix (second local change, in `queryadc_read` now): drive the handshake
by hand on every read — ack `sar_int_st` to start the next conversion,
spin (bounded) until it re-asserts (conversion complete), then latch
`sar_dout`. Each read thus returns a fresh sample.

Also added a **min/max diagnostic** to avinput's heartbeat
(`adc_win=[min..max]` since the previous heartbeat). This makes the
next run self-diagnosing: if the window ever spreads, the SAR is
converting live and any missed press is a detection/threshold issue we
can tune in the app; if it stays pinned (`[196..196]`), the value is
still frozen and the problem remains register-level, not press-logic.
Round 5 is the next hardware run.

## Open questions

- ~~Does `vidsink`'s per-frame buffer need to be `mmz0`-allocated, or is
  plain heap acceptable?~~ **Partially resolved, and less concerning than
  first thought**: `libviddrv_imagedec.a` imports `mmz_memalign`/`mmz_free`,
  so `mmz` is definitely used *somewhere* in this library. But having read
  `viddec.h` (the separate *compressed-bitstream decoder* interface —
  `VIDDEC_INIT` takes a `struct video_config` with `codec_id`/`extradata`/
  H.264-style params), the recovered `free_memory_size = 0x%lx
  frame_num=%ld` debug string is now more plausibly `viddec`'s own
  decoded-reference-frame pool (it lines up with the DTS's
  `MAX_REF_FB_NUM`/`MAX_TOTAL_FB_NUM` macros, sized for H.264 reference-frame
  buffering) rather than something `vidsink_init` itself imposes on
  arbitrary caller frames. `viddec` and `vidsink` are cleanly separate
  concerns — decode compressed bitstream in, display raw frame out — and a
  libretro core bypasses `viddec` entirely (it hands over already-rendered
  pixels, not compressed bitstream). Still not 100% certain which function
  the string belongs to without deeper disassembly, but the balance of
  evidence now leans toward "supply your own `mmz`-backed buffer, no pool
  handshake needed."
- What's the real behavior/timing contract of `VIDSINK_DISPLAY_FRAME` —
  blocking vs. non-blocking, double-buffering, vsync tie-in? Now known to
  be interrupt-driven (`VE_INTR` imported) rather than a simple synchronous
  memcpy, but the exact call/return semantics still need empirical testing
  — no source example exists to answer this from reading alone.
- Does a bare `VIDSINK_DISPLAY_FRAME` call work with no other setup, or
  does it implicitly expect codec-selection state from the rest of
  `libviddrv_imagedec.a` (it's bundled with `decv_select_h264_decoder`/
  `jpeg_enc_*`/`mpeg2_drv_isr`, i.e. not necessarily as isolated as the
  header suggests)? Somewhat de-risked by the `viddec`/`vidsink` separation
  above, but not eliminated — `vidsink_init`'s own module-init sequencing
  relative to `viddec`/`libmjpgdec` init is still unconfirmed.
- ~~Can the `fb0` (LVGL/UI) and `vidsink` (game content) layers coexist
  on-screen simultaneously?~~ **More confident now**: `dis.h`'s
  `DIS_LAYER` enum exposes 4 hardware layers (`MAIN`/`AUXP`/`GMAS`/`GMAF`)
  with an explicit blend-order ioctl (`DIS_SET_LAYER_ORDER`) — real
  hardware capacity for this exists, beyond what `fb.h`'s
  `HCFB_MAX_LAYER_NUM = 2` alone suggested. Still unconfirmed in practice
  on real hardware, but no longer just "plausible from one header."
- What's the right way to pace frame pushes — free-run as fast as
  possible, or gate on something? `DIS_NOTIFY_VBLANK` exists
  (`hcuapi/dis.h`), suggesting "wait for vblank, then push" is the
  intended pattern rather than pushing unthrottled.
- Is `DIS_GET_DISPLAY_INFO`'s exposed buffer addresses (`mf_buf`/`y_buf`/
  `c_buf`) a viable alternate write path (e.g. via `mmap`), or purely a
  read-only status query? Could be a simpler integration than
  `VIDSINK_DISPLAY_FRAME` if usable, or a dead end — untested either way.
- Where does the actual `ignatzdraconis` abandoned-RetroArch-attempt code
  live, and what did it actually try against `vidsink`? Would directly
  answer several of the above instead of re-deriving them.
