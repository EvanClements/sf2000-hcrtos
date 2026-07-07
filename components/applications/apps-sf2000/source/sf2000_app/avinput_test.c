/*
 * Combined audio + input proof-of-concept -- the last two legs of a
 * libretro shim, now that video output is confirmed working through fb0
 * (see docs/PLATFORM_NOTES.md).
 *
 * Audio: raw PCM push through /dev/audsink, following the one working,
 * source-visible reference for this exact pattern in the SDK
 * (hrx_snd_mix() in apps-hcdemo's hdmi_rx.c, full hcrtos only --
 * documented in PLATFORM_NOTES.md): AUDSINK_IOCTL_INIT once, then
 * AUDSINK_IOCTL_XFER per batch with poll(POLLOUT) backpressure when the
 * ring is full. The test plays a continuous square-wave tone -- chosen
 * over sine deliberately: integer-only math (no libm), and unambiguous
 * "the audio path works" evidence when heard.
 *
 * Input, round 2: the first hardware run found /dev/input/event0 does
 * not exist in this trimmed build (ENOENT) -- CONFIG_DRV_GPIO_KEY is
 * off, its driver source isn't even in the trimmed tree, and the DTS
 * has no key node (IR and ADC nodes are status="disabled"). Nothing
 * registers an input device. But the pad's buttons are just GPIOs and
 * this is a monolithic image: poll them directly with gpio_get_input().
 * The button->pinpad map is undocumented anywhere public, so this test
 * DISCOVERS it empirically: read-only scan of all 128 pinpads (reading
 * is non-destructive -- no gpio_configure() calls, which are what could
 * disturb LCD/SD lines), baseline-capture at startup to mask noisy/
 * active pads, then log every stable level change with the pad name.
 * The resulting button->pad map is a deliverable of this test.
 * (The evdev attempt is kept, non-fatally: if a future config enables a
 * real input driver, the log will say so and use it.)
 *
 * The two are cross-wired for self-evident verification without pulling
 * the SD card: each button PRESS advances the tone through a small
 * musical scale (C4 E4 G4 C5). Buttons audibly changing the pitch =
 * both legs work.
 *
 * LED codes (same scheme as the other tests):
 *   1 blink  -- starting
 *   2 blinks -- /dev/audsink opened + inited
 *   3 blinks -- input ready (evdev or GPIO-scan fallback)
 *   4 blinks -- first audio batch accepted
 *   fast blink forever -- a setup step failed; check the log
 *   solid on -- main loop alive (tone playing, input polled)
 *
 * Log: media/mmcblk0p2/avinput_test.log (fsync'd). Input events are
 * logged as they happen; audio state logs a heartbeat every ~256
 * batches (per-batch logging would stall the ring on SD fsyncs).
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
#include <sys/poll.h>

#include <kernel/io.h> /* BIT(), used by audsink.h's AUDSINK_SND_DEVBIT_* */
#include <hcuapi/audsink.h>
#include <hcuapi/snd.h>
#include <hcuapi/avsync.h>
#include <hcuapi/codec_id.h>
#include <hcuapi/input.h>
#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>

#include "avinput_test.h"

#define LOG_PATH        "media/mmcblk0p2/avinput_test.log"

#define TONE_RATE       44100   /* Hz; audsink has a built-in resampler per the binary recon, but 44.1k should be native-ish anyway */
#define TONE_CHANNELS   2
#define BATCH_FRAMES    1024    /* ~23 ms per batch at 44.1 kHz */
#define TONE_AMPLITUDE  6000    /* modest; this is a handheld speaker */

static FILE *g_log = NULL;

