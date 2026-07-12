#ifndef FB0_TEST_H
#define FB0_TEST_H

/*
 * fb0 proof-of-concept: cycle solid RGB565 colors on the panel through
 * the open-source hcfb layer (/dev/fb0), following the working LVGL
 * driver's call sequence. The pivot after the vidsink/viddec closed-blob
 * path stalled -- see docs/PLATFORM_NOTES.md.
 *
 * Never returns. Call in place of playVideo()/vidsink_test_run() in
 * main_sf2000().
 */
void fb0_test_run(void);

#endif
