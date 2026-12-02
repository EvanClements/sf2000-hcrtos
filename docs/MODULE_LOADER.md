# Module loader — SD-loaded libretro cores

Goal: more than one libretro core per SD card, loaded at runtime instead of
statically linking one core per build. Design adapts **UniFrog**'s proven
approach (`docs/external-core-loading.md`, `docs/memory-layout.md`), which is
the only hcrtos/SF2000 loader known to work.

## Why not `dlopen`

hcrtos is FreeRTOS + a POSIX shim with **no dynamic linker**. Every core exports
the same `retro_*` symbols, so static multi-core collides. The solution is a
small custom loader for **fixed-address, fully-linked module images**.

## Module model

- Each core is a **fully-linked, fixed-address ELF** (newlib + libstdc++ +
  libretro-common + the core all linked in), stripped to a raw image with a
  small header. No runtime symbol resolution — the module is self-contained.
- The module lives on the SD card at `/mnt/sda1/cores/<id>.bin`.
- It exports the libretro API through a `struct core_module_exports` returned
  by its entry point. The firmware never calls raw module addresses directly.

## Memory slot

- Modules load into a **reserved high-memory slot**, not `malloc`.
- Preliminary slot: cached `0x82000000`, physical `0x02000000` (matches
  UniFrog's appmem arena; 128 MiB device has ~94 MiB there).
- **TODO**: confirm against `board/hc15xx/common/dts/sf2000_min.dts` and
  reserve it via a `memory-mapping`/reserved-memory node so the kernel heap
  can't hand it out. The loader must query the slot from the ABI, not assume it.

## `$gp` boundary (the hard MIPS bit)

MIPS O32 code uses the `$gp` global pointer; the module and the firmware have
different `_gp`. All cross-boundary calls go through trampolines
(`module_trampolines.S`):

- **host → core**: save firmware `$gp`, load module `$gp`, `jalr` target,
  restore firmware `$gp`. Valid because every libretro API entry point takes
  at most one pointer argument (`a0`).
- **core → host callbacks**: the firmware registers *wrapper* functions with
  `retro_set_*`; each wrapper saves the module `$gp`, loads the firmware `$gp`,
  tail-calls the real host callback, restores the module `$gp`. Valid because
  every libretro callback takes ≤4 register arguments.

Rule (from UniFrog): never add a callback with >4 words of args, 64-bit args,
struct-by-value, or variadic args without a purpose-built trampoline.

## ABI (firmware services passed to the module)

`struct sf_core_abi` is passed to the module entry. Versioned (major/minor +
table size). Minimal surface for libretro cores:

- `log` (firmware printf to SD log / UART)
- `cache_flush` / `cache_invalidate` (for future JIT cores; FCEUmm/Gambatte
  don't need them — host handles fb0 cache ops)

## Loader steps (`module_loader.c`)

1. Open `/mnt/sda1/cores/<id>.bin`, read + verify the header (magic, endian,
   version, slot fits).
2. Read the image into the reserved slot (cached address).
3. Clear BSS.
4. `cache_flush` + `cache_invalidate` the loaded range.
5. Call `entry(&abi)` → `struct core_module_exports *`.
6. Hand the exports + module `$gp` to the frontend (`retro_main.c`), which
   calls through the trampolines.

## Build side (next step, not yet implemented)

- Each core currently builds `libfceumm.a` / `libgambatte.a`. For modules we
  instead link a **fixed-address ELF** at the slot address with a custom linker
  script, then `objcopy` to a raw image and prepend the header.
- Add a `core_module_entry()` shim per core that fills
  `struct core_module_exports` from its `retro_*` symbols.
- Package as `/mnt/sda1/cores/{fceumm,gambatte,...}.bin`.

## Integration order

1. ~~Loader + ABI + trampolines~~ (this change, unbuilt).
2. Reserve the memory slot in the DTS; confirm the address.
3. Build-side: package FCEUmm + Gambatte as `.bin` modules.
4. `retro_main.c`: pick module by ROM extension, load, and call via
   trampolines.
5. Drop the static-core `choice` (or keep it as a dev-only fallback).
