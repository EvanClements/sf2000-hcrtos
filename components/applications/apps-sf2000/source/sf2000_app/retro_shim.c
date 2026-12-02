/*
 * retro_shim.c -- libretro frontend shim for the SF2000 (hcrtos).
 *
 * Implementation notes (all sequences follow docs/PLATFORM_NOTES.md, the
 * proven-on-hardware recipes):
 *
 *   fb0     : 320x240 RGB565 (green.length==6 selects HCFB_FMT_RGB565),
 *             yres_virtual = 2*yres for double buffering, cached mmap,
 *             explicit cache_flush() after CPU writes, FBIOPAN_DISPLAY to
 *             flip, FBIO_WAITFORVSYNC to pace.
 *   audsink : lazy init on first audio callback (needs the core's sample
 *             rate), S16LE stereo, AUDSINK_IOCTL_XFER with poll(POLLOUT)
 *             backpressure, mono downmix for the single speaker.
 *   input   : sf2000_input module (debounced 12-bit shift-register mask).
 *   hcge    : optional -- /dev/ge stretch-blit for scaling/format convert.
 *             Falls back to a CPU nearest-neighbour + format convert.
 *
 * Cache coherency is manual on this SoC:
 *   - CPU writes -> cache_flush() before hardware (scanout/GE) reads.
 *   - GE (DMA) writes -> cache_invalidate() before the CPU reads again.
 *
 * Single-threaded: retro_run() invokes the callbacks synchronously from
 * the caller's thread; retro_shim_present() runs in the same thread.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <kernel/fb.h>
#include <hcuapi/fb.h>
#include <hcuapi/dis.h>
#include <hcuapi/audsink.h>
#include <hcuapi/snd.h>
#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>
#include <hcge/ge_api.h>
#include <cpu_func.h>

#include "sf2000_input.h"
#include "retro_shim.h"
#include "module_loader.h"

/* ------------------------------------------------------------------ */
/* Constants                                                          */
/* ------------------------------------------------------------------ */

#define FB_DEV        "/dev/fb0"
#define DIS_DEV       "/dev/dis"
#define AUDSINK_DEV   "/dev/audsink"

#define FB_W          320
#define FB_H          240
#define FB_BPP        16

#define DEFAULT_AUDIO_RATE   44100
#define AUDIO_PERIOD_SIZE    4096
#define AUDIO_PERIODS        8
#define AUDIO_START_THRESH   2

/* System/save directories exposed to cores. */
#define SYSTEM_DIR    "/mnt/sda1/bios"
#define SAVE_DIR      "/mnt/sda1/saves"

/* ------------------------------------------------------------------ */
/* State                                                              */
/* ------------------------------------------------------------------ */

struct retro_shim {
    /* video */
    int                  fb_fd;
    uint8_t             *fb_mmap;
    size_t               fb_map_len;
    size_t               fb_line_length;   /* bytes per row (finfo.line_length) */
    uint32_t             fb_phys;          /* finfo.smem_start (physical) */
    size_t               buf_stride;       /* FB_H * line_length */
    int                  back;             /* current back buffer index (0/1) */
    bool                 fb_unblanked;
    struct fb_var_screeninfo vinfo;

    /* hcge (optional) */
    hcge_context        *ge;
    bool                 ge_ok;

    /* audio */
    int                  audsink_fd;
    unsigned             audio_rate;

    /* current core frame (written by video_refresh, read by present) */
    const void          *frame;
    unsigned             frame_w, frame_h;
    size_t               frame_pitch;      /* in pixels (libretro convention) */
    enum retro_pixel_format pixfmt;
    bool                 frame_ready;

    /* core geometry */
    unsigned             geom_w, geom_h;
    float                fps;
};

static retro_shim_t *g_shim;   /* libretro callbacks have no user-data arg */

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint32_t virt_to_phys(const void *p)
{
    uint32_t a = (uint32_t)(uintptr_t)p;
    /* kseg0 (cached) and kseg1 (uncached) are both direct-mapped to the
     * low 512 MB of physical space; strip the segment prefix. */
    if (a >= 0x80000000u && a < 0xa0000000u)
        return a - 0x80000000u;
    if (a >= 0xa0000000u && a < 0xc0000000u)
        return a - 0xa0000000u;
    return a; /* assume already physical */
}

static unsigned px_bytes(enum retro_pixel_format fmt)
{
    return fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
}

static uint32_t get_px(const uint8_t *row, unsigned x, enum retro_pixel_format fmt)
{
    switch (fmt) {
    case RETRO_PIXEL_FORMAT_XRGB8888:
        return ((const uint32_t *)row)[x];
    default: /* RGB565 / 0RGB1555 are both 16 bpp */
        return ((const uint16_t *)row)[x];
    }
}

