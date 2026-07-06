#ifndef VIDSINK_TEST_H
#define VIDSINK_TEST_H

/*
 * Minimal, standalone diagnostic for the open question in
 * docs/PLATFORM_NOTES.md: does VIDSINK_DISPLAY_FRAME actually work, and
 * what does it look like when it does/doesn't?
 *
 * Never returns. Call this in place of (or before) playVideo() in
 * main_sf2000() -- see the call site for how to revert.
 */
void vidsink_test_run(void);

#endif
