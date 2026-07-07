/*
 * Minimal vidsink diagnostic -- see docs/PLATFORM_NOTES.md ("The
 * video-frame-push gap") for why this exists: there is no in-tree source
 * example of VIDSINK_DISPLAY_FRAME actually being called, so this is an
 * empirical test rather than a port of known-working code.
 *
 * There is no UART on this unit, so three independent, low-tech channels
 * carry the result instead of a debug console:
 *
 *   1. The LCD itself: on success, the screen should cycle through solid
 *      red / green / blue / white every 2 seconds. That's the real signal.
 *   2. The charging LED (PINPAD_L00), blinked in a step-counted pattern as
 *      each stage is reached, then held solid once the main loop is
 *      pushing frames. If it goes solid, we got at least one
 *      VIDSINK_DISPLAY_FRAME call to return -- check the screen and the
 *      log to see what "return" meant.
 *   3. A plain-text log file on the SD card, fsync'd after every line, so
 *      it survives a subsequent hang or crash. Pull the card and read it
 *      even if the unit is stuck.
 *
 * LED codes:
 *   1 blink   -- starting
 *   2 blinks  -- /dev/vidsink opened
 *   3 blinks  -- mmz frame buffer allocated
 *   4 blinks  -- first VIDSINK_DISPLAY_FRAME call returned (see log/screen
 *                for whether it actually succeeded)
 *   fast blink, forever -- a setup step failed before the main loop; check
 *                the log
 *   solid on  -- in the main loop, pushing frames
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include <sys/time.h>

#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>
#include <hcuapi/vidsink.h>
#include <hcuapi/pixfmt.h>
#include <hcuapi/mmz.h>
#include <hcuapi/dis.h>
#include <hcuapi/avsync.h>
#include <hcuapi/viddec.h>
#include <hcuapi/codec_id.h>
#include <cpu_func.h>

#include "vidsink_test.h"

#define LOG_PATH   "media/mmcblk0p2/vidsink_test.log"
#define TEST_W     320
#define TEST_H     240
#define MMZ_ID     0          /* matches DTS: mmz0 { id = <0>; ... } */

static FILE *g_log = NULL;

static void tlog(const char *msg)
{
    /* printf is harmless with no UART listening -- costs nothing to keep. */
    printf("[vidsink_test] %s\n", msg);

    if (g_log) {
        fprintf(g_log, "%s\n", msg);
        fflush(g_log);
        fsync(fileno(g_log));
    }
}

static void led_set(bool on)
{
    /* PINPAD_L00 charging LED: low = on, high = off (see main_sf2000.c setUpPins()) */
    gpio_set_output(PINPAD_L00, !on);
}

static void led_blink(int times, int on_ms, int off_ms)
{
    for (int i = 0; i < times; i++) {
        led_set(true);
        usleep(on_ms * 1000);
        led_set(false);
        usleep(off_ms * 1000);
    }
}

/* setup-step failure: blink fast forever so it's visually distinct from
 * the step-counted startup blinks and from the solid-on running state. */
static void fail(const char *step, int err)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "FAILED at: %s (errno=%d)", step, err);
    tlog(buf);

    while (1) {
        led_blink(1, 100, 100);
    }
}