static uint16_t to_rgb565(enum retro_pixel_format fmt, uint32_t px)
{
    switch (fmt) {
    case RETRO_PIXEL_FORMAT_RGB565:
        return (uint16_t)px;
    case RETRO_PIXEL_FORMAT_0RGB1555:
        /* 0RRRRRGGGGGBBBBB -> RRRRRGGGGGGBBBBB (G promoted 5->6 bits) */
        return (uint16_t)(((px & 0x7C00) << 1) |
                          ((px & 0x03E0) << 1) |
                           (px & 0x001F));
    case RETRO_PIXEL_FORMAT_XRGB8888:
        return (uint16_t)(((px >> 8) & 0xF800) |
                          ((px >> 5) & 0x07E0) |
                          ((px >> 3) & 0x001F));
    default:
        return 0;
    }
}

static HCGESurfacePixelFormat ge_format(enum retro_pixel_format fmt)
{
    switch (fmt) {
    case RETRO_PIXEL_FORMAT_RGB565:    return HCGE_DSPF_RGB16;
    case RETRO_PIXEL_FORMAT_0RGB1555:  return HCGE_DSPF_ARGB1555;
    case RETRO_PIXEL_FORMAT_XRGB8888:  return HCGE_DSPF_RGB32;
    default:                           return HCGE_DSPF_RGB16;
    }
}

/* ------------------------------------------------------------------ */
/* fb0 / video                                                        */
/* ------------------------------------------------------------------ */

static int fb_init(retro_shim_t *s)
{
    int fd = open(FB_DEV, O_RDWR);
    if (fd < 0)
        return -1;

    struct fb_var_screeninfo vinfo;
    memset(&vinfo, 0, sizeof(vinfo));
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0)
        goto fail;

    /* 320x240 RGB565, two stacked buffers for pan flipping. */
    vinfo.xres = FB_W;
    vinfo.yres = FB_H;
    vinfo.xres_virtual = FB_W;
    vinfo.yres_virtual = FB_H * 2;
    vinfo.xoffset = 0;
    vinfo.yoffset = 0;
    vinfo.bits_per_pixel = FB_BPP;
    vinfo.red.length = 5;
    vinfo.green.length = 6;   /* the RGB565 selector */
    vinfo.blue.length = 5;
    vinfo.transp.length = 0;

    if (ioctl(fd, FBIOPUT_VSCREENINFO, &vinfo) < 0)
        goto fail;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) < 0)   /* driver may adjust */
        goto fail;

    struct fb_fix_screeninfo finfo;
    memset(&finfo, 0, sizeof(finfo));
    if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) < 0)
        goto fail;

    /* 1:1 scale via /dev/dis (same call the working LVGL driver makes). */
    int dis_fd = open(DIS_DEV, O_RDWR);
    if (dis_fd >= 0) {
        struct dis_screen_info screen;
        memset(&screen, 0, sizeof(screen));
        screen.distype = DIS_TYPE_HD;
        if (ioctl(dis_fd, DIS_GET_SCREEN_INFO, &screen) == 0) {
            hcfb_scale_t scale;
            scale.h_div = (uint16_t)vinfo.xres;
            scale.v_div = (uint16_t)vinfo.yres;
            scale.h_mul = screen.area.w;
            scale.v_mul = screen.area.h;
            (void)ioctl(fd, HCFBIOSET_SCALE, &scale);
        }
        close(dis_fd);
    }

    /* Cached mmap + explicit flush after CPU writes. */
    (void)ioctl(fd, HCFBIOSET_MMAP_CACHE, HCFB_MMAP_CACHE);
    size_t map_len = finfo.smem_len;
    uint8_t *fbp = (uint8_t *)mmap(0, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fbp == MAP_FAILED || fbp == NULL)
        goto fail;

    s->fb_fd = fd;
    s->fb_mmap = fbp;
    s->fb_map_len = map_len;
    s->fb_line_length = finfo.line_length;
    s->fb_phys = (uint32_t)finfo.smem_start;
    s->buf_stride = (size_t)FB_H * finfo.line_length;
    s->back = 0;
    s->fb_unblanked = false;
    s->vinfo = vinfo;
    return 0;

fail:
    close(fd);
    return -1;
}

