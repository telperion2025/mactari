/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* bus.c — memory map and MMIO dispatch */
#include "machine.h"
#include <string.h>

/* Latch a bus error for an unmapped access; the CPU raises vector 2 at the
   next instruction boundary. The access itself returns 0xFF / is dropped. */
static void bus_fault(Machine *m, uint32_t a, int write, int size) {
    if (!m->bus_error_pending) {
        m->bus_error_pending = 1;
        m->bus_error_addr = a & 0xFFFFFF;
        m->bus_error_write = write;
        m->bus_error_size = size;
    }
}

/* Would this access hit truly undecoded space on a stock ST (bus error)?
 *
 * The ST MMU acknowledges the whole ST-RAM window below the cartridge port,
 * so accesses beyond the populated RAM do NOT fault there: reads float high
 * (0xFF) and writes are lost.  TOS/EmuTOS rely on this for their RAM size
 * pattern test.  Bus errors happen in the I/O page gaps and in the gap
 * between the ROM/cartridge area and the I/O page; EmuTOS uses protected
 * probes there to detect optional hardware (STE DMA sound, Falcon, ...).
 * Device ranges mirror the dispatch ranges in io.c exactly. */
static int should_fault(Machine *m, uint32_t a, int write) {
    a &= 0xFFFFFF;
    if (a < 0xFA0000) return 0; /* ST-RAM window incl. ROM at 0xE00000: never faults */
    if (a < 0xFC0000) return 0; /* cartridge port floats */
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size)
        return 0; /* ROM (192K images live at 0xFC0000) */
    if (a < 0xFF8000) return 1; /* unmapped gap */
    if (a < 0xFF8004) return 0; /* ST MMU config register (0xFF8001) */
    if (a >= 0xFF8200 && a < 0xFF8270) return 0; /* shifter/GLUE */
    if (a >= 0xFF8600 && a < 0xFF8610) return 0; /* DMA/FDC */
    if (a >= 0xFF8800 && a < 0xFF8803) return 0; /* PSG */
    if (a >= 0xFF8A00 && a < 0xFF8A40) return 0; /* blitter */
    if (a >= MFP_BASE && a < MFP_BASE + 0x40) return 0; /* MFP */
    if (a >= 0xFFFC00 && a < 0xFFFC08) return 0; /* ACIAs */
    return 1;
}

uint8_t bus_read8(Machine *m, uint32_t a) {
    a &= 0xFFFFFF;
    if (should_fault(m, a, 0)) { bus_fault(m, a, 0, 1); return 0xFF; }
    /* at reset the bottom 8 bytes are ROM-overlaid (reset vector fetch) */
    if (a < 8 && m->low_rom_overlay && m->rom_loaded) return m->rom[a];
    if (a < m->ram_size) return m->ram[a];
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size)
        return m->rom[a - m->rom_base];
    if (a == 0xFF8001) return m->st_mmu_config; /* ST MMU config register */
    if (a >= 0xFA0000 && a < 0xFC0000) return 0xFF; /* cartridge: none */
    /* I/O page */
    if (a >= 0xFF8000) return io_read8(m, a);
    return 0xFF; /* floating bus beyond populated RAM */
}

uint16_t bus_read16(Machine *m, uint32_t a) {
    a &= 0xFFFFFE;
    if (should_fault(m, a, 0)) { bus_fault(m, a, 0, 2); return 0xFFFF; }
    if (a < 8 && m->low_rom_overlay && m->rom_loaded)
        return (uint16_t)((m->rom[a] << 8) | m->rom[a + 1]);
    if (a < m->ram_size - 1) return (uint16_t)((m->ram[a] << 8) | m->ram[a + 1]);
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size) {
        uint32_t o = a - m->rom_base;
        return (uint16_t)((m->rom[o] << 8) | m->rom[o + 1]);
    }
    if (a == 0xFF8000) /* word read of the MMU config: high byte floats */
        return (uint16_t)(0xFF00 | m->st_mmu_config);
    if (a >= 0xFF8000) return io_read16(m, a);
    /* odd/unaligned fallback */
    return (uint16_t)((bus_read8(m, a) << 8) | bus_read8(m, a + 1));
}

uint32_t bus_read32(Machine *m, uint32_t a) {
    return ((uint32_t)bus_read16(m, a) << 16) | bus_read16(m, a + 2);
}

void bus_write8(Machine *m, uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (a < 8) m->low_rom_overlay = 0; /* first write to low RAM kills the ROM overlay */
    if (should_fault(m, a, 1)) { bus_fault(m, a, 1, 1); return; }
    if (a < m->ram_size) { m->ram[a] = v; return; }
    if (a == 0xFF8001) { m->st_mmu_config = v; return; } /* ST MMU config register */
    if (a >= 0xFF8000) { io_write8(m, a, v); return; }
    /* ROM/cartridge/floating bus: writes are lost */
}

void bus_write16(Machine *m, uint32_t a, uint16_t v) {
    a &= 0xFFFFFE;
    if (a < 8) m->low_rom_overlay = 0;
    if (should_fault(m, a, 1)) { bus_fault(m, a, 1, 2); return; }
    if (a < m->ram_size - 1) { m->ram[a] = v >> 8; m->ram[a + 1] = v & 0xFF; return; }
    if (a == 0xFF8000) { m->st_mmu_config = (uint8_t)v; return; } /* low byte = register */
    if (a >= 0xFF8000) { io_write16(m, a, v); return; }
    /* ROM/cartridge/floating bus: writes are lost */
}

void bus_write32(Machine *m, uint32_t a, uint32_t v) {
    bus_write16(m, a, (uint16_t)(v >> 16));
    bus_write16(m, a + 2, (uint16_t)v);
}
