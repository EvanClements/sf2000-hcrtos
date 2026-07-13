/*
 * sf2000_input -- reusable button input for the SF2000.
 *
 * Mechanism (confirmed on hardware, avinput shifter round; full detail in
 * docs/PLATFORM_NOTES.md): the 12 buttons are a 74HC165-style parallel-load
 * shift register read by bit-banging two pads --
 *   CLK = PINPAD_L24 (shared; the register shifts on a 1->0 edge)
 *   PL  = PINPAD_L23 (pulse low to parallel-load, then switch the SAME pad
 *         to input -- it carries the serial output)
 * On the wire 0 = pressed (active-low); this module presents 1 = pressed.
 * The thumbstick is ganged to the direction bits, so it reads as the d-pad.
 *
 * A detached background thread polls at ~60 Hz and debounces (a bit must
 * hold a new level for DEBOUNCE_SAMPLES consecutive polls before it is
 * committed and an edge emitted). Callers read the debounced held-button
 * mask with sf2000_input_state(), or consume edge events with
 * sf2000_input_fetch_pressed() / sf2000_input_fetch_released().
 *
 * This module is the only code that drives L23/L24; it configures them each
 * scan (CLK is shared) rather than trusting prior pin state.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#include <hcuapi/gpio.h>
#include <hcuapi/pinpad.h>

#include "sf2000_input.h"

#define KEY_CLK_PIN         PINPAD_L24  /* shift clock (shared) */
#define KEY_PL_PIN          PINPAD_L23  /* parallel-load + serial-out */

#define POLL_US             16000       /* ~62 Hz */
#define DEBOUNCE_SAMPLES    2           /* consecutive polls to commit a bit */

static const char *const btn_names[SF2000_BTN_COUNT] = {
    "R", "Y", "X", "L", "A", "B",
    "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT"
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint16_t        g_state;          /* debounced held mask (locked) */
static uint16_t        g_pressed_acc;    /* rising edges, consumed by fetch */
static uint16_t        g_released_acc;   /* falling edges, consumed by fetch */
static volatile bool   g_run;            /* poll-thread run flag */
static bool            g_started;

/* One parallel-load-then-shift pass; returns a mask with 1 = pressed. */
static uint16_t shifter_scan(void)
{
    uint16_t mask = 0;
    int i;

    gpio_configure(KEY_CLK_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_CLK_PIN, 1);        /* CLK idle high */
    gpio_configure(KEY_PL_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_PL_PIN, 0);         /* parallel load */
    usleep(4);

    gpio_configure(KEY_PL_PIN, GPIO_DIR_INPUT); /* now serial out */

    for (i = 0; i < SF2000_BTN_COUNT; i++) {
        int pressed = 1 ^ (gpio_get_input(KEY_PL_PIN) & 1);
        mask |= (uint16_t)pressed << i;
        gpio_set_output(KEY_CLK_PIN, 0);    /* 1->0 shifts the next bit in */
        usleep(2);
        gpio_set_output(KEY_CLK_PIN, 1);
    }

    return mask;
}

static void *poll_thread(void *arg)
{
    uint16_t committed = 0;
    uint8_t  count[SF2000_BTN_COUNT];
    int i;

    (void)arg;
    memset(count, 0, sizeof(count));

    while (g_run) {
        uint16_t raw = shifter_scan();
        uint16_t rising = 0, falling = 0;

        for (i = 0; i < SF2000_BTN_COUNT; i++) {
            uint16_t bit = (uint16_t)1 << i;
            if ((raw & bit) != (committed & bit)) {
                if (++count[i] >= DEBOUNCE_SAMPLES) {
                    committed ^= bit;
                    count[i] = 0;
                    if (committed & bit)
                        rising |= bit;
                    else
                        falling |= bit;
                }
            } else {
                count[i] = 0;
            }
        }

        pthread_mutex_lock(&g_lock);
        g_state = committed;
        g_pressed_acc  |= rising;
        g_released_acc |= falling;
        pthread_mutex_unlock(&g_lock);

        usleep(POLL_US);
    }

    return NULL;
}

int sf2000_input_start(void)
{
    pthread_t tid;
    pthread_attr_t attr;

    if (g_started)
        return 0;

    /* Leave the pads idle before the thread's first scan. */
    gpio_configure(KEY_CLK_PIN, GPIO_DIR_OUTPUT);
    gpio_set_output(KEY_CLK_PIN, 1);

    g_run = true;

    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 0x4000);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, poll_thread, NULL) != 0) {
        g_run = false;
        pthread_attr_destroy(&attr);
        return -1;
    }
    pthread_attr_destroy(&attr);

    g_started = true;
    return 0;
}

void sf2000_input_stop(void)
{
    g_run = false;
    g_started = false;
}

uint16_t sf2000_input_state(void)
{
    uint16_t s;

    pthread_mutex_lock(&g_lock);
    s = g_state;
    pthread_mutex_unlock(&g_lock);

    return s;
}

uint16_t sf2000_input_fetch_pressed(void)
{
    uint16_t v;

    pthread_mutex_lock(&g_lock);
    v = g_pressed_acc;
    g_pressed_acc = 0;
    pthread_mutex_unlock(&g_lock);

    return v;
}

uint16_t sf2000_input_fetch_released(void)
{
    uint16_t v;

    pthread_mutex_lock(&g_lock);
    v = g_released_acc;
    g_released_acc = 0;
    pthread_mutex_unlock(&g_lock);

    return v;
}

const char *sf2000_input_name(int bit)
{
    if (bit < 0 || bit >= SF2000_BTN_COUNT)
        return NULL;
    return btn_names[bit];
}
