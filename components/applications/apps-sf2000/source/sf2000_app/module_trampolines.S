/*
 * module_trampolines.S -- $gp-safe cross-boundary calls.
 *
 * The firmware and each core module may have different $gp. All calls between
 * them go through these trampolines. (The current build uses -G0, so $gp is
 * effectively unused and the swaps are cheap insurance; keep them anyway for
 * future cores built with small-data or PIC.)
 *
 * Host -> core:  sf_module_call0 (0 args) / sf_module_call1 (1 pointer arg).
 * Core -> host:  the frontend registers sf_wrap_* with retro_set_*; each
 * wrapper swaps to the firmware $gp, loads the real host callback from the
 * sf_host_cb[] array, calls it, and restores the module $gp.
 */
    .set    noreorder

/* ------------------------------------------------------------------ */
/* Host -> core                                                        */
/* ------------------------------------------------------------------ */

    .text
    .globl  sf_module_call0
    .ent    sf_module_call0
    .type   sf_module_call0,@function
sf_module_call0:                /* a0 = fn, a1 = module_gp */
    move    $t8, $gp            /* save firmware $gp */
    move    $t9, $a0            /* fn */
    move    $gp, $a1            /* module $gp */
    jalr    $t9
    nop
    move    $gp, $t8            /* restore firmware $gp */
    jr      $ra
    nop
    .end    sf_module_call0

    .globl  sf_module_call1
    .ent    sf_module_call1
    .type   sf_module_call1,@function
sf_module_call1:                /* a0 = fn, a1 = module_gp, a2 = arg */
    move    $t8, $gp
    move    $t9, $a0            /* fn */
    move    $gp, $a1            /* module $gp */
    move    $a0, $a2            /* real arg */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_module_call1

/* ------------------------------------------------------------------ */
/* Core -> host wrappers (forward a0-a3, swap $gp)                     */
/* ------------------------------------------------------------------ */

    .globl  sf_wrap_video_refresh
    .ent    sf_wrap_video_refresh
    .type   sf_wrap_video_refresh,@function
sf_wrap_video_refresh:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb)($t9)      /* sf_host_cb[0] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_video_refresh

    .globl  sf_wrap_audio_sample
    .ent    sf_wrap_audio_sample
    .type   sf_wrap_audio_sample,@function
sf_wrap_audio_sample:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb + 4)($t9)   /* sf_host_cb[1] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_audio_sample

    .globl  sf_wrap_audio_sample_batch
    .ent    sf_wrap_audio_sample_batch
    .type   sf_wrap_audio_sample_batch,@function
sf_wrap_audio_sample_batch:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb + 8)($t9)   /* sf_host_cb[2] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_audio_sample_batch

    .globl  sf_wrap_input_poll
    .ent    sf_wrap_input_poll
    .type   sf_wrap_input_poll,@function
sf_wrap_input_poll:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb + 12)($t9)  /* sf_host_cb[3] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_input_poll

    .globl  sf_wrap_input_state
    .ent    sf_wrap_input_state
    .type   sf_wrap_input_state,@function
sf_wrap_input_state:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb + 16)($t9)  /* sf_host_cb[4] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_input_state

    .globl  sf_wrap_environment
    .ent    sf_wrap_environment
    .type   sf_wrap_environment,@function
sf_wrap_environment:
    move    $t8, $gp
    lui     $gp, %hi(_gp)
    addiu   $gp, $gp, %lo(_gp)
    lui     $t9, %hi(sf_host_cb)
    lw      $t9, %lo(sf_host_cb + 20)($t9)  /* sf_host_cb[5] */
    jalr    $t9
    nop
    move    $gp, $t8
    jr      $ra
    nop
    .end    sf_wrap_environment

    .set    reorder