static void present_cpu(retro_shim_t *s)
{
    uint8_t  *dst = s->fb_mmap + (size_t)s->back * s->buf_stride;
    const uint8_t *src = (const uint8_t *)s->frame;
    const unsigned sw = s->frame_w, sh = s->frame_h;
    const size_t src_stride = s->frame_pitch * px_bytes(s->pixfmt);

    /* Nearest-neighbour scale + convert to RGB565. */
    for (unsigned y = 0; y < FB_H; y++) {
        unsigned sy = (unsigned)((uint64_t)y * sh / FB_H);
        uint16_t *drow = (uint16_t *)(dst + y * s->fb_line_length);
        const uint8_t *srow = src + sy * src_stride;
        for (unsigned x = 0; x < FB_W; x++) {
            unsigned sx = (unsigned)((uint64_t)x * sw / FB_W);
            drow[x] = to_rgb565(s->pixfmt, get_px(srow, sx, s->pixfmt));
        }
    }
    /* CPU wrote the back buffer; make it visible to the scanout hardware. */
    cache_flush(dst, (uint32_t)s->buf_stride);
}

static void present_ge(retro_shim_t *s)
{
    /* The GE reads/writes via DMA, bypassing the CPU cache. */
    cache_flush((void *)s->frame, (uint32_t)(s->frame_pitch * px_bytes(s->pixfmt) * s->frame_h));

    hcge_state st;
    memset(&st, 0, sizeof(st));

    st.source.config.format = ge_format(s->pixfmt);
    st.source.config.size.w = (int)s->frame_w;
    st.source.config.size.h = (int)s->frame_h;
    st.src.phys = virt_to_phys(s->frame);
    st.src.pitch = (unsigned)(s->frame_pitch * px_bytes(s->pixfmt));

    st.destination.config.format = HCGE_DSPF_RGB16;
    st.destination.config.size.w = FB_W;
    st.destination.config.size.h = FB_H;
    st.dst.phys = s->fb_phys + (uint32_t)((size_t)s->back * s->buf_stride);
    st.dst.pitch = (unsigned)s->fb_line_length;

    st.blittingflags = HCGE_DSBLIT_NOFX;
    st.render_options = HCGE_DSRO_SMOOTH_UPSCALE | HCGE_DSRO_SMOOTH_DOWNSCALE;

    hcge_set_state(s->ge, &st, HCGE_DFXL_STRETCHBLIT);

    HCGERectangle srect = { 0, 0, (int)s->frame_w, (int)s->frame_h };
    HCGERectangle drect = { 0, 0, FB_W, FB_H };

    hcge_stretch_blit(s->ge, &srect, &drect);
    hcge_engine_sync(s->ge);

    /* GE (DMA) wrote the back buffer; drop stale CPU cache lines so a
     * later CPU access (or fallback to the CPU path) sees the real data. */
    cache_invalidate(s->fb_mmap + (size_t)s->back * s->buf_stride,
                     (uint32_t)s->buf_stride);
}

