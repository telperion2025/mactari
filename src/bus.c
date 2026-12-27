/* bus.c — memory map and MMIO dispatch */
#include "machine.h"
#include <string.h>

uint8_t bus_read8(Machine *m, uint32_t a) {
    a &= 0xFFFFFF;
    /* at reset the bottom 8 bytes are ROM-overlaid (reset vector fetch) */
    if (a < 8 && m->low_rom_overlay && m->rom_loaded) return m->rom[a];
    if (a < m->ram_size) return m->ram[a];
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size)
        return m->rom[a - m->rom_base];
    if (a >= 0xFA0000 && a < 0xFC0000) return 0xFF; /* cartridge: none */
    /* I/O page */
    if (a >= 0xFF8000) return io_read8(m, a);
    m->bus_fault_addr = a; /* unmapped: bus error on real hardware */
    return 0xFF;
}

uint16_t bus_read16(Machine *m, uint32_t a) {
    a &= 0xFFFFFE;
    if (a < 8 && m->low_rom_overlay && m->rom_loaded)
        return (uint16_t)((m->rom[a] << 8) | m->rom[a + 1]);
    if (a < m->ram_size - 1) return (uint16_t)((m->ram[a] << 8) | m->ram[a + 1]);
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size) {
        uint32_t o = a - m->rom_base;
        return (uint16_t)((m->rom[o] << 8) | m->rom[o + 1]);
    }
    if (a >= 0xFF8000) return io_read16(m, a);
    /* odd/unaligned fallback (also covers unmapped: read8 flags the fault) */
    return (uint16_t)((bus_read8(m, a) << 8) | bus_read8(m, a + 1));
}

uint32_t bus_read32(Machine *m, uint32_t a) {
    return ((uint32_t)bus_read16(m, a) << 16) | bus_read16(m, a + 2);
}

void bus_write8(Machine *m, uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (a < 8) m->low_rom_overlay = 0; /* first write to low RAM kills the ROM overlay */
    if (a < m->ram_size) { m->ram[a] = v; return; }
    if (a >= 0xFF8000) { io_write8(m, a, v); return; }
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size) return; /* ROM: ignore */
    if (a >= 0xFA0000 && a < 0xFC0000) return; /* cartridge: ignore */
    m->bus_fault_addr = a; /* unmapped: bus error on real hardware */
}

void bus_write16(Machine *m, uint32_t a, uint16_t v) {
    a &= 0xFFFFFE;
    if (a < 8) m->low_rom_overlay = 0;
    if (a < m->ram_size - 1) { m->ram[a] = v >> 8; m->ram[a + 1] = v & 0xFF; return; }
    if (a >= 0xFF8000) { io_write16(m, a, v); return; }
    if (m->rom_loaded && a >= m->rom_base && a < m->rom_base + m->rom_size) return; /* ROM: ignore */
    if (a >= 0xFA0000 && a < 0xFC0000) return; /* cartridge: ignore */
    m->bus_fault_addr = a; /* unmapped: bus error on real hardware */
}

void bus_write32(Machine *m, uint32_t a, uint32_t v) {
    bus_write16(m, a, (uint16_t)(v >> 16));
    bus_write16(m, a + 2, (uint16_t)v);
}
