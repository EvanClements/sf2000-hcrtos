#ifndef SF2000_INPUT_H
#define SF2000_INPUT_H

#include <stdint.h>

/*
 * SF2000 button input.
 *
 * The 12 buttons are a 74HC165-style parallel-load shift register read by
 * bit-banging two pads (confirmed on hardware; see docs/PLATFORM_NOTES.md).
 * A background thread polls and debounces them; callers read a held-button
 * mask or consume edge events. Bit = 1 means pressed. The thumbstick is
 * ganged to the direction bits, so it reads as UP/DOWN/LEFT/RIGHT.
 */
enum {
    SF2000_BTN_R = 0,
    SF2000_BTN_Y,
    SF2000_BTN_X,
    SF2000_BTN_L,
    SF2000_BTN_A,
    SF2000_BTN_B,
    SF2000_BTN_SELECT,
    SF2000_BTN_START,
    SF2000_BTN_UP,
    SF2000_BTN_DOWN,
    SF2000_BTN_LEFT,
    SF2000_BTN_RIGHT,
    SF2000_BTN_COUNT
};

/* Start the background poll thread. Returns 0 on success, <0 on failure.
 * Idempotent -- a second call while running is a no-op returning 0. */
int sf2000_input_start(void);

/* Stop the poll thread (best-effort; the detached thread exits its loop
 * within one poll interval). */
void sf2000_input_stop(void);

/* Current debounced mask of held buttons (bit set = pressed). */
uint16_t sf2000_input_state(void);

/* Rising / falling edges accumulated since the previous call to the same
 * function; the returned bits are then cleared, so each edge is reported
 * exactly once even if the caller polls slower than buttons change. */
uint16_t sf2000_input_fetch_pressed(void);
uint16_t sf2000_input_fetch_released(void);

/* Human-readable name ("A", "UP", ...) for a bit index, or NULL if the
 * index is out of range. */
const char *sf2000_input_name(int bit);

#endif /* SF2000_INPUT_H */
