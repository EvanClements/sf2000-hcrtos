#!/usr/bin/env python3
"""
package_core.py -- link a libretro core archive into an SD-card module .bin.

Usage (run inside the devcontainer, toolchain on PATH):
  python3 tools/package_core.py --core-id fceumm --exts "nes|fds" \
      --archive output/staging/usr/lib/libfceumm.a \
      --out /mnt/sda1/cores/fceumm.bin
  python3 tools/package_core.py --core-id gambatte --exts "gb|gbc" --cxx \
      --archive output/staging/usr/lib/libgambatte.a \
      --out /mnt/sda1/cores/gambatte.bin

Produces a fixed-address, fully-linked image (newlib + libstdc++ + core) with
a sf_core_module_header prepended. The module exports core_module_entry().
"""
import argparse
import struct
import subprocess
import sys
import os
import tempfile

TC = os.environ.get("TARGET_CROSS", "/opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-")
TOP = os.environ.get("TOPDIR", os.getcwd())

LOAD_ADDR = 0x82000000
LIBSTDCXX_DIR = "/opt/mips32-mti-elf/2019.09-03-2/mips-mti-elf/lib/mips2/el/sof"

MAGIC = 0x4D434653          # "SFCM" LE
FORMAT_VERSION = 1
ENDIAN_LE = 0x01020304
ABI_MAJOR = 1
ABI_MINOR = 1


def sh(args):
    r = subprocess.run(args, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, universal_newlines=True)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        sys.stderr.write(r.stdout)
        sys.exit(r.returncode)
    return r


def nm_symbol(elf, sym):
    out = sh([TC + "nm", elf]).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] == sym:
            # MIPS symbol addresses are sign-extended to 64-bit by nm; mask.
            return int(parts[0], 16) & 0xFFFFFFFF
    raise SystemExit(f"symbol {sym} not found in {elf}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core-id", required=True)
    ap.add_argument("--exts", required=True)
    ap.add_argument("--archive", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cxx", action="store_true",
                    help="link libstdc++/libsupc++ (C++ cores)")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory() as td:
        entry_o = os.path.join(td, "entry.o")
        syscalls_o = os.path.join(td, "syscalls.o")
        elf = os.path.join(td, "module.elf")
        raw = os.path.join(td, "module.raw")

        inc = ["-I", f"{TOP}/components/applications/apps-sf2000/source/sf2000_app"]
        base = ["-EL", "-mips2", "-Os", "-msoft-float", "-G0",
                "-D__HCRTOS__=1", "-c"] + inc
        sh([TC + "gcc"] + base + ["-o", entry_o,
            f"{TOP}/components/core-module/core_module_entry.c"])
        sh([TC + "gcc"] + base + ["-o", syscalls_o,
            f"{TOP}/components/core-module/core_module_syscalls.c"])

        # Compute struct sizes from module_loader.h (MIPS32 layout).
        probe_c = os.path.join(td, "probe.c")
        with open(probe_c, "w") as f:
            f.write('#include "module_loader.h"\n'
                    'char abi_size_probe[sizeof(struct sf_core_abi)];\n'
                    'char export_size_probe[sizeof(struct core_module_exports)];\n')
        probe_o = os.path.join(td, "probe.o")
        sh([TC + "gcc"] + base + ["-o", probe_o, probe_c])
        sizes = {}
        for line in sh([TC + "nm", "-S", probe_o]).stdout.splitlines():
            p = line.split()
            if len(p) >= 4 and p[-1] in ("abi_size_probe", "export_size_probe"):
                sizes[p[-1]] = int(p[1], 16)
        abi_size = sizes["abi_size_probe"]
        export_size = sizes["export_size_probe"]

        # Link via gcc -nostdlib so -lc/-lm/-lgcc resolve through the
        # toolchain's multilib search paths (raw ld has no default -L here).
        libs = ["-lc", "-lm", "-lgcc"]
        if args.cxx:
            libs += ["-lstdc++", "-lsupc++"]

        link = [TC + "gcc", "-nostdlib", "-EL", "-mips2", "-msoft-float",
                "-Wl,-T," + f"{TOP}/components/core-module/module.ld",
                "-Wl,--start-group", entry_o, syscalls_o,
                "-Wl,--whole-archive", args.archive, "-Wl,--no-whole-archive"] + \
                libs + ["-Wl,--end-group", "-o", elf]
        sh(link)

        entry = nm_symbol(elf, "core_module_entry")
        gp = nm_symbol(elf, "_gp")
        bss_start = nm_symbol(elf, "__bss_start")
        bss_end = nm_symbol(elf, "__bss_end")
        image_end = nm_symbol(elf, "__image_end")

        sh([TC + "objcopy", "-O", "binary", elf, raw])
        raw_size = os.path.getsize(raw)

        image_size = image_end - LOAD_ADDR
        bss_offset = bss_start - LOAD_ADDR
        bss_size = bss_end - bss_start
        mem_size = bss_end - LOAD_ADDR
        if image_size != raw_size:
            print(f"warning: image_size {image_size} != raw {raw_size}")

        header = struct.pack("<15I16s32s",
            MAGIC, 108, FORMAT_VERSION, ENDIAN_LE,
            ABI_MAJOR, ABI_MINOR, abi_size, export_size,
            LOAD_ADDR, image_size, mem_size, bss_offset, bss_size,
            entry, gp,
            args.core_id.encode()[:16].ljust(16, b"\x00"),
            args.exts.encode()[:32].ljust(32, b"\x00"))

        os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
        with open(args.out, "wb") as f:
            f.write(header)
            with open(raw, "rb") as r:
                f.write(r.read())

        print(f"packaged {args.out}:")
        print(f"  entry=0x{entry:08x} gp=0x{gp:08x}")
        print(f"  image={image_size} bss={bss_size} (off {bss_offset}) mem={mem_size}")


if __name__ == "__main__":
    main()
