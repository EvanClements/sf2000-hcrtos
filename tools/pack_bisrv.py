#!/usr/bin/env python3
"""
pack_bisrv.py — build / unpack SF2000 main-firmware images (bisrv.asd).

Recovered boot contract (Hichip H1512 bootloader, 2nd stage):

  * File is read from  SD card path  `0:BIOS/bisrv.asd`
  * First 4 bytes must be "LCFG" (checked as LE u32 0x4746434C)
  * Header is 0x200 bytes; the bootloader strips it and jumps to the
    first byte of the payload (0x80000200 after copying to SDRAM).
  * Header fields used by the bootloader:
       0x184  u32 LE  payload size in bytes
       0x18C  u32 LE  CRC-32/MPEG-2 of the payload
      (0x180 and 0x188 are NOT validated by this bootloader revision)
  * CRC = CRC-32/MPEG-2: poly 0x04C11DB7, init 0xFFFFFFFF,
    non-reflected, no final XOR, MSB-first byte processing.

Payload layout (payload = file[0x200:]):
  * 0x000..0xDFF  zero padding (acts as a NOP sled)
  * 0xE00..       MIPS little-endian code (crt0 at 0x1000 in stock fw)
"""

import struct
import sys

HEADER_SIZE = 0x200
MAGIC = b"LCFG"
DEFAULT_FLAGS = 0x0101FE01   # bytes 01 FE 01 01 (stock value, not validated)
DEFAULT_CODE_OFFSET = 0x30000


def crc32_mpeg2(data: bytes) -> int:
    """CRC-32/MPEG-2 (non-reflected, poly 0x04C11DB7, init 0xFFFFFFFF, no xorout)."""
    crc = 0xFFFFFFFF
    for b in data:
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) & 0xFFFFFFFF) ^ (0x04C11DB7 if crc & 0x80000000 else 0)
    return crc


def minimal_config_section() -> bytes:
    """Minimal LCFG config section (0x004..0x17F). Content is not checked by
    the bootloader; the firmware's own code may parse it (boot logo, etc.)."""
    sec = bytearray(0x180 - 0x004)
    # 'End' marker used by the stock layout (optional)
    sec[0x178 - 0x004: 0x17C - 0x004] = b"End"
    return bytes(sec)


def build_header(payload_size: int, crc: int, config: bytes = None,
                 flags: int = DEFAULT_FLAGS, code_offset: int = DEFAULT_CODE_OFFSET) -> bytes:
    hdr = bytearray(HEADER_SIZE)
    hdr[0:4] = MAGIC
    if config is None:
        config = minimal_config_section()
    if len(config) > 0x180 - 0x004:
        raise ValueError("config section too large (max 0x17C bytes)")
    hdr[0x004:0x004 + len(config)] = config
    struct.pack_into("<I", hdr, 0x180, flags)
    struct.pack_into("<I", hdr, 0x184, payload_size)
    struct.pack_into("<I", hdr, 0x188, code_offset)
    struct.pack_into("<I", hdr, 0x18C, crc)
    return bytes(hdr)


def pack(payload: bytes, config: bytes = None) -> bytes:
    """Wrap a raw payload into a valid bisrv.asd image."""
    return build_header(len(payload), crc32_mpeg2(payload), config) + payload


def unpack(image: bytes) -> tuple:
    """Return (payload, header_dict) from a bisrv.asd image."""
    if image[0:4] != MAGIC:
        raise ValueError("not an LCFG image (missing 'LCFG' magic)")
    size = struct.unpack_from("<I", image, 0x184)[0]
    crc_stored = struct.unpack_from("<I", image, 0x18C)[0]
    flags = struct.unpack_from("<I", image, 0x180)[0]
    code_offset = struct.unpack_from("<I", image, 0x188)[0]
    payload = image[HEADER_SIZE:HEADER_SIZE + size]
    if len(payload) != size:
        raise ValueError(f"truncated payload: expected {size}, got {len(payload)}")
    hdr = {"flags": flags, "size": size, "code_offset": code_offset, "crc": crc_stored}
    return payload, hdr


def verify(image: bytes) -> bool:
    payload, hdr = unpack(image)
    return crc32_mpeg2(payload) == hdr["crc"]


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__)
        print("usage:")
        print("  pack_bisrv.py pack <payload.bin> <out.bisrv.asd> [reference.asd]")
        print("  pack_bisrv.py unpack <image.bisrv.asd> <payload.bin>")
        print("  pack_bisrv.py verify <image.bisrv.asd>")
        sys.exit(1)

    cmd = sys.argv[1]
    if cmd == "pack":
        payload = open(sys.argv[2], "rb").read()
        config = None
        if len(sys.argv) > 4:
            # reuse the LCFG config section (0x004..0x17F) from a reference image
            ref = open(sys.argv[4], "rb").read()
            config = ref[0x004:0x180]
        image = pack(payload, config)
        open(sys.argv[3], "wb").write(image)
        print(f"wrote {len(image)} bytes -> {sys.argv[3]}")
        print(f"  payload size: {len(payload)}")
        print(f"  crc32/mpeg2:  {crc32_mpeg2(payload):08x}")
    elif cmd == "unpack":
        image = open(sys.argv[2], "rb").read()
        payload, hdr = unpack(image)
        open(sys.argv[3], "wb").write(payload)
        print(f"extracted {len(payload)} bytes -> {sys.argv[3]}")
        print(f"  flags={hdr['flags']:#x} size={hdr['size']:#x} "
              f"code_offset={hdr['code_offset']:#x} crc={hdr['crc']:#x}")
        print(f"  crc valid: {crc32_mpeg2(payload) == hdr['crc']}")
    elif cmd == "verify":
        image = open(sys.argv[2], "rb").read()
        ok = verify(image)
        payload, hdr = unpack(image)
        print(f"payload size: {hdr['size']:#x}")
        print(f"stored crc:   {hdr['crc']:08x}")
        print(f"computed crc: {crc32_mpeg2(payload):08x}")
        print(f"RESULT: {'VALID' if ok else 'INVALID'}")
        sys.exit(0 if ok else 1)
    else:
        print("unknown command", cmd)
        sys.exit(1)
