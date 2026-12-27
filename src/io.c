/* io.c — I/O page dispatch (0xFF8000-0xFF8FFF) */
#include "machine.h"

uint8_t io_read8(Machine *m, uint32_t a) {
    if (a >= 0xFF8800 && a < 0xFF8803) return psg_read(m, a);
    if (a >= 0xFF8900 && a < 0xFF8940) return mfp_read(m, a);
    if (a >= 0xFFFA00 && a < 0xFFFA60) return mfp_read(m, a);
    if (a >= 0xFFFC00 && a < 0xFFFC08) return ikbd_read(m, a);
    if (a >= 0xFF8600 && a < 0xFF8610) return (uint8_t)fdc_read(m, a);
    if (a >= 0xFF8A00 && a < 0xFF8A40) return (uint8_t)blitter_read(m, a);
    if (a >= 0xFF8200 && a < 0xFF8270) return (uint8_t)shifter_read(m, a);
    if (a >= 0xFF9000) m->bus_fault_addr = a; /* unmapped above the I/O page: bus error */
    return 0xFF;
}

uint16_t io_read16(Machine *m, uint32_t a) {
    if (a >= 0xFF8800 && a < 0xFF8802) return psg_read(m, a);
    if (a >= 0xFFFA00 && a < 0xFFFA60) return mfp_read(m, a);
    if (a >= 0xFF8900) return mfp_read(m, a); /* byte regs; word read = reg at even addr */
    if (a >= 0xFFFC00 && a < 0xFFFC08) return ikbd_read(m, a);
    if (a >= 0xFF8600 && a < 0xFF8610) return fdc_read(m, a);
    if (a >= 0xFF8A00 && a < 0xFF8A40) return blitter_read(m, a);
    if (a >= 0xFF8200 && a < 0xFF8270) return shifter_read(m, a);
    if (a >= 0xFF9000) m->bus_fault_addr = a; /* unmapped above the I/O page: bus error */
    return 0xFFFF;
}

void io_write8(Machine *m, uint32_t a, uint8_t v) {
    if (a >= 0xFF8800 && a < 0xFF8803) { psg_write(m, a, v); return; }
    if (a >= 0xFF8900 && a < 0xFF8940) { mfp_write(m, a, v); return; }
    if (a >= 0xFFFA00 && a < 0xFFFA60) { mfp_write(m, a, v); return; }
    if (a >= 0xFFFC00 && a < 0xFFFC08) { ikbd_write(m, a, v); return; }
    if (a >= 0xFF8600 && a < 0xFF8610) { fdc_write(m, a, (uint16_t)v); return; }
    if (a >= 0xFF8A00 && a < 0xFF8A40) { blitter_write(m, a, (uint16_t)v); return; }
    if (a >= 0xFF8200 && a < 0xFF8270) { shifter_write(m, a, (uint16_t)v); return; }
    if (a >= 0xFF9000) m->bus_fault_addr = a;
}

void io_write16(Machine *m, uint32_t a, uint16_t v) {
    if (a >= 0xFF8800 && a < 0xFF8802) { psg_write(m, a, (uint8_t)v); return; }
    if (a >= 0xFF8900 && a < 0xFF8940) { mfp_write(m, a, (uint8_t)v); return; }
    if (a >= 0xFFFA00 && a < 0xFFFA60) { mfp_write(m, a, (uint8_t)v); return; }
    if (a >= 0xFFFC00 && a < 0xFFFC08) { ikbd_write(m, a, (uint8_t)v); return; }
    if (a >= 0xFF8600 && a < 0xFF8610) { fdc_write(m, a, v); return; }
    if (a >= 0xFF8A00 && a < 0xFF8A40) { blitter_write(m, a, v); return; }
    if (a >= 0xFF8200 && a < 0xFF8270) { shifter_write(m, a, v); return; }
    if (a >= 0xFF9000) m->bus_fault_addr = a;
}
