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

#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>
#include <hcuapi/vidsink.h>
#include <hcuapi/pixfmt.h>
#include <hcuapi/mmz.h>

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

    /* RGB565 = 2 bytes/pixel. Per PLATFORM_NOTES.md, libviddrv_imagedec.a
     * imports mmz_memalign/mmz_free, so this -- not plain heap -- is the
     * buffer source vidsink's own implementation actually uses. */
    size_t frame_size = (size_t)TEST_W * TEST_H * 2;
    uint16_t *framebuf = mmz_memalign(MMZ_ID, 32, frame_size);
    if (!framebuf) {
        fail("mmz_memalign", errno);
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
        for (int i = 0; i < TEST_W * TEST_H; i++) {
            framebuf[i] = color;
        }

        /*
         * NOTE: no explicit cache flush before this push. mmz.h exposes an
         * MMZ_FLUSH_CACHE ioctl, but it needs a device fd we haven't
         * confirmed the path for, and the plain mmz_memalign()/mmz_free()
         * functions (unconditionally declared, not gated behind
         * __HCRTOS__) are the ones libviddrv_imagedec.a itself imports --
         * they're the intended direct API here, not a Linux-style
         * ioctl-per-operation path. If the pushed colors look stale, torn,
         * or don't match what was just written, that's diagnostic in
         * itself: it means cache coherency needs to be handled explicitly
         * before this call, which should get logged as a finding.
         */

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
        /* src_area/dst_area left zeroed: preview_enable is false (0), so
         * per the header these should be unused and width/height/mode
         * should govern the whole-screen case -- unconfirmed assumption. */

        errno = 0;
        int ret = ioctl(fd, VIDSINK_DISPLAY_FRAME, &vf);

        char buf[128];
        snprintf(buf, sizeof(buf), "push #%d color=%s ret=%d errno=%d",
                 color_idx, names[color_idx % num_colors], ret, errno);
        tlog(buf);

        if (!first_push_logged) {
            led_blink(4, 200, 200);
            first_push_logged = true;
        }

        led_set(true); /* solid on: main loop reached, still alive */

        color_idx++;
        sleep(2);
    }
}
