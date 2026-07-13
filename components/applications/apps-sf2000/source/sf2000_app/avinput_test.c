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
 * Input: driven entirely through the reusable sf2000_input module
 * (sf2000_input.c) now that the shift-register button mechanism is
 * confirmed on hardware. That module runs a ~60 Hz background poll thread
 * that scans the 12-button 74HC165-style shift register (CLK=PINPAD_L24,
 * PL=PINPAD_L23, active-low) and debounces it. This test just consumes its
 * API: sf2000_input_fetch_pressed()/_released() for edge events (logged),
 * and sf2000_input_state() for the current held mask (heartbeat). So this
 * doubles as the module's on-hardware exercise -- if presses still step the
 * tone and the log shows clean edges, the module works. Bit -> button map
 * (bit0 R ... bit11 RIGHT) and the thumbstick-is-the-d-pad finding are
 * recorded in docs/PLATFORM_NOTES.md.
 *
 * The two are cross-wired for self-evident verification without pulling
 * the SD card: each button PRESS advances the tone through a small
 * musical scale (C4 E4 G4 C5). Buttons audibly changing the pitch =
 * both legs work.
 *
 * LED codes (same scheme as the other tests):
 *   1 blink  -- starting
 *   2 blinks -- /dev/audsink opened + inited
 *   3 blinks -- input ready (shift register initialized)
 *   4 blinks -- first audio batch accepted
 *   fast blink forever -- a setup step failed; check the log
 *   solid on -- main loop alive (tone playing, input polled)
 *
 * Log: media/mmcblk0p2/avinput_test.log (fsync'd). Button edges are
 * logged as they happen; audio+input state logs a heartbeat every ~256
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
#include <hcuapi/gpio.h>    /* LED on PINPAD_L00 */
#include <hcuapi/pinpad.h>

#include "avinput_test.h"
#include "sf2000_input.h"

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

    /* ---- input leg: sf2000_input module (background poll thread) ---- */

    if (sf2000_input_start() != 0) {
        /* Non-fatal: the audio leg stays testable. */
        tlog("sf2000_input_start() FAILED -- input unavailable this run");
    } else {
        /* Let the poll thread settle a few cycles, then read the resting
         * mask. A working shifter with no button held reads 0x000. */
        usleep(80 * 1000);
        snprintf(buf, sizeof(buf),
                 "sf2000_input started; resting mask=0x%03x (expect 0x000)",
                 sf2000_input_state());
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

    /* Per-heartbeat diagnostic: OR of the held mask across the interval
     * (which buttons were down at all since the last heartbeat). */
    uint16_t mask_or = 0;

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

        /* Consume debounced edges from the input module (its poll thread
         * runs independently of the audio ring's ~23 ms pacing here). A
         * rising edge is a press -- advances the tone; a falling edge is a
         * release. Both are logged with the button name and current mask. */
        uint16_t pressed  = sf2000_input_fetch_pressed();
        uint16_t released = sf2000_input_fetch_released();
        uint16_t mask     = sf2000_input_state();

        mask_or |= mask;

        for (int i = 0; i < SF2000_BTN_COUNT; i++) {
            if (pressed & (1u << i)) {
                presses++;
                freq_idx = (freq_idx + 1) % num_freqs;
                half_period = TONE_RATE / (freqs[freq_idx] * 2);
                snprintf(buf, sizeof(buf),
                         "press #%lu %s mask=0x%03x -> tone %s (%u Hz)",
                         (unsigned long)presses, sf2000_input_name(i), mask,
                         freq_names[freq_idx], (unsigned)freqs[freq_idx]);
                tlog(buf);
            }
            if (released & (1u << i)) {
                snprintf(buf, sizeof(buf),
                         "release %s mask=0x%03x", sf2000_input_name(i), mask);
                tlog(buf);
            }
        }

        batch++;
        if ((batch % 256) == 0) {
            snd_pcm_uframes_t delay = 0;
            errno = 0;
            int dret = ioctl(afd, AUDSINK_IOCTL_DELAY, &delay);
            snprintf(buf, sizeof(buf),
                     "heartbeat: batch=%lu presses=%lu tone=%s mask_now=0x%03x mask_or=0x%03x delay_ret=%d buffered_frames=%lu",
                     (unsigned long)batch, (unsigned long)presses,
                     freq_names[freq_idx], sf2000_input_state(), mask_or,
                     dret, (unsigned long)delay);
            tlog(buf);
            mask_or = 0;
        }
    }
}
