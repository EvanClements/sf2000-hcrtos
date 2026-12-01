#!/bin/sh
#
# check_forbidden_isa.sh -- scan built MIPS objects for r2 instructions the
# SF2000's HC15xx CPU mishandles.
#
# Per the UniFrog hardware findings (docs/PLATFORM_NOTES.md), this CPU is
# MIPS32r1 with only a partial/buggy r2 subset. These r2 instructions are
# unsafe here:
#   seb seh wsbh rdhwr   -> illegal-instruction trap
#   rotr rotrv           -> execute as *logical shifts* (silent wrong result)
# Our build targets r1 (CONFIG_CPU_MIPS32R1=y), which should never emit them.
# This is the OUTPUT-side check that the config intent actually held -- the
# host `gcc -fsyntax-only` step cannot see codegen, so it can't do this.
#
# Report-only by default (prints an inventory, exits 0). Set FAIL_ON_OURS=1
# to fail when *our own* compiled objects contain a forbidden instruction.
# The closed vendor blobs under components/prebuilts are prebuilt and out of
# our control: they are reported for information but never gated.
#
# Must run where the MIPS toolchain lives (inside the devcontainer). Override
# the objdump path with $OBJDUMP if needed.

set -eu

OBJDUMP="${OBJDUMP:-/opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-objdump}"
FORBIDDEN='seb|seh|wsbh|rdhwr|rotr|rotrv'
FAIL_ON_OURS="${FAIL_ON_OURS:-0}"

if [ ! -x "$OBJDUMP" ]; then
    ALT="$(command -v mips-mti-elf-objdump 2>/dev/null || true)"
    [ -n "$ALT" ] && OBJDUMP="$ALT"
fi
if [ ! -x "$OBJDUMP" ] && ! command -v "$OBJDUMP" >/dev/null 2>&1; then
    echo "check_forbidden_isa: MIPS objdump not found ($OBJDUMP); skipping (guard only, not the build)"
    exit 0
fi

# Print just the instruction mnemonic column of a disassembly.
extract_mnemonics() {
    "$OBJDUMP" -d --no-show-raw-insn "$1" 2>/dev/null \
        | sed -n 's/^[[:space:]]*[0-9a-f][0-9a-f]*:[[:space:]]*\([a-z][a-z0-9.]*\).*/\1/p'
}

echo "=================================================================="
echo " MIPS ISA safety scan  (target = MIPS32r1; flagging unsafe r2 insns"
echo " seb/seh/wsbh/rdhwr [trap] and rotr/rotrv [silent mis-execute])"
echo "=================================================================="

# 1) Whole linked firmware -- includes the closed vendor blobs. Informational
#    only: if the blobs carry r2 and the device runs, that is itself data.
ELF=output/images/sf2000.out
if [ -f "$ELF" ]; then
    echo "--- whole firmware ($ELF, includes vendor blobs) ---"
    if extract_mnemonics "$ELF" | grep -qEw "$FORBIDDEN"; then
        extract_mnemonics "$ELF" | grep -Ew "$FORBIDDEN" | sort | uniq -c | sed 's/^/  /'
    else
        echo "  (none)"
    fi
else
    echo "--- whole firmware: $ELF not found (skipped) ---"
fi

# 2) Only the objects WE compile from source -- exclude the vendor blobs.
echo "--- our compiled objects (excluding prebuilts/sysroot) ---"
HITS="$(mktemp)"
find output -name '*.o' ! -path '*prebuilts*' ! -path '*sysroot*' 2>/dev/null \
    | while read -r obj; do
        h="$(extract_mnemonics "$obj" | grep -Ew "$FORBIDDEN" | sort | uniq -c || true)"
        if [ -n "$h" ]; then
            echo "  $obj:"
            echo "$h" | sed 's/^/    /'
            echo x >> "$HITS"
        fi
    done
if [ -s "$HITS" ]; then
    OURS_FOUND=1
else
    OURS_FOUND=0
    echo "  (none in our code -- r1 codegen confirmed)"
fi
rm -f "$HITS"

echo "=================================================================="
if [ "$FAIL_ON_OURS" = "1" ] && [ "$OURS_FOUND" = "1" ]; then
    echo "FAIL: forbidden r2 instructions present in our compiled code."
    echo "Fix the toolchain ISA (-mips32 / r1) before shipping."
    exit 1
fi
echo "Report-only pass (set FAIL_ON_OURS=1 to turn this into a gate)."
exit 0
