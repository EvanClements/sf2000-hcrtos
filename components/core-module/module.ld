/*
 * module.ld -- fixed-address linker script for SD-loaded core modules.
 *
 * A module is a self-contained image (newlib + libstdc++ + libretro-common +
 * core) linked at CORE_MODULE_LOAD_ADDR (cached KSEG0). It exports
 * core_module_entry(). The firmware copies the raw image there, clears BSS,
 * and calls the entry with the module $gp.
 *
 * Layout summary:
 *   __text_start   .. __image_end   : copied from file (text/rodata/data/sdata)
 *   __bss_start    .. __bss_end     : cleared by the loader
 *   __heap_start   .. __heap_end    : module heap (sbrk), not cleared
 */
ENTRY(core_module_entry)
OUTPUT_FORMAT("elf32-tradlittlemips")

CORE_MODULE_LOAD_ADDR = 0x82000000;
CORE_MODULE_SLOT_SIZE = 0x02000000;   /* 32 MiB */

SECTIONS
{
    . = CORE_MODULE_LOAD_ADDR;

    .text : {
        __text_start = .;
        *(.text)
        *(.text.*)
        *(.gnu.linkonce.t*)
        *(.mips16.fn.*)
        *(.mips16.call.*)
        *(.MIPS.abiflags)
        *(.fini)
        /* Old-style C++ constructors/destructors (GCC 7 MIPS emits .ctors). */
        __CTOR_LIST__ = . ;
        LONG((__CTOR_END__ - __CTOR_LIST__) / 4 - 2)
        KEEP(*(SORT(.ctors)))
        LONG(0)
        __CTOR_END__ = . ;
        __DTOR_LIST__ = . ;
        LONG((__DTOR_END__ - __DTOR_LIST__) / 4 - 2)
        KEEP(*(SORT(.dtors)))
        LONG(0)
        __DTOR_END__ = . ;
        . = ALIGN(16);
    }

    .rodata : {
        __rodata_start = .;
        *(.rodata)
        *(.rodata.*)
        *(.gnu.linkonce.r*)
        *(.rdata)
        . = ALIGN(4);
    }

    .data : {
        __data_start = .;
        *(.data)
        *(.data.*)
        *(.gnu.linkonce.d*)
        *(.gcc_except_table)
        *(.gcc_except_table.*)
        *(.got*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        . = ALIGN(4);
    }

    _gp = ALIGN(16) + 0x7FF0;

    .lit8 : { *(.lit8) }
    .lit4 : { *(.lit4) }

    .sdata : {
        *(.sdata)
        *(.sdata.*)
        *(.gnu.linkonce.s*)
        . = ALIGN(4);
        __image_end = .;
    }

    .sbss : {
        __bss_start = .;
        *(.sbss)
        *(.sbss.*)
        *(.gnu.linkonce.sb.*)
        *(.scommon)
    }

    .bss : {
        *(.dynbss)
        *(.bss)
        *(.bss.*)
        *(.gnu.linkonce.b.*)
        *(COMMON)
        . = ALIGN(64);
        __bss_end = .;
    }

    /* Reserved module heap (NOLOAD: not part of the file image). */
    .heap (NOLOAD) : {
        __heap_start = .;
        . += 0x02000000;   /* reserve 32 MiB for the module heap */
        __heap_end = .;
    }

    __mem_end = .;
}
