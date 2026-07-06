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
     * sitting in $a2. See the DIS_NOTIFY_VBLANK call below for where this
     * garbage-argument bug actually bit us.
     */
    int effect_ret = ioctl(fd, VIDSINK_DISABLE_IMG_EFFECT, 0);
    char effect_buf[96];
    snprintf(effect_buf, sizeof(effect_buf), "VIDSINK_DISABLE_IMG_EFFECT ret=%d errno=%d", effect_ret, errno);
    tlog(effect_buf);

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
     * Round 7: DIS_NOTIFY_VBLANK failed with a deterministic ret=-1
     * errno=1 (EPERM) even after fixing the missing ioctl argument (see
     * below) -- so the garbage argument wasn't the actual cause of the
     * rejection after all, just an independent bug worth fixing (it did
     * make the visible flicker go away). Every *other* real /dev/dis
     * caller in this tree (fbdev.c x2, fbdev_rtos.c, keystone_sw_fix.c,
     * showlogo.c, and com_api.c's own DIS_SET_ZOOM caller) opens it
     * O_RDWR; api_dis_show_onoff() -- the one place this test's O_WRONLY
     * came from -- is the sole O_WRONLY outlier, and it only ever issues
     * DIS_SET_WIN_ONOFF (a one-shot "set" call), never a blocking
     * wait/notify. Try O_RDWR, since DIS_NOTIFY_VBLANK is conceptually a
     * read-side wait rather than a one-shot write.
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
    /* dis_fd stays open -- round 6 uses it below to pace pushes on DIS_NOTIFY_VBLANK. */

    /* RGB565 = 2 bytes/pixel. Per PLATFORM_NOTES.md, libviddrv_imagedec.a
     * imports mmz_memalign/mmz_free, so this -- not plain heap -- is the
     * buffer source vidsink's own implementation actually uses. */
    size_t frame_size = (size_t)TEST_W * TEST_H * 2;

    /*
     * Round 3 (DIS_SET_WIN_ONOFF) got real, changing content onto the
     * panel for the first time -- gradient, then black, then solid green
     * -- but then froze on green forever, despite the log showing the
     * color argument continuing to cycle red/green/blue/white with
     * ret=1/errno=0 on every push. The one buffer allocated here was
     * reused (overwritten in place) for every single push, so every call
     * handed the driver the exact same pointer in vf.pixels[0] -- only
     * the bytes at that address differed. Per the binary-recon notes
     * above, vidsink.c's plugin group was originally built for
     * still-image/thumbnail display, where "push once to a static
     * buffer" is the normal usage pattern; it's plausible the driver
     * treats a repeated identical pointer as "nothing new" after an
     * initial buffer latches, and simply keeps scanning out whatever it
     * last locked onto rather than re-reading memory contents every
     * frame. Double-buffer instead: alternate between two distinct mmz
     * allocations so every push hands the driver a genuinely different
     * address.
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

    while (1) {
        uint16_t color = colors[color_idx % num_colors];
        uint16_t *framebuf = framebufs[color_idx % NUM_BUFS];
        for (int i = 0; i < TEST_W * TEST_H; i++) {
            framebuf[i] = color;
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

        errno = 0;
        int ret = ioctl(fd, VIDSINK_DISPLAY_FRAME, &vf);

        /*
         * Read-only diagnostic, no behavior change: does the driver
         * itself think it's hit end-of-stream? If this flips to nonzero
         * right around when the panel stops updating, that's a strong
         * hint the pipeline is stalling on the driver side rather than
         * our pushes silently going nowhere.
         */
        int eos = -1;
        int eos_ret = ioctl(fd, VIDSINK_CHECK_EOS, &eos);

        char buf[160];
        snprintf(buf, sizeof(buf), "push #%d color=%s ret=%d errno=%d eos_ret=%d eos=%d",
                 color_idx, names[color_idx % num_colors], ret, errno, eos_ret, eos);
        tlog(buf);

        if (!first_push_logged) {
            led_blink(4, 200, 200);
            first_push_logged = true;
        }

        led_set(true); /* solid on: main loop reached, still alive */

        /*
         * Round 5 added VIDSINK_CHECK_EOS and VIDSINK_DISABLE_IMG_EFFECT --
         * neither changed anything: ret=1/errno=0/eos=0 on all 57 pushes
         * logged, identical gradient/black/green/frozen sequence on
         * screen. The ioctl layer reports literally indistinguishable
         * "success" for the push that visibly landed and the 55 after it
         * that didn't -- whatever's actually stalling is invisible to any
         * status this driver reports back.
         *
         * Round 6: pace on DIS_NOTIFY_VBLANK instead of a free-running
         * sleep(). This was flagged as an open question from the very
         * first binary recon (VE_INTR is a real, interrupt-driven import
         * -- frame completion may not be synchronous with the ioctl
         * returning) and never actually tried. If vidsink's internal
         * queue/commit step only advances when something drains a vblank
         * event, free-running pushes with no caller ever touching
         * DIS_NOTIFY_VBLANK could leave that mechanism completely idle,
         * which would explain a stall that's invisible at the vidsink
         * ioctl layer -- the problem would be one level up, in the
         * display timing path, not in vidsink's own accounting.
         * Log whether this call blocks (elapsed_ms) as well as its
         * ret/errno: an instant return means it's not actually waiting for
         * vsync, which would rule this out fast.
         *
         * Round 6 result: ret=-1 errno=1 (EPERM) every single time, but a
         * consistent ~11ms elapsed rather than an instant rejection --
         * and this call was originally made with only two arguments (no
         * explicit data word), the same missing-vararg bug as the
         * VIDSINK_DISABLE_IMG_EFFECT call above.
         *
         * Round 7 result: passing an explicit 0 argument made the visible
         * flicker go away (confirms the garbage-argument bug was real and
         * worth fixing), but EPERM persisted, identically, every time --
         * so the argument value was never the actual cause of the
         * rejection. See the O_RDWR fix on this function's /dev/dis open
         * call above for round 8's actual next attempt.
         */
        struct timeval vb_before, vb_after;
        gettimeofday(&vb_before, NULL);
        errno = 0;
        int vblank_ret = ioctl(dis_fd, DIS_NOTIFY_VBLANK, 0);
        int vblank_errno = errno;
        gettimeofday(&vb_after, NULL);
        long elapsed_ms = (vb_after.tv_sec - vb_before.tv_sec) * 1000L +
                           (vb_after.tv_usec - vb_before.tv_usec) / 1000L;

        char vb_buf[96];
        snprintf(vb_buf, sizeof(vb_buf), "DIS_NOTIFY_VBLANK ret=%d errno=%d elapsed_ms=%ld",
                 vblank_ret, vblank_errno, elapsed_ms);
        tlog(vb_buf);

        color_idx++;
        sleep(2);
    }
}