static void tlog(const char *msg)
{
    printf("[avinput_test] %s\n", msg);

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

void avinput_test_run(void)
{
    char buf[192];

    gpio_configure(PINPAD_L00, GPIO_DIR_OUTPUT);
    led_set(false);

    g_log = fopen(LOG_PATH, "w");

    tlog("avinput_test: starting");
    led_blink(1, 200, 200);

    /* ---- audio leg: audsink init ---- */

    int afd = open("/dev/audsink", O_WRONLY);
    if (afd < 0) {
        fail("open(/dev/audsink)", errno);
    }
    tlog("open(/dev/audsink) OK");

    struct audsink_init_params ainit;
    memset(&ainit, 0, sizeof(ainit));
    ainit.snd_devs  = AUDSINK_SND_DEVBIT_I2SO; /* the SF2000's path: I2S + PWM DAC (CONFIG_AUDIO_I2SO_SUPPORT=y) */
    ainit.sync_type = AVSYNC_TYPE_FREERUN;     /* no STC gating -- lesson of vidsink rounds 12-13 applied preemptively */
    ainit.pcm.access          = SND_PCM_ACCESS_RW_INTERLEAVED;
    ainit.pcm.format          = SND_PCM_FORMAT_S16;
    ainit.pcm.codec_id        = HC_AVCODEC_ID_PCM_S16LE;
    ainit.pcm.rate            = TONE_RATE;
    ainit.pcm.channels        = TONE_CHANNELS;
    ainit.pcm.bitdepth        = 16;
    ainit.pcm.period_size     = 4096;  /* bytes, 32-aligned per snd.h */
    ainit.pcm.periods         = 8;     /* dmabuf = 2 * 4096 * 8 = 64 KB */
    ainit.pcm.start_threshold = 2;     /* auto-start after 2 periods buffered */
    ainit.buf_size            = 4096 * 8;

    errno = 0;
    int aret = ioctl(afd, AUDSINK_IOCTL_INIT, &ainit);
    snprintf(buf, sizeof(buf), "AUDSINK_IOCTL_INIT ret=%d errno=%d", aret, errno);
    tlog(buf);
    if (aret < 0) {
        fail("AUDSINK_IOCTL_INIT", errno);
    }

    /* Best-effort, logged, non-fatal. Round 1 result: the
     * pointer-argument form failed with EFAULT (errno=14), so the
     * driver evidently doesn't dereference a caller pointer for this
     * cmd. Try the direct-value form this round; log both attempts so
     * the log tells the whole story. If the tone is silent, this
     * remains the first thing to revisit. */
    uint8_t vol = 80;
    errno = 0;
    int vret = ioctl(afd, AUDSINK_IOCTL_SET_VOLUME, &vol);
    snprintf(buf, sizeof(buf), "AUDSINK_IOCTL_SET_VOLUME(&vol) ret=%d errno=%d", vret, errno);
    tlog(buf);
    if (vret < 0) {
        errno = 0;
        vret = ioctl(afd, AUDSINK_IOCTL_SET_VOLUME, 80);
        snprintf(buf, sizeof(buf), "AUDSINK_IOCTL_SET_VOLUME(80 direct) ret=%d errno=%d", vret, errno);
        tlog(buf);
    }

    /*
     * The SF2000 has a single speaker. Keep pushing stereo frames (a
     * libretro core's native output -- the shim never touches sample
     * data) and let the driver downmix: DUPLICATE_MONO puts (L+R)/2 on
     * both output channels, so whichever channel the speaker is
     * physically wired to gets the full mix. Without this, audio panned
     * to the un-wired channel would simply vanish. Inert for this
     * test's tone (L==R), but it exercises the exact path the shim will
     * rely on. Logged, non-fatal.
     */
    errno = 0;
    int dupret = ioctl(afd, AUDSINK_IOCTL_SETDUPLICATE, AUDSINK_PCM_DUPLICATE_MONO);
    snprintf(buf, sizeof(buf), "AUDSINK_IOCTL_SETDUPLICATE(MONO) ret=%d errno=%d", dupret, errno);
    tlog(buf);

    led_blink(2, 200, 200);

    /* ---- input leg: evdev if it exists, else GPIO scan ---- */

    /* Round 1 hardware result: ENOENT -- no input driver registers
     * event0 in this build. Non-fatal now (round 1's fail() here killed
     * the run before the first audio batch, so the silence proved
     * nothing about audio). */
    int kfd = open("/dev/input/event0", O_RDONLY);
    if (kfd < 0) {
        snprintf(buf, sizeof(buf),
                 "open(/dev/input/event0) failed errno=%d -- falling back to GPIO scan", errno);
        tlog(buf);
    } else {
        tlog("open(/dev/input/event0) OK");
    }

    /*
     * GPIO scan baseline: sample every pinpad (read-only; no
     * gpio_configure calls) repeatedly, mask out pads that fluctuate on
     * their own (active bus lines: LCD, SD, I2S, ...) plus the pads
     * setUpPins() actively drives (the LED one would otherwise
     * self-trigger every time we blink it). What survives is the set of
     * stable pads worth watching -- pressed buttons will flip one of
     * them away from its baseline level.
     */
    static uint8_t gpio_base[PINPAD_MAX];   /* baseline level per pad */
    static uint8_t gpio_mask[PINPAD_MAX];   /* 1 = watch this pad */
    static uint8_t gpio_last[PINPAD_MAX];   /* last stable level seen */
    static uint8_t gpio_flips[PINPAD_MAX];  /* transition counter for late noise masking */
    static const char bank_names[4] = { 'L', 'B', 'R', 'T' };

    for (int p = 0; p < PINPAD_MAX; p++) {
        gpio_mask[p] = 1;
        gpio_base[p] = (gpio_get_input(p) > 0) ? 1 : 0;
    }
    /* Pads this test / setUpPins() drives: never watch. */
    gpio_mask[PINPAD_L00] = 0; /* charging LED (we blink it) */
    gpio_mask[PINPAD_R05] = 0; /* AV/LCD switch */
    gpio_mask[PINPAD_R07] = 0; /* speaker enable */
    gpio_mask[PINPAD_T07] = 0; /* speaker fix */

    int masked = 4;
    for (int round = 0; round < 20; round++) {
        usleep(10 * 1000);
        for (int p = 0; p < PINPAD_MAX; p++) {
            if (!gpio_mask[p]) {
                continue;
            }
            uint8_t lvl = (gpio_get_input(p) > 0) ? 1 : 0;
            if (lvl != gpio_base[p]) {
                gpio_mask[p] = 0; /* fluctuates on its own -- not a button at rest */
                masked++;
            }
        }
    }
    memcpy(gpio_last, gpio_base, sizeof(gpio_last));
    snprintf(buf, sizeof(buf),
             "gpio scan baseline done: watching %d of %d pads (%d masked as noisy/driven)",
             PINPAD_MAX - masked, PINPAD_MAX, masked);
    tlog(buf);

    led_blink(3, 200, 200);

    /* ---- main loop: generate tone batches, drain input events ---- */

    /* C4, E4, G4, C5 -- each button press advances one step. */
    static const uint16_t freqs[] = { 262, 330, 392, 523 };
    static const char *const freq_names[] = { "C4", "E4", "G4", "C5" };
    const int num_freqs = sizeof(freqs) / sizeof(freqs[0]);
    int freq_idx = 0;

    static int16_t pcm[BATCH_FRAMES * TONE_CHANNELS];

    /* Square-wave phase accumulator, carried across batches so pitch
     * changes are click-free-ish and the tone is continuous. */
    uint32_t phase = 0;
    uint32_t half_period = TONE_RATE / (262 * 2);

    bool first_batch_logged = false;
    uint32_t batch = 0;
    uint32_t presses = 0;

    while (1) {
        /* Generate one interleaved stereo S16 batch. */
        int16_t level = TONE_AMPLITUDE;
        for (int i = 0; i < BATCH_FRAMES; i++) {
            if (phase >= half_period) {
                phase = 0;
            }
            int16_t s = (phase < half_period / 2) ? level : (int16_t)-level;
            pcm[i * 2]     = s;
            pcm[i * 2 + 1] = s;
            phase++;
        }

        /* Push it, with the reference example's backpressure pattern:
         * on failure, poll(POLLOUT) until the ring drains, retry. */
        struct audsink_xfer xfer;
        memset(&xfer, 0, sizeof(xfer));
        xfer.data      = pcm;
        xfer.frames    = BATCH_FRAMES;
        xfer.tstamp_ms = 0; /* FREERUN: no timestamps to honor */

        int xret;
        int spins = 0;
        do {
            errno = 0;
            xret = ioctl(afd, AUDSINK_IOCTL_XFER, &xfer);
            if (xret < 0) {
                struct pollfd apfd;
                apfd.fd = afd;
                apfd.events = POLLOUT | POLLWRNORM;
                poll(&apfd, 1, 100);
                if (++spins > 100) {
                    /* ~10s of refusal: something's wrong; log once per
                     * occurrence and keep trying rather than dying --
                     * the input leg stays testable either way. */
                    snprintf(buf, sizeof(buf),
                             "XFER stuck: ret=%d errno=%d (batch %lu, still retrying)",
                             xret, errno, (unsigned long)batch);
                    tlog(buf);
                    spins = 0;
                }
            }
        } while (xret < 0);

        if (!first_batch_logged) {
            snprintf(buf, sizeof(buf), "first XFER accepted: ret=%d", xret);
            tlog(buf);
            first_batch_logged = true;
            led_blink(4, 200, 200);
        }

        led_set(true); /* solid: loop alive */

        /* Drain all pending evdev events without blocking (only if the
         * device existed) -- the audio ring's backpressure paces this
         * loop (~23 ms/batch). */
        while (kfd >= 0) {
            struct pollfd kpfd;
            kpfd.fd = kfd;
            kpfd.events = POLLIN | POLLRDNORM;
            if (poll(&kpfd, 1, 0) <= 0) {
                break;
            }
            struct input_event ev;
            if (read(kfd, &ev, sizeof(ev)) != sizeof(ev)) {
                break;
            }
            snprintf(buf, sizeof(buf), "input: type=%u code=%u value=%ld",
                     (unsigned)ev.type, (unsigned)ev.code, (long)ev.value);
            tlog(buf);

            if (ev.type == EV_KEY && ev.value == 1) {
                presses++;
                freq_idx = (freq_idx + 1) % num_freqs;
                half_period = TONE_RATE / (freqs[freq_idx] * 2);
                snprintf(buf, sizeof(buf),
                         "press #%lu (code=%u) -> tone %s (%u Hz)",
                         (unsigned long)presses, (unsigned)ev.code,
                         freq_names[freq_idx], (unsigned)freqs[freq_idx]);
                tlog(buf);
            }
        }

        /* GPIO scan: one pass over the watched pads per audio batch
         * (~23 ms -- comfortably faster than a human button press).
         * A level change away from baseline = press; back = release.
         * Both are logged with the pad's bank name, building the
         * button->pad map empirically. */
        for (int p = 0; p < PINPAD_MAX; p++) {
            if (!gpio_mask[p]) {
                continue;
            }
            uint8_t lvl = (gpio_get_input(p) > 0) ? 1 : 0;
            if (lvl == gpio_last[p]) {
                continue;
            }
            gpio_last[p] = lvl;
            /* A pad fluctuating slower than the 200 ms baseline window
             * would survive the startup mask and spam the log (each line
             * costs an SD fsync, which would also starve the audio
             * ring). No real button gets pressed 100+ times in a run. */
            if (++gpio_flips[p] > 100) {
                gpio_mask[p] = 0;
                snprintf(buf, sizeof(buf), "gpio: pad %c%02d masked late (noisy: >100 transitions)",
                         bank_names[(p >> 5) & 3], p & 31);
                tlog(buf);
                continue;
            }
            bool is_press = (lvl != gpio_base[p]);
            snprintf(buf, sizeof(buf), "gpio: pad %c%02d (%d) %d->%d [%s]",
                     bank_names[(p >> 5) & 3], p & 31, p,
                     lvl ? 0 : 1, lvl, is_press ? "press" : "release");
            tlog(buf);

            if (is_press) {
                presses++;
                freq_idx = (freq_idx + 1) % num_freqs;
                half_period = TONE_RATE / (freqs[freq_idx] * 2);
                snprintf(buf, sizeof(buf),
                         "press #%lu (pad %c%02d) -> tone %s (%u Hz)",
                         (unsigned long)presses,
                         bank_names[(p >> 5) & 3], p & 31,
                         freq_names[freq_idx], (unsigned)freqs[freq_idx]);
                tlog(buf);
            }
        }

        batch++;
        if ((batch % 256) == 0) {
            snd_pcm_uframes_t delay = 0;
            errno = 0;
            int dret = ioctl(afd, AUDSINK_IOCTL_DELAY, &delay);
            snprintf(buf, sizeof(buf),
                     "heartbeat: batch=%lu presses=%lu tone=%s delay_ret=%d buffered_frames=%lu",
                     (unsigned long)batch, (unsigned long)presses,
                     freq_names[freq_idx], dret, (unsigned long)delay);
            tlog(buf);
        }
    }
}
