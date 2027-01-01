/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_integration.c — hand-assembled 68000 program: video fill + VBL counting */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int frames;
static void on_frame(Machine *m) { (void)m; frames++; }

int main(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    m->frame_done = on_frame;

    /* program at 0x1000 */
    uint16_t prog[] = {
        0x46FC, 0x2000,             /* MOVE.W #$2000,SR  (IPL=0) */
        0x41F9, 0x0001, 0x0000,     /* LEA $10000,A0 */
        0x203C, 0xAA55, 0xAA55,     /* MOVE.L #$AA55AA55,D0 */
        0x7264,                     /* MOVEQ #100,D1 */
        0x20C0,                     /* loop: MOVE.L D0,(A0)+ */
        0x51C9, 0xFFFC,             /* DBRA D1,loop */
        0x33FC, 0x0F00, 0x00FF, 0x8242, /* MOVE.W #$0F00,$FF8242 palette[1]=red */
        0x33FC, 0x0FF0, 0x00FF, 0x8254, /* MOVE.W #$0FF0,$FF8254 palette[10]=yellow */
        0x13FC, 0x01, 0x00, 0x00FF, 0x8201, /* MOVE.B #1,$FF8201 video base hi */
        0x13FC, 0x00, 0x00, 0x00FF, 0x8203, /* MOVE.B #0,$FF8203 video base mid */
        0x60FE,                     /* bra.s * (spin) */
    };
    for (int i = 0; i < (int)(sizeof prog / 2); i++)
        bus_write16(m, 0x1000 + i * 2, prog[i]);

    /* VBL handler at 0x2000: ADDQ.L #1,$3000 ; RTE */
    uint16_t handler[] = { 0x52B9, 0x0000, 0x3000, 0x4E73 };
    for (int i = 0; i < 4; i++) bus_write16(m, 0x2000 + i * 2, handler[i]);

    bus_write32(m, 0x00, 0x8000);   /* SSP */
    bus_write32(m, 0x04, 0x1000);   /* PC */
    bus_write32(m, 0x70, 0x2000);   /* VBL vector */

    machine_reset(m);
    for (int i = 0; i < 3; i++) machine_run_frame(m);
    /* machine_run_frame stops exactly at the frame boundary, so the VBL
       raised at the last boundary is still pending — let the CPU take it.
       1024 cycles = 2 border lines of the next frame, so only fb rows 0-1
       are overwritten with the border color; row 2 keeps the fill. */
    machine_run(m, 1024);

    CHECK(frames == 3);
    uint32_t vbl_count = bus_read32(m, 0x3000);
    CHECK(vbl_count == 3);
    /* screen memory was filled */
    CHECK(bus_read32(m, 0x10000) == 0xAA55AA55);
    /* framebuffer rendered: first visible pixel uses palette index from 0xAA55 -> 0xA -> yellow */
    int pix_nonzero = 0;
    for (int i = 0; i < 320 * 200 * 4; i += 4)
        if (m->shifter.fb[i] || m->shifter.fb[i + 1] || m->shifter.fb[i + 2]) { pix_nonzero = 1; break; }
    CHECK(pix_nonzero);
    /* exact pixel: 0xAA55 high nibble = 0xA -> palette[10] = 0xFF0 (yellow).
       Row 2 (not 0): the run ends inside the next frame's border, which
       overwrites fb rows 0-1 with the border color. */
    const uint8_t *px = &m->shifter.fb[2 * FB_WIDTH * 4];
    CHECK(px[0] == 255 && px[1] == 255 && px[2] == 0 && px[3] == 255);
    printf("vbl_count=%u frames=%d pix=%d\n", vbl_count, frames, pix_nonzero);

    machine_destroy(m);
    if (failures == 0) printf("test_integration: ALL PASS\n");
    return failures ? 1 : 0;
}