void vidsink_test_run(void)
{
    gpio_configure(PINPAD_L00, GPIO_DIR_OUTPUT);
    led_set(false);

    /* Don't treat a failed fopen as fatal -- if the SD card isn't mounted
     * yet for some reason, the LED blink codes are still the primary
     * signal and we'd rather keep going than get stuck before we've even
     * touched vidsink. */
    g_log = fopen(LOG_PATH, "w");

    tlog("vidsink_test: starting");
    led_blink(1, 200, 200);

    int fd = open("/dev/vidsink", O_WRONLY);
    if (fd < 0) {
        fail("open(/dev/vidsink)", errno);
    }
    tlog("open(/dev/vidsink) OK");
    led_blink(2, 200, 200);

    /*
     * Round 4 still froze on the second real frame even with double
     * buffering (see below), which rules out "same pointer every push"
     * as the (sole) cause. vidsink.h also exposes a global
     * enable/disable for picture *transition effects*
     * (VIDSINK_ENABLE_IMG_EFFECT / _DISABLE_IMG_EFFECT), separate from
     * the per-frame img_effect field in struct vframe_info (which this
     * test already leaves zeroed/IMG_SHOW_NULL). If some prior init left
     * that global switched on, vidsink may be interpreting our pushes as
     * frames of an animated transition (fade/slide/shutter) rather than
     * independent static frames, and a transition sequence stalling after
     * its first couple of steps would look exactly like what we saw.
     * Explicitly disable it before pushing anything.
     */
    errno = 0;
    /*
     * Explicit trailing 0: file_vioctl() (fs/vfs/fs_ioctl.c) unconditionally
     * does va_arg(ap, unsigned long) for every ioctl regardless of whether
     * the caller passed a third argument, even for a bare _IO() request
     * code with no data. Omitting it reads a nonexistent variadic arg --
     * undefined behavior, and on MIPS o32 that's whatever garbage is
     * sitting in $a2. This exact bug on the (now-removed) DIS_NOTIFY_VBLANK
     * call caused a real, visible flicker in round 6 -- see
     * docs/PLATFORM_NOTES.md.
     */
    int effect_ret = ioctl(fd, VIDSINK_DISABLE_IMG_EFFECT, 0);
    char effect_buf[96];
    snprintf(effect_buf, sizeof(effect_buf), "VIDSINK_DISABLE_IMG_EFFECT ret=%d errno=%d", effect_ret, errno);
    tlog(effect_buf);
    /*
     * Round 9: this fd is only needed for the disable-effect call above --
     * close it here and open a fresh one per push in the main loop
     * instead of keeping one fd open across the whole run. See the
     * comment block above the loop for why.
     */
    close(fd);

    /*
     * Round 2 (cache flush + explicit src/dst area) changed nothing on
     * screen -- same gradient, same ioctl ret=1/errno=0 every push. That
     * rules out buffer content/geometry as the problem and points further
     * upstream: vidsink may be pushing valid frames into a hardware
     * window/layer that's simply switched off, so nothing it does ever
     * reaches the panel. components/applications/apps-sf2000/.../com_api.c
     * has a real, working, source-visible example of the on/off switch
     * for this (api_dis_show_onoff()) -- called with false during
     * standby-entry, never with true anywhere in app code, meaning
     * whatever normal boot path we're bypassing here is expected to be
     * the one turning it on. Do that explicitly instead of relying on it.
     */
    /*
     * Rounds 6-8 tried pacing pushes on DIS_NOTIFY_VBLANK (fixing a
     * missing ioctl argument, then trying O_RDWR) -- neither ever
     * budged it off a deterministic ret=-1 errno=1 (EPERM), and neither
     * changed the freeze at all. Treating that mechanism as a dead end
     * for now (not usable from this context, or requires setup we
     * haven't found) rather than continuing to guess at it. dis_fd is
     * only needed for this one-shot DIS_SET_WIN_ONOFF call now.
     */
    int dis_fd = open("/dev/dis", O_RDWR);
    if (dis_fd < 0) {
        fail("open(/dev/dis)", errno);
    }
    struct dis_win_onoff winon;
    memset(&winon, 0, sizeof(winon));
    winon.distype = DIS_TYPE_HD; /* matches every other in-tree caller, incl. this same panel's fbdev.c/showlogo.c -- not resolution-tied */
    winon.layer = DIS_LAYER_MAIN;
    winon.on = true;
    errno = 0; /* this ioctl's own errno, not whatever an earlier call left behind */
    int dis_ret = ioctl(dis_fd, DIS_SET_WIN_ONOFF, &winon);
    char dis_buf[96];
    snprintf(dis_buf, sizeof(dis_buf), "DIS_SET_WIN_ONOFF(MAIN, on) ret=%d errno=%d", dis_ret, errno);
    tlog(dis_buf);
    close(dis_fd);

    /*
     * Round 13: initialize and start a viddec decoder session before
     * pushing anything, without ever feeding it data -- testing whether
     * VIDDEC_INIT+START is what enables the display-side frame pump.
     *
     * Round 13 result: THE RUN NEVER GOT PAST THIS BLOCK. The log ended
     * at the DIS_SET_WIN_ONOFF line -- no viddec result line, no
     * "mmz_memalign OK", zero pushes executed. One of open()/VIDDEC_INIT/
     * VIDDEC_START hung or crashed the task (single combined log line
     * couldn't say which -- fixed below with a log line before and after
     * every call).
     *
     * And yet the user saw the exact same gradient -> black -> green
     * sequence with ZERO pushes executed. That's the accidental control
     * experiment that reframes every round since 3: the black->green was
     * never our frames at all (see the corrected history comment above
     * the push loop).
     */
    tlog("viddec: opening /dev/viddec ...");
    int vdec_fd = open("/dev/viddec", O_RDWR);
    if (vdec_fd < 0) {
        /* Not fatal -- the push loop below still runs and its timing
         * data is valuable either way. */
        char vdec_buf[96];
        snprintf(vdec_buf, sizeof(vdec_buf), "viddec: open FAILED errno=%d", errno);
        tlog(vdec_buf);
    } else {
        char vdec_buf[128];
        snprintf(vdec_buf, sizeof(vdec_buf), "viddec: open OK fd=%d, calling VIDDEC_INIT ...", vdec_fd);
        tlog(vdec_buf);

        struct video_config vcfg;
        memset(&vcfg, 0, sizeof(vcfg));
        vcfg.codec_id    = HC_AVCODEC_ID_MJPEG;
        vcfg.sync_mode   = 0; /* AVSYNC_TYPE_FREERUN */
        vcfg.decode_mode = VDEC_WORK_MODE_NORMAL;
        vcfg.pic_width   = TEST_W;
        vcfg.pic_height  = TEST_H;
        vcfg.img_dis_mode = IMG_DIS_FULLSCREEN;
        /* frame_rate/quick_mode left 0: units/semantics unverifiable
         * with ffplayer closed-source, and 0-as-unknown is the safest
         * reading; inventing values would confound the experiment. */

        errno = 0;
        int init_ret = ioctl(vdec_fd, VIDDEC_INIT, &vcfg);
        snprintf(vdec_buf, sizeof(vdec_buf),
                 "viddec: VIDDEC_INIT ret=%d errno=%d, calling VIDDEC_START ...",
                 init_ret, errno);
        tlog(vdec_buf);

        errno = 0;
        int start_ret = ioctl(vdec_fd, VIDDEC_START, 0);
        snprintf(vdec_buf, sizeof(vdec_buf),
                 "viddec: VIDDEC_START ret=%d errno=%d", start_ret, errno);
        tlog(vdec_buf);
        /* vdec_fd deliberately stays open: closing it may tear down
         * whatever state the init built. */
    }

    /* RGB565 = 2 bytes/pixel. Per PLATFORM_NOTES.md, libviddrv_imagedec.a
     * imports mmz_memalign/mmz_free, so this -- not plain heap -- is the
     * buffer source vidsink's own implementation actually uses. */
    size_t frame_size = (size_t)TEST_W * TEST_H * 2;

    /*
     * CORRECTED HISTORY (round 13's accidental control experiment): the
     * gradient -> black -> green sequence occurs even in a run where
     * ZERO pushes execute (round 13 hung in the viddec block above,
     * before allocating buffers or pushing anything, and the screen did
     * exactly the same thing). The black->green comes from the
     * DIS_SET_WIN_ONOFF call alone -- enabling the MAIN layer starts the
     * DE scanning an uninitialized (zeroed) internal YCbCr buffer, and
     * all-zero chroma renders as green. It was never our RGB565 green.
     * Rounds 3-12's "first push skipped, second push latches" reading
     * was a misattribution: NO push has ever reached the panel in any
     * round. The ~2s block inside VIDSINK_DISPLAY_FRAME (round 12's STC
     * deltas) plus never-seen ret=0 now reads as: enqueue, wait for a
     * consumer that doesn't exist, time out, drop.
     *
     * (Historical notes below kept for the per-round record; read them
     * through the lens of the correction above.)
     *
     * Round 3 (DIS_SET_WIN_ONOFF): first appearance of black->green --
     * now understood as the window-enable artifact, not our frames.
     * Round 4 double-buffered (two fixed mmz allocations, alternating
     * addresses): zero effect. Round 9 tried open/close /dev/vidsink per
     * push instead of one long-lived fd: also zero effect.
     *
     * The freeze is remarkably specific: it's not "shows red, then gets
     * stuck on red" -- every round, the *first* color to actually reach
     * the screen is green (index 1), never red (index 0), and then
     * nothing after that ever changes again, regardless of what's pushed
     * or how. That's consistent with exactly two hardware "display slots"
     * ever being consumed, once each, never recycled -- which lines up
     * with a recovered debug string from the very first binary recon:
     * "free_memory_size = 0x%lx frame_num=%ld", suggesting an internal,
     * bounded frame-buffer pool. If that pool is keyed off actual mmz
     * allocation/free calls (libviddrv_imagedec.a imports both
     * mmz_memalign *and* mmz_free) rather than off the ioctl call itself,
     * then reusing the same fixed allocations forever (as round 4's
     * "double buffering" did) would never look any different to it from
     * one static buffer -- it already has both physical addresses it's
     * ever going to get.
     *
     * Round 10 tried freeing + freshly reallocating each slot's buffer on
     * every push, so vidsink would see a never-before-seen allocation per
     * call: zero effect, identical freeze -- the internal-pool-keyed-on-
     * mmz-allocations theory is falsified too. Reverted (back to two
     * fixed buffers): besides not helping, freeing memory that an
     * asynchronous engine may still be scanning is a use-after-free
     * hazard, and round 10 was also the first round where the user
     * reported audible noise from the speaker at the push cadence --
     * possibly DMA/engine activity electrically coupling into the audio
     * amp, i.e. real per-push hardware work reading memory we were
     * churning.
     */
#define NUM_BUFS 2
    uint16_t *framebufs[NUM_BUFS];
    for (int i = 0; i < NUM_BUFS; i++) {
        framebufs[i] = mmz_memalign(MMZ_ID, 32, frame_size);
        if (!framebufs[i]) {
            fail("mmz_memalign", errno);
        }
    }
    tlog("mmz_memalign OK");
    led_blink(3, 200, 200);

    /* Solid RGB565 test colors (little-endian 16-bit values). Distinct
     * primaries + white make a R/G/B channel swap or endianness mistake
     * visually obvious rather than just "looks like a slightly wrong
     * shade". */
    static const uint16_t colors[] = {
        0xF800, /* red   */
        0x07E0, /* green */
        0x001F, /* blue  */
        0xFFFF, /* white */
    };
    static const char *const names[] = { "red", "green", "blue", "white" };
    const int num_colors = sizeof(colors) / sizeof(colors[0]);

    bool first_push_logged = false;
    int color_idx = 0;

    /*
     * Round 9: open/close /dev/vidsink fresh around each individual push
     * instead of one long-lived fd for the whole run -- zero effect,
     * identical freeze. Kept the per-push open/close since it's harmless
     * and closer to a real streaming caller's likely usage anyway.
     * Round 10 (fresh mmz allocation per push): zero effect, reverted --
     * see the buffer-allocation comment above. Round 11
     * (img_effect.mode = IMG_SHOW_NORMAL): zero effect, kept anyway
     * since it matches the only working in-tree caller.
     *
     * Round 12 tested the avsync-hold theory (vidsink's own library
     * imports avsync_get_stc_*, the STC lives in the audio driver):
     * falsified -- both STCs were free-running from boot, and manually
     * driving stc0 worked (visible in the log) while changing nothing on
     * screen. Its lasting contribution was the STC log itself, which
     * exposed that each loop iteration takes ~4s against a sleep(2) --
     * see the round 13 comments at the viddec init above and the push
     * timing measurement below.
     * (avsync_pause_stc is declared in avsync.h but NOT exported by any
     * blob -- nm shows no definition anywhere -- so it must not be
     * called: undefined reference at link time.)
     */
    while (1) {
        uint16_t color = colors[color_idx % num_colors];
        uint16_t *framebuf = framebufs[color_idx % NUM_BUFS];
        for (int i = 0; i < TEST_W * TEST_H; i++) {
            framebuf[i] = color;
        }

        /*
         * Round 12 result: both STCs were free-running from boot (so
         * "frames held against a stopped clock" is falsified), and
         * driving stc0 with avsync_set_stc_ms demonstrably worked (the
         * log shows the reset take effect) while changing nothing on
         * screen. The set-intervention is removed for round 13 -- it was
         * inert without a decoder session, but with viddec initialized
         * it might not be, and it would confound the experiment. The
         * reads stay: they're free, and they're also what exposed the
         * ~4s-per-iteration timing anomaly.
         */
        uint32_t stc0 = avsync_get_stc_ms(AVSYNC_STCID_0);
        uint32_t stc1 = avsync_get_stc_ms(AVSYNC_STCID_1);

        int fd = open("/dev/vidsink", O_WRONLY);
        if (fd < 0) {
            fail("open(/dev/vidsink) in loop", errno);
        }

        /*
         * Cache writeback before handing the buffer to hardware.
         * MMZ_FLUSH_CACHE (hcuapi/mmz.h) turned out to be a dead end: the
         * in-tree mmz driver (components/kernel/source/drivers/mmz/mmz.c)
         * never implements that ioctl case, it falls through to the
         * default "unsupported" branch. This is a monolithic RTOS image,
         * not a separate kernel/userspace address space, so the same
         * direct cpu_func.h calls the LVGL GE driver uses before handing a
         * CPU-written buffer to its own hardware block
         * (components/liblvgl/.../hcge/lv_gpu_hichip.h's cacheflush()
         * macro) apply here too: flush (writeback) then invalidate.
         * Without this, vidsink's hardware reads whatever was actually in
         * DRAM -- not the CPU's cached writes -- which shows up on screen
         * as stale/leftover content instead of the solid color just
         * written.
         */
        cache_flush((void *)framebuf, (uint32_t)frame_size);
        cache_invalidate((void *)framebuf, (uint32_t)frame_size);

        struct vframe_info vf;
        memset(&vf, 0, sizeof(vf));
        vf.pixfmt     = FF_PIX_FMT_RGB565LE;
        vf.width      = TEST_W;
        vf.height     = TEST_H;
        vf.src_width  = TEST_W;
        vf.src_height = TEST_H;
        vf.pixels[0]  = (uint8_t *)framebuf;
        vf.pitch[0]   = TEST_W * 2;
        vf.mode       = IMG_DIS_FULLSCREEN;
        vf.angle      = ROTATE_TYPE_0;
        vf.mirror     = MIRROR_TYPE_NONE;
        /*
         * Round 11: this field had been left memset-zeroed on every push
         * of every round -- and zero is IMG_SHOW_NULL, a *distinct* enum
         * value from IMG_SHOW_NORMAL (1), which is the one actually
         * documented as "No display style". Three converging reasons to
         * suspect NULL here is wrong:
         *   - the only working in-tree caller of this display path,
         *     api_logo_show() (com_api.c), sets IMG_SHOW_NORMAL
         *     explicitly rather than leaving 0;
         *   - "Show mode fail %d" was among the debug strings recovered
         *     from the closed blob (see PLATFORM_NOTES.md binary recon)
         *     -- the show-mode value has a real failure path inside the
         *     driver;
         *   - the imagedec plugin group has a dedicated "show" stage
         *     (imagedec_show.c in the recovered source layout), and an
         *     unhandled/null mode there stalling after the initial
         *     frames would look exactly like what every round has seen.
         */
        vf.img_effect.mode = IMG_SHOW_NORMAL;
        /*
         * First hardware test left src_area/dst_area zeroed on the
         * assumption that preview_enable=false makes them unused. Real
         * result: a smoothly-interpolated rainbow gradient rather than the
         * intended solid color, on a device with the LED (main-loop-alive)
         * signal solid -- the classic signature of a scaler stretching a
         * degenerate (0x0) source rectangle across the full destination.
         * Set both explicitly to the full frame instead of relying on that
         * assumption.
         */
        vf.src_area.x = 0;
        vf.src_area.y = 0;
        vf.src_area.w = TEST_W;
        vf.src_area.h = TEST_H;
        vf.dst_area.x = 0;
        vf.dst_area.y = 0;
        vf.dst_area.w = TEST_W;
        vf.dst_area.h = TEST_H;

        /*
         * Round 13 diagnostic: time the push ioctl itself. Round 12's
         * STC deltas showed ~4s per loop iteration against a sleep(2) --
         * ~2 unaccounted seconds per push. If it's this call blocking,
         * push_ms will say so directly, and a driver that waits ~2s then
         * gives up would also recast ret=1 as "timed out/dropped" (we
         * have never once seen ret=0).
         */
        struct timeval push_t0, push_t1;
        gettimeofday(&push_t0, NULL);
        errno = 0;
        int ret = ioctl(fd, VIDSINK_DISPLAY_FRAME, &vf);
        int push_errno = errno;
        gettimeofday(&push_t1, NULL);
        long push_ms = (push_t1.tv_sec - push_t0.tv_sec) * 1000L +
                       (push_t1.tv_usec - push_t0.tv_usec) / 1000L;

        /*
         * Read-only diagnostic, no behavior change: does the driver
         * itself think it's hit end-of-stream? If this flips to nonzero
         * right around when the panel stops updating, that's a strong
         * hint the pipeline is stalling on the driver side rather than
         * our pushes silently going nowhere.
         */
        int eos = -1;
        int eos_ret = ioctl(fd, VIDSINK_CHECK_EOS, &eos);

        char buf[224];
        snprintf(buf, sizeof(buf),
                 "push #%d color=%s ret=%d errno=%d push_ms=%ld eos_ret=%d eos=%d stc0=%lu stc1=%lu",
                 color_idx, names[color_idx % num_colors], ret, push_errno, push_ms, eos_ret, eos,
                 (unsigned long)stc0, (unsigned long)stc1);
        tlog(buf);

        if (!first_push_logged) {
            led_blink(4, 200, 200);
            first_push_logged = true;
        }

        led_set(true); /* solid on: main loop reached, still alive */

        /*
         * Rounds 5-8 (VIDSINK_CHECK_EOS, VIDSINK_DISABLE_IMG_EFFECT,
         * DIS_NOTIFY_VBLANK with both a fixed ioctl argument and an
         * O_RDWR /dev/dis fd) all left the freeze at color index 1 and
         * the ioctl status (ret=1/errno=0/eos=0) completely unchanged --
         * see docs/PLATFORM_NOTES.md for the full history. Closing the
         * per-push fd here for round 9's open/close-per-push experiment
         * (see the comment above this loop).
         */
        close(fd);

        color_idx++;
        sleep(2);
    }
}