static void fb_flip(retro_shim_t *s)
{
    s->vinfo.xoffset = 0;
    s->vinfo.yoffset = (uint32_t)s->back * FB_H;

    if (!s->fb_unblanked) {
        /* Layer starts blanked; unblank after the first real frame. */
        (void)ioctl(s->fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
        s->fb_unblanked = true;
    }

    (void)ioctl(s->fb_fd, FBIOPAN_DISPLAY, &s->vinfo);
    (void)ioctl(s->fb_fd, FBIO_WAITFORVSYNC, 0);

    s->back ^= 1;
}

/* ------------------------------------------------------------------ */
/* Audio                                                              */
/* ------------------------------------------------------------------ */

static int audio_init(retro_shim_t *s)
{
    int fd = open(AUDSINK_DEV, O_WRONLY);
    if (fd < 0)
        return -1;

    struct audsink_init_params ip;
    memset(&ip, 0, sizeof(ip));
    ip.snd_devs   = AUDSINK_SND_DEVBIT_I2SO;
    ip.sync_type  = AVSYNC_TYPE_FREERUN;
    ip.pcm.access = SND_PCM_ACCESS_RW_INTERLEAVED;
    ip.pcm.format = SND_PCM_FORMAT_S16;
    ip.pcm.codec_id = HC_AVCODEC_ID_PCM_S16LE;
    ip.pcm.rate   = s->audio_rate;
    ip.pcm.channels = 2;
    ip.pcm.bitdepth = 16;
    ip.pcm.period_size = AUDIO_PERIOD_SIZE;
    ip.pcm.periods     = AUDIO_PERIODS;
    ip.pcm.start_threshold = AUDIO_START_THRESH;

    if (ioctl(fd, AUDSINK_IOCTL_INIT, &ip) < 0) {
        close(fd);
        return -1;
    }

    /* Single speaker: (L+R)/2 on both channels. */
    (void)ioctl(fd, AUDSINK_IOCTL_SETDUPLICATE, AUDSINK_PCM_DUPLICATE_MONO);

    /* Speaker gate: R07 low = on, T07 high (see PLATFORM_NOTES). */
    gpio_configure(PINPAD_R07, GPIO_DIR_OUTPUT);
    gpio_set_output(PINPAD_R07, 0);
    gpio_configure(PINPAD_T07, GPIO_DIR_OUTPUT);
    gpio_set_output(PINPAD_T07, 1);

    s->audsink_fd = fd;
    return 0;
}

static void audio_push(retro_shim_t *s, const int16_t *data, size_t frames)
{
    if (s->audsink_fd < 0 && audio_init(s) < 0)
        return;

    struct audsink_xfer xf;
    xf.data      = (void *)data;
    xf.frames    = frames;
    xf.pitch     = 0;
    xf.tstamp_ms = 0;

    if (ioctl(s->audsink_fd, AUDSINK_IOCTL_XFER, &xf) < 0) {
        /* Buffer full: wait for the sink to drain, then retry once. */
        struct pollfd pfd;
        pfd.fd = s->audsink_fd;
        pfd.events = POLLOUT;
        poll(&pfd, 1, -1);
        (void)ioctl(s->audsink_fd, AUDSINK_IOCTL_XFER, &xf);
    }
}

/* ------------------------------------------------------------------ */
/* Input                                                              */
/* ------------------------------------------------------------------ */

static int16_t shim_input_state(unsigned port, unsigned device,
                                unsigned index, unsigned id)
{
    if (port != 0 || index != 0)
        return 0;

    uint16_t held = sf2000_input_state();

    switch (device) {
    case RETRO_DEVICE_JOYPAD:
        switch (id) {
        case RETRO_DEVICE_ID_JOYPAD_B:      return (held >> SF2000_BTN_B)      & 1;
        case RETRO_DEVICE_ID_JOYPAD_Y:      return (held >> SF2000_BTN_Y)      & 1;
        case RETRO_DEVICE_ID_JOYPAD_SELECT: return (held >> SF2000_BTN_SELECT) & 1;
        case RETRO_DEVICE_ID_JOYPAD_START:  return (held >> SF2000_BTN_START)  & 1;
        case RETRO_DEVICE_ID_JOYPAD_UP:     return (held >> SF2000_BTN_UP)     & 1;
        case RETRO_DEVICE_ID_JOYPAD_DOWN:   return (held >> SF2000_BTN_DOWN)   & 1;
        case RETRO_DEVICE_ID_JOYPAD_LEFT:   return (held >> SF2000_BTN_LEFT)   & 1;
        case RETRO_DEVICE_ID_JOYPAD_RIGHT:  return (held >> SF2000_BTN_RIGHT)  & 1;
        case RETRO_DEVICE_ID_JOYPAD_A:      return (held >> SF2000_BTN_A)      & 1;
        case RETRO_DEVICE_ID_JOYPAD_X:      return (held >> SF2000_BTN_X)      & 1;
        case RETRO_DEVICE_ID_JOYPAD_L:      return (held >> SF2000_BTN_L)      & 1;
        case RETRO_DEVICE_ID_JOYPAD_R:      return (held >> SF2000_BTN_R)      & 1;
        default:                            return 0;
        }
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* libretro callbacks                                                 */
/* ------------------------------------------------------------------ */

static void shim_video_refresh(const void *data, unsigned width,
                               unsigned height, size_t pitch)
{
    if (data == RETRO_HW_FRAME_BUFFER_VALID)
        return; /* no hardware-rendered cores on this platform */

    g_shim->frame = data;
    g_shim->frame_w = width;
    g_shim->frame_h = height;
    g_shim->frame_pitch = pitch;
    g_shim->frame_ready = true;
}

static void shim_audio_sample(int16_t left, int16_t right)
{
    int16_t pair[2] = { left, right };
    audio_push(g_shim, pair, 1);
}

static size_t shim_audio_sample_batch(const int16_t *data, size_t frames)
{
    audio_push(g_shim, data, frames);
    return frames;
}

static void shim_input_poll(void)
{
    /* The sf2000_input poll thread keeps state fresh; nothing to do here. */
}

static void log_printf(enum retro_log_level level, const char *fmt, ...)
{
    va_list ap;
    (void)level;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

static bool shim_environment(unsigned cmd, void *data)
{
    switch (cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
        const enum retro_pixel_format *fmt = (const enum retro_pixel_format *)data;
        switch (*fmt) {
        case RETRO_PIXEL_FORMAT_RGB565:
        case RETRO_PIXEL_FORMAT_0RGB1555:
        case RETRO_PIXEL_FORMAT_XRGB8888:
            g_shim->pixfmt = *fmt;
            return true;
        default:
            return false;
        }
    }

    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true;
        return true;

    case RETRO_ENVIRONMENT_SET_GEOMETRY: {
        const struct retro_game_geometry *geo =
            (const struct retro_game_geometry *)data;
        g_shim->geom_w = geo->base_width;
        g_shim->geom_h = geo->base_height;
        return true;
    }

    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
        const struct retro_system_av_info *av =
            (const struct retro_system_av_info *)data;
        g_shim->geom_w = av->geometry.base_width;
        g_shim->geom_h = av->geometry.base_height;
        g_shim->fps = (float)av->timing.fps;
        g_shim->audio_rate = (unsigned)av->timing.sample_rate;
        return true;
    }

    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_CONTENT_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_LIBRETRO_PATH: {
        const char *path = (cmd == RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY)
                               ? SAVE_DIR
                               : SYSTEM_DIR;
        *(const char **)data = path;   /* set pointer (canonical convention) */
        return true;
    }

    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
        struct retro_log_callback *cb = (struct retro_log_callback *)data;
        cb->log = log_printf;
        return true;
    }

    case RETRO_ENVIRONMENT_GET_VARIABLE:
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
    case RETRO_ENVIRONMENT_GET_OVERSCAN:
    case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
        return false;

    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

int retro_shim_init(retro_shim_t **out)
{
    retro_shim_t *s = (retro_shim_t *)calloc(1, sizeof(*s));
    if (!s)
        return -1;

    s->fb_fd = -1;
    s->audsink_fd = -1;
    s->audio_rate = DEFAULT_AUDIO_RATE;
    s->pixfmt = RETRO_PIXEL_FORMAT_RGB565;
    s->geom_w = FB_W;
    s->geom_h = FB_H;
    s->fps = 60.0f;

    if (fb_init(s) < 0) {
        free(s);
        return -1;
    }

    /* The GE is optional: CPU blit is the fallback. */
    if (hcge_open(&s->ge) == 0) {
        s->ge_ok = true;
    } else {
        s->ge = NULL;
        s->ge_ok = false;
    }

    (void)sf2000_input_start();

    g_shim = s;
    *out = s;
    return 0;
}

void retro_shim_deinit(retro_shim_t *s)
{
    if (!s)
        return;

    sf2000_input_stop();

    if (s->audsink_fd >= 0)
        close(s->audsink_fd);

    if (s->ge) {
        hcge_close(s->ge);
        s->ge = NULL;
    }

    if (s->fb_mmap)
        munmap(s->fb_mmap, s->fb_map_len);
    if (s->fb_fd >= 0)
        close(s->fb_fd);

    free(s);
    g_shim = NULL;
}

void retro_shim_install(retro_shim_t *s)
{
    (void)s;
    retro_set_environment(shim_environment);
    retro_set_video_refresh(shim_video_refresh);
    retro_set_audio_sample(shim_audio_sample);
    retro_set_audio_sample_batch(shim_audio_sample_batch);
    retro_set_input_poll(shim_input_poll);
    retro_set_input_state(shim_input_state);
}

void retro_shim_fill_host_callbacks(void)
{
    sf_host_cb[0] = (void *)shim_video_refresh;
    sf_host_cb[1] = (void *)shim_audio_sample;
    sf_host_cb[2] = (void *)shim_audio_sample_batch;
    sf_host_cb[3] = (void *)shim_input_poll;
    sf_host_cb[4] = (void *)shim_input_state;
    sf_host_cb[5] = (void *)shim_environment;
}

void retro_shim_present(retro_shim_t *s)
{
    if (!s->frame_ready)
        return;

    if (s->ge_ok)
        present_ge(s);
    else
        present_cpu(s);

    fb_flip(s);
}

void retro_shim_wait_vsync(retro_shim_t *s)
{
    (void)ioctl(s->fb_fd, FBIO_WAITFORVSYNC, 0);
}

bool retro_shim_frame_ready(const retro_shim_t *s)
{
    return s->frame_ready;
}

void retro_shim_get_geometry(const retro_shim_t *s, unsigned *w, unsigned *h,
                             float *fps, unsigned *sample_rate)
{
    if (w)          *w = s->geom_w;
    if (h)          *h = s->geom_h;
    if (fps)        *fps = s->fps;
    if (sample_rate) *sample_rate = s->audio_rate;
}
