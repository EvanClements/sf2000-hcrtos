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
 * Input, round 3: rounds 1-2 established there is NO GPIO/evdev button
 * path in this build, and a 128-pad GPIO scan saw zero transitions
 * across a full button sweep + two thumbstick rotations. The buttons
 * are a SAR-ADC resistor ladder (DTS adc node "voltage when no key
 * pressed", com_api.c's STANDBY_SET_WAKEUP_BY_SARADC "sacadc key").
 * This round enables the vendor SAR-ADC query driver
 * (CONFIG_SAR_ADC + CONFIG_POLL_ADC, sources ported from the full SDK
 * into components/kernel/source/drivers/saradc/, queryadc0 DTS node
 * flipped to okay) and reads /dev/queryadc0 -- a read() returns one
 * byte, the raw 8-bit sar_dout of the SAR-ADC's selected channel.
 * The SF2000's per-button voltages are recorded nowhere (the only
 * sf2000 DTS in the SDK has an empty adc node), so this test DISCOVERS
 * them: capture the resting value at startup, then log every stable new
 * value with its delta from baseline. Pressing each button in a known
 * order turns the log into the button->voltage map -- the deliverable
 * that later feeds the CONFIG_KEY_ADC evdev path. (The evdev open is
 * kept, non-fatal, in case a future config registers event0.)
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

    /* ---- input leg: SAR-ADC via /dev/queryadc0 (evdev kept, non-fatal) ---- */

    /* Kept from rounds 1-2, still expected to ENOENT -- harmless, and a
     * future CONFIG_KEY_ADC build would make it real. */
    int kfd = open("/dev/input/event0", O_RDONLY);
    if (kfd < 0) {
        snprintf(buf, sizeof(buf), "open(/dev/input/event0) failed errno=%d (expected)", errno);
        tlog(buf);
    } else {
        tlog("open(/dev/input/event0) OK");
    }

    /*
     * SAR-ADC: /dev/queryadc0 read() returns one byte = raw sar_dout of
     * the selected channel (see hc_15xx_query_adc.c). Debounce/noise
     * tolerance below is in raw-8-bit LSBs.
     */
#define ADC_NOISE       3   /* readings within this of a value are "the same" */
#define ADC_STABLE      2   /* consecutive equal reads to commit a new value */

    int adcfd = open("/dev/queryadc0", O_RDONLY);
    uint8_t adc_baseline = 0;
    uint8_t adc_stable = 0;   /* last committed value */
    uint8_t adc_cand = 0;     /* candidate value being confirmed */
    int adc_cand_count = 0;
    if (adcfd < 0) {
        snprintf(buf, sizeof(buf),
                 "open(/dev/queryadc0) FAILED errno=%d -- SAR-ADC driver not registered?", errno);
        tlog(buf);
    } else {
        /* Baseline: the resting (no-button) value. Sample repeatedly for
         * ~200 ms and take the last read (buttons are up at startup). */
        uint8_t v = 0;
        for (int i = 0; i < 20; i++) {
            unsigned char b = 0;
            if (read(adcfd, &b, 1) == 1) {
                v = b;
            }
            usleep(10 * 1000);
        }
        adc_baseline = adc_stable = adc_cand = v;
        snprintf(buf, sizeof(buf), "queryadc0 OK: resting sar_dout baseline = %u", (unsigned)adc_baseline);
        tlog(buf);
    }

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

    /* Per-heartbeat min/max of the raw ADC read: if these ever differ,
     * the SAR is converting live (and any missed press is a detection/
     * threshold issue); if they stay pinned equal, the value is still
     * frozen (a driver/register problem, not our press logic). */
    uint8_t adc_win_min = 255, adc_win_max = 0;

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

        /* SAR-ADC: read one raw sar_dout byte per audio batch (~23 ms)
         * and debounce. A value that stays >ADC_NOISE away from the last
         * committed value for ADC_STABLE consecutive reads is a new
         * state: log it with its delta from the resting baseline. Moving
         * away from baseline = a press (advances the tone, and its value
         * is the button->voltage datum); returning to baseline = release. */
        if (adcfd >= 0) {
            unsigned char b = 0;
            if (read(adcfd, &b, 1) == 1) {
                uint8_t v = b;
                if (v < adc_win_min) adc_win_min = v;
                if (v > adc_win_max) adc_win_max = v;
                int d_stable = (int)v - (int)adc_stable;
                if (d_stable < 0) d_stable = -d_stable;
                if (d_stable > ADC_NOISE) {
                    int d_cand = (int)v - (int)adc_cand;
                    if (d_cand < 0) d_cand = -d_cand;
                    if (d_cand <= ADC_NOISE) {
                        adc_cand_count++;
                    } else {
                        adc_cand = v;
                        adc_cand_count = 1;
                    }
                    if (adc_cand_count >= ADC_STABLE) {
                        adc_stable = v;
                        adc_cand_count = 0;
                        int d_base = (int)v - (int)adc_baseline;
                        int ad_base = d_base < 0 ? -d_base : d_base;
                        bool is_press = (ad_base > ADC_NOISE);
                        if (is_press) {
                            presses++;
                            freq_idx = (freq_idx + 1) % num_freqs;
                            half_period = TONE_RATE / (freqs[freq_idx] * 2);
                            snprintf(buf, sizeof(buf),
                                     "adc: value=%u (baseline%+d) PRESS #%lu -> tone %s (%u Hz)",
                                     (unsigned)v, d_base, (unsigned long)presses,
                                     freq_names[freq_idx], (unsigned)freqs[freq_idx]);
                        } else {
                            snprintf(buf, sizeof(buf),
                                     "adc: value=%u (baseline%+d) RELEASE", (unsigned)v, d_base);
                        }
                        tlog(buf);
                    }
                } else {
                    /* settled back near the committed value */
                    adc_cand = adc_stable;
                    adc_cand_count = 0;
                }
            }
        }

        batch++;
        if ((batch % 256) == 0) {
            snd_pcm_uframes_t delay = 0;
            errno = 0;
            int dret = ioctl(afd, AUDSINK_IOCTL_DELAY, &delay);
            snprintf(buf, sizeof(buf),
                     "heartbeat: batch=%lu presses=%lu tone=%s adc_now=%u adc_base=%u adc_win=[%u..%u] delay_ret=%d buffered_frames=%lu",
                     (unsigned long)batch, (unsigned long)presses,
                     freq_names[freq_idx], (unsigned)adc_stable, (unsigned)adc_baseline,
                     (unsigned)adc_win_min, (unsigned)adc_win_max,
                     dret, (unsigned long)delay);
            tlog(buf);
            adc_win_min = 255;
            adc_win_max = 0;
        }
    }
}
