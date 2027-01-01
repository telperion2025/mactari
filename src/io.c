/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* io.c — I/O page dispatch (0xFF8000-0xFFFFFF) */
#include "machine.h"

uint8_t io_read8(Machine *m, uint32_t a) {
    if (a >= 0xFF8800 && a < 0xFF8803) return psg_read(m, a);
    if (a >= MFP_BASE && a < MFP_BASE + 0x40) return mfp_read(m, a);
    if (a >= 0xFFFC00 && a < 0xFFFC08) return ikbd_read(m, a);
    if (a >= 0xFF8600 && a < 0xFF8610) return (uint8_t)fdc_read(m, a);
    if (a >= 0xFF8A00 && a < 0xFF8A40) return blitter_read8(m, a);
    if (a >= 0xFF8200 && a < 0xFF8270) return (uint8_t)shifter_read(m, a);
    return 0xFF;
}

uint16_t io_read16(Machine *m, uint32_t a) {
    if (a >= 0xFF8800 && a < 0xFF8802) return psg_read(m, a);
    /* MFP registers are bytes at odd addresses; a word read at an even
       address returns 0xFF in the high byte and the register in the low byte */
    if (a >= MFP_BASE && a < MFP_BASE + 0x40) return (uint16_t)(0xFF00 | mfp_read(m, a + 1));
    if (a >= 0xFFFC00 && a < 0xFFFC08) return ikbd_read(m, a);
    if (a >= 0xFF8600 && a < 0xFF8610) return fdc_read(m, a);
    if (a >= 0xFF8A00 && a < 0xFF8A40) return blitter_read16(m, a);
    if (a >= 0xFF8200 && a < 0xFF8270) return (uint16_t)shifter_read(m, a);
    return 0xFFFF;
}

void io_write8(Machine *m, uint32_t a, uint8_t v) {
    if (a >= 0xFF8800 && a < 0xFF8803) { psg_write(m, a, v); return; }
    if (a >= MFP_BASE && a < MFP_BASE + 0x40) { mfp_write(m, a, v); return; }
    if (a >= 0xFFFC00 && a < 0xFFFC08) { ikbd_write(m, a, v); return; }
    if (a >= 0xFF8600 && a < 0xFF8610) { fdc_write(m, a, (uint16_t)v); return; }
    if (a >= 0xFF8A00 && a < 0xFF8A40) { blitter_write8(m, a, v); return; }
    if (a >= 0xFF8200 && a < 0xFF8270) { shifter_write(m, a, v); return; }
}

void io_write16(Machine *m, uint32_t a, uint16_t v) {
    if (a >= 0xFF8800 && a < 0xFF8802) { psg_write(m, a, (uint8_t)v); return; }
    /* word write at an even address: low byte lands on the odd register */
    if (a >= MFP_BASE && a < MFP_BASE + 0x40) { mfp_write(m, a + 1, (uint8_t)v); return; }
    if (a >= 0xFFFC00 && a < 0xFFFC08) { ikbd_write(m, a, (uint8_t)v); return; }
    if (a >= 0xFF8600 && a < 0xFF8610) { fdc_write(m, a, v); return; }
    if (a >= 0xFF8A00 && a < 0xFF8A40) { blitter_write16(m, a, v); return; }
    if (a >= 0xFF8200 && a < 0xFF8270) { shifter_write(m, a, v); return; }
}
