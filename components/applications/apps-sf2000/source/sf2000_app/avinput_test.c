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
 * Input: the buttons are a parallel-load shift register (74HC165-style),
 * NOT GPIOs and NOT the SAR-ADC ladder earlier rounds chased. This is
 * read from prior art -- Osaka's working RetroArch-on-hcrtos port
 * (github.com/bnister, input/drivers_joypad/sf2000_joypad.c) -- and this
 * round confirms it on our unit. Rounds 1-2's passive 128-pad GPIO scan
 * saw nothing precisely because a shift register's outputs are invisible
 * unless you actively latch and clock them:
 *   - CLK = PINPAD_L24 (shared; the register shifts on a 1->0 edge)
 *   - PL  = PINPAD_L23 (pulse low to parallel-load the 12 button states,
 *           then switch the SAME pad to input -- it carries serial out)
 * Per scan: PL low, wait, PL->input, then read 12 bits, pulsing CLK
 * between bits. On the wire 0=pressed (active-low); we flip so 1=pressed.
 * Bit order is fixed by wiring: R,Y,X,L,A,B,SELECT,START,UP,DOWN,LEFT,
 * RIGHT (btn_names[]). The test scans once per audio batch (~23 ms) and
 * reports the raw 12-bit mask, so the log is self-describing even if the
 * bit order differs on this unit. If the mask tracks presses, input is
 * solved; if every bit is stuck, the pin choice is wrong (the X60 sibling
 * uses PINPAD_L25 for PL; PINPAD_L26 is a documented second shifter).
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

/*
 * Parallel-load shift-register button scan (see file header). Pin choices
 * are #defines so probing the X60 variant / the second shifter is a
 * one-line change. KEY_NUM_BITS bits are clocked out into a mask where
 * bit i (1 = pressed) is button btn_names[i].
 */
#define KEY_CLK_PIN     PINPAD_L24  /* shift clock (shared); shifts on 1->0 */
#define KEY_PL_PIN      PINPAD_L23  /* parallel-load + serial-out (X60: L25) */
#define KEY_NUM_BITS    12

static const char *const btn_names[KEY_NUM_BITS] = {
    "R", "Y", "X", "L", "A", "B",
    "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT"
};

static uint16_t shifter_scan(void)
{
    uint16_t mask = 0;

    /* Latch the current button states into the register. CLK is shared,
     * so (re)assert it here every scan rather than trusting prior state. */
    gpio_configure(KEY_CLK_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_CLK_PIN, 1);        /* idle high */
    gpio_configure(KEY_PL_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_PL_PIN, 0);         /* parallel load */
    usleep(4);

    /* The same pad now carries the register's serial output. */
    gpio_configure(KEY_PL_PIN, GPIO_DIR_INPUT);

    for (int i = 0; i < KEY_NUM_BITS; i++) {
        /* active-low on the wire: 0 = pressed. Flip so 1 = pressed. */
        int pressed = 1 ^ (gpio_get_input(KEY_PL_PIN) & 1);
        mask |= (uint16_t)pressed << i;
        gpio_set_output(KEY_CLK_PIN, 0);    /* 1->0 shifts the next bit in */
        usleep(2);
        gpio_set_output(KEY_CLK_PIN, 1);
    }

    return mask;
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

    /* ---- input leg: parallel-load shift register scan ---- */

    /* Establish the idle state and capture a resting scan. With no button
     * held, a working shifter reads 0x000 (all released). 0xFFF (all bits
     * "pressed") or a frozen non-zero pattern means the serial line isn't
     * being read correctly -- likely the wrong PL/CLK pad (see header). */
    gpio_configure(KEY_CLK_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_CLK_PIN, 1);

    uint16_t rest_mask = shifter_scan();
    snprintf(buf, sizeof(buf),
             "shifter: CLK=L24 PL=L23, %d bits, active-low; resting mask=0x%03x (expect 0x000)",
             KEY_NUM_BITS, rest_mask);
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

    /* Input edge state + per-heartbeat diagnostics. mask_or ORs every
     * scan since the last heartbeat (which bits were ever pressed);
     * hb_changes counts scans where the mask changed. changes>0 with
     * isolated bits in mask_or = the shifter tracks presses; changes==0
     * with mask stuck at 0x000 or 0xFFF = wrong pin / no signal. */
    uint16_t prev_mask = rest_mask;
    uint16_t mask_or = 0;
    unsigned long hb_changes = 0;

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

        /* Scan the shift register once per audio batch (~23 ms); the audio
         * ring's backpressure paces this loop. Detect edges against the
         * previous scan: a newly-set bit is a press (advances the tone and
         * is the button-identity datum), a newly-cleared bit is a release.
         * No debounce -- raw edges keep the mechanism test unconfounded;
         * mechanical bounce shows up as extra edges, which is itself signal. */
        uint16_t mask    = shifter_scan();
        uint16_t rising  = (uint16_t)(mask & ~prev_mask);
        uint16_t falling = (uint16_t)(~mask & prev_mask);

        mask_or |= mask;
        if (mask != prev_mask) {
            hb_changes++;
        }

        for (int i = 0; i < KEY_NUM_BITS; i++) {
            if (rising & (1u << i)) {
                presses++;
                freq_idx = (freq_idx + 1) % num_freqs;
                half_period = TONE_RATE / (freqs[freq_idx] * 2);
                snprintf(buf, sizeof(buf),
                         "press #%lu bit%d=%s mask=0x%03x -> tone %s (%u Hz)",
                         (unsigned long)presses, i, btn_names[i], mask,
                         freq_names[freq_idx], (unsigned)freqs[freq_idx]);
                tlog(buf);
            }
            if (falling & (1u << i)) {
                snprintf(buf, sizeof(buf),
                         "release bit%d=%s mask=0x%03x", i, btn_names[i], mask);
                tlog(buf);
            }
        }
        prev_mask = mask;

        batch++;
        if ((batch % 256) == 0) {
            snd_pcm_uframes_t delay = 0;
            errno = 0;
            int dret = ioctl(afd, AUDSINK_IOCTL_DELAY, &delay);
            snprintf(buf, sizeof(buf),
                     "heartbeat: batch=%lu presses=%lu tone=%s mask_now=0x%03x mask_or=0x%03x changes=%lu delay_ret=%d buffered_frames=%lu",
                     (unsigned long)batch, (unsigned long)presses,
                     freq_names[freq_idx], prev_mask, mask_or, hb_changes,
                     dret, (unsigned long)delay);
            tlog(buf);
            mask_or = 0;
            hb_changes = 0;
        }
    }
}
