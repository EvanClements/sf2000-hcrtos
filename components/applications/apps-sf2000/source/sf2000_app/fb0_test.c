/*
 * fb0 proof-of-concept -- the pivot after 14 rounds against the closed
 * vidsink/viddec blobs (see docs/PLATFORM_NOTES.md): prove we can put
 * arbitrary CPU-rendered pixels on the SF2000's panel through the fb0
 * layer instead.
 *
 * Why this path should work when vidsink didn't:
 *   - The kernel-side driver is fully open source and in this tree
 *     (components/kernel/source/drivers/video/hc16xx_fb.c) -- no blob
 *     behavior to reverse-engineer.
 *   - The stock UI provably renders through it (LVGL's
 *     lv_drivers/display/fbdev_rtos.c, FBDEV_PATH "/dev/fb0") -- this
 *     file follows that working driver's call sequence exactly.
 *   - The hardware layer natively supports RGB565 (HCFB_FMT_RGB565;
 *     hc16xx_fb.c maps var.green.length == 6 straight to it), which is
 *     precisely a libretro core's natural output format.
 *
 * Expected on success: the LCD cycles solid red / green / blue / white
 * every 2 seconds. That's the whole point -- if this works, the project
 * has its video output path.
 *
 * Reporting channels (same scheme as vidsink_test.c -- no UART):
 *   1. The LCD itself.
 *   2. Charging LED (PINPAD_L00):
 *        1 blink  -- starting
 *        2 blinks -- /dev/fb0 opened
 *        3 blinks -- configured (RGB565 320x240) + mmap'd
 *        4 blinks -- first fill written + unblanked
 *        fast blink forever -- a setup step failed; check the log
 *        solid on -- main loop alive, cycling colors
 *   3. fsync'd log at media/mmcblk0p2/fb0_test.log.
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
#include <sys/mman.h>

#include <kernel/fb.h>
#include <hcuapi/fb.h>
#include <hcuapi/dis.h>
#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>
#include <cpu_func.h>

#include "fb0_test.h"

#define LOG_PATH   "media/mmcblk0p2/fb0_test.log"
#define TEST_W     320
#define TEST_H     240

static FILE *g_log = NULL;

static void tlog(const char *msg)
{
    printf("[fb0_test] %s\n", msg);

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

static void fail(const char *step, int err)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "FAILED at: %s (errno=%d)", step, err);
    tlog(buf);

    while (1) {
        led_blink(1, 100, 100);
    }
}

void fb0_test_run(void)
{
    char buf[192];

    gpio_configure(PINPAD_L00, GPIO_DIR_OUTPUT);
    led_set(false);

    g_log = fopen(LOG_PATH, "w");

    tlog("fb0_test: starting");
    led_blink(1, 200, 200);

    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        fail("open(/dev/fb0)", errno);
    }
    tlog("open(/dev/fb0) OK");
    led_blink(2, 200, 200);

    struct fb_var_screeninfo vinfo;
    memset(&vinfo, 0, sizeof(vinfo));
    errno = 0;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        fail("FBIOGET_VSCREENINFO", errno);
    }
    snprintf(buf, sizeof(buf),
             "initial vinfo: %lux%lu virtual %lux%lu bpp=%lu r%lu/g%lu/b%lu/a%lu",
             (unsigned long)vinfo.xres, (unsigned long)vinfo.yres,
             (unsigned long)vinfo.xres_virtual, (unsigned long)vinfo.yres_virtual,
             (unsigned long)vinfo.bits_per_pixel,
             (unsigned long)vinfo.red.length, (unsigned long)vinfo.green.length,
             (unsigned long)vinfo.blue.length, (unsigned long)vinfo.transp.length);
    tlog(buf);

    /*
     * Request 320x240 RGB565. hc16xx_fb.c's format mapping keys off the
     * bitfield lengths: bits_per_pixel == 16 && green.length == 6 ->
     * HCFB_FMT_RGB565 (a native hardware format on this layer). This
     * differs from the LVGL config, which uses ARGB1555/ARGB4444 because
     * the UI wants per-pixel alpha over video; a libretro core wants
     * plain fullscreen RGB565 with no alpha, so RGB565 it is.
     */
    vinfo.xres = TEST_W;
    vinfo.yres = TEST_H;
    vinfo.xres_virtual = TEST_W;
    vinfo.yres_virtual = TEST_H; /* single buffer for the POC; double-buffer + FBIOPAN_DISPLAY is the follow-up */
    vinfo.xoffset = 0;
    vinfo.yoffset = 0;
    vinfo.bits_per_pixel = 16;
    vinfo.red.length = 5;
    vinfo.green.length = 6;
    vinfo.blue.length = 5;
    vinfo.transp.length = 0;

    errno = 0;
    if (ioctl(fd, FBIOPUT_VSCREENINFO, &vinfo) < 0) {
        fail("FBIOPUT_VSCREENINFO", errno);
    }
    /* Re-read: the driver's check_var may have adjusted fields. */
    errno = 0;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        fail("FBIOGET_VSCREENINFO (re-read)", errno);
    }
    snprintf(buf, sizeof(buf),
             "after put: %lux%lu bpp=%lu r%lu/g%lu/b%lu/a%lu",
             (unsigned long)vinfo.xres, (unsigned long)vinfo.yres,
             (unsigned long)vinfo.bits_per_pixel,
             (unsigned long)vinfo.red.length, (unsigned long)vinfo.green.length,
             (unsigned long)vinfo.blue.length, (unsigned long)vinfo.transp.length);
    tlog(buf);

    struct fb_fix_screeninfo finfo;
    memset(&finfo, 0, sizeof(finfo));
    errno = 0;
    if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) < 0) {
        fail("FBIOGET_FSCREENINFO", errno);
    }
    snprintf(buf, sizeof(buf), "finfo: smem_start=0x%08lx smem_len=%lu line_length=%lu",
             (unsigned long)finfo.smem_start, (unsigned long)finfo.smem_len,
             (unsigned long)finfo.line_length);
    tlog(buf);

    /*
     * 1:1 scale, same call the working LVGL driver makes
     * (fbdev_calc_scale): fb size -> screen size via /dev/dis. On this
     * panel both should be 320x240, i.e. identity, but setting it
     * explicitly beats inheriting whatever the boot path left.
     */
    int dis_fd = open("/dev/dis", O_RDWR);
    if (dis_fd >= 0) {
        struct dis_screen_info screen;
        memset(&screen, 0, sizeof(screen));
        screen.distype = DIS_TYPE_HD;
        errno = 0;
        if (ioctl(dis_fd, DIS_GET_SCREEN_INFO, &screen) == 0) {
            hcfb_scale_t scale_param;
            scale_param.h_div = (uint16_t)vinfo.xres;
            scale_param.v_div = (uint16_t)vinfo.yres;
            scale_param.h_mul = screen.area.w;
            scale_param.v_mul = screen.area.h;
            errno = 0;
            int sret = ioctl(fd, HCFBIOSET_SCALE, &scale_param);
            snprintf(buf, sizeof(buf),
                     "screen=%ux%u; HCFBIOSET_SCALE(%u/%u -> %u/%u) ret=%d errno=%d",
                     screen.area.w, screen.area.h,
                     scale_param.h_div, scale_param.v_div,
                     scale_param.h_mul, scale_param.v_mul, sret, errno);
            tlog(buf);
        } else {
            snprintf(buf, sizeof(buf), "DIS_GET_SCREEN_INFO failed errno=%d (skipping scale)", errno);
            tlog(buf);
        }
        close(dis_fd);
    } else {
        snprintf(buf, sizeof(buf), "open(/dev/dis) failed errno=%d (skipping scale)", errno);
        tlog(buf);
    }

    /* Cached mmap + explicit flush after writes -- same choice as the
     * working LVGL driver (fbdev_rtos.c). */
    errno = 0;
    (void)ioctl(fd, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_CACHE);

    size_t map_len = finfo.smem_len;
    errno = 0;
    uint8_t *fbp = (uint8_t *)mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if ((intptr_t)fbp == -1 || fbp == NULL) {
        fail("mmap(/dev/fb0)", errno);
    }
    snprintf(buf, sizeof(buf), "mmap OK: %p len=%lu", (void *)fbp, (unsigned long)map_len);
    tlog(buf);
    led_blink(3, 200, 200);

    /* RGB565, same distinct primaries + white as vidsink_test so a
     * channel-order mistake is visually obvious. */
    static const uint16_t colors[] = {
        0xF800, /* red   */
        0x07E0, /* green */
        0x001F, /* blue  */
        0xFFFF, /* white */
    };
    static const char *const names[] = { "red", "green", "blue", "white" };
    const int num_colors = sizeof(colors) / sizeof(colors[0]);

    bool unblanked = false;
    int color_idx = 0;

    while (1) {
        uint16_t color = colors[color_idx % num_colors];

        /* Respect line_length: the driver's row stride can exceed
         * xres * 2 bytes. */
        for (uint32_t y = 0; y < vinfo.yres; y++) {
            uint16_t *row = (uint16_t *)(fbp + y * finfo.line_length);
            for (uint32_t x = 0; x < vinfo.xres; x++) {
                row[x] = color;
            }
        }
        cache_flush((void *)fbp, (uint32_t)(vinfo.yres * finfo.line_length));

        /* The layer starts blanked; unblank after the first real frame
         * is in memory, exactly like the working LVGL driver does on its
         * first flush. */
        if (!unblanked) {
            errno = 0;
            int bret = ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);
            snprintf(buf, sizeof(buf), "FBIOBLANK(UNBLANK) ret=%d errno=%d", bret, errno);
            tlog(buf);
            unblanked = true;
            led_blink(4, 200, 200);
        }

        snprintf(buf, sizeof(buf), "fill #%d color=%s done", color_idx, names[color_idx % num_colors]);
        tlog(buf);

        led_set(true); /* solid on: loop alive */

        color_idx++;
        sleep(2);
    }
}
