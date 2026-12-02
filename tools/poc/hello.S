# Minimal SF2000 payload — proof-of-concept.
# Entry = 0x80000200. Writes a magic marker to scratch RAM, then loops.
    .set    noreorder
    .text
    .globl  _start
_start:
    lui     $t0, 0x8000
    ori     $t0, $t0, 0x7ffc        # $t0 = 0x80007ffc
    lui     $t1, 0x1234
    ori     $t1, $t1, 0x5678        # $t1 = 0x12345678
    sw      $t1, 0($t0)
1:  b       1b                      # PC-relative loop (position independent)
    nop
