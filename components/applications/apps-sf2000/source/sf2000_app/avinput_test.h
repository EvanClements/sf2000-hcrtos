#ifndef AVINPUT_TEST_H
#define AVINPUT_TEST_H

/*
 * Combined audio + input proof-of-concept: continuous square-wave tone
 * through /dev/audsink, every /dev/input/event0 event logged raw, and
 * button presses audibly change the tone's pitch. The last two legs of
 * the libretro shim -- see docs/PLATFORM_NOTES.md.
 *
 * Never returns. Call in place of the other tests in main_sf2000().
 */
void avinput_test_run(void);

#endif
