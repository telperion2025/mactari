/* test_mono.c — high-res mono 71 Hz video mode (mono monitor attached):
 * 224 cycles/line x 501 lines (~71.5 Hz at the PAL clock), GPIP7 mono
 * detect, resolution register high-res bit, 640x400 1bpp rendering,
 * and state round-trip of the video mode. */
#include "machine.h"
#include "state.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int frame_count;
static void on_frame(Machine *m) { (void)m; frame_count++; }

static Machine *new_machine(int mono) {
    Machine *m = machine_create(1, 512 * 1024);
    m->machine_mono = mono;
    bus_write32(m, 0, 0x8000);       /* reset SSP */
    bus_write32(m, 4, 0x1000);       /* reset PC */
    bus_write32(m, 0x70 * 4, 0x2000); /* VBL autovector -> handler */
    /* main at 0x1000: move.w #$2300,sr (IPL 3); bra.s * */
    bus_write16(m, 0x1000, 0x46FC);
    bus_write16(m, 0x1002, 0x2300);
    bus_write16(m, 0x1004, 0x60FE);
    /* VBL handler at 0x2000: rte */
    bus_write16(m, 0x2000, 0x4E73);
    machine_reset(m);
    frame_count = 0;
    m->frame_done = on_frame;
    return m;
}

static void test_color_defaults(void) {
    Machine *m = new_machine(0);
    CHECK(shifter_lines(m) == 313);
    CHECK(machine_frame_cycles(m) == 313u * 512u);
    CHECK((mfp_read(m, MFP_BASE + MFP_GPIPDDR) & 0x80) != 0); /* no mono monitor */
    /* high-res bit is masked off on color machines */
    shifter_write(m, 0xFF8260, 2);
    CHECK(shifter_read(m, 0xFF8260) == 0);
    machine_destroy(m);
}

static void test_mono_timing(void) {
    Machine *m = new_machine(1);
    CHECK(m->shifter.mono == 1);
    CHECK(shifter_lines(m) == MONO_LINES);
    CHECK(machine_frame_cycles(m) == (uint32_t)MONO_LINES * MONO_CYCLES_PER_LINE);
    CHECK(machine_frame_cycles(m) == 112224u);
    /* GPIP7 mono detect asserted (active low) */
    CHECK((mfp_read(m, MFP_BASE + MFP_GPIPDDR) & 0x80) == 0);
    /* resolution register accepts high-res (2) on mono machines */
    shifter_write(m, 0xFF8260, 2);
    CHECK(shifter_read(m, 0xFF8260) == 2);
    /* VBL rate: ~71.5 Hz at the PAL clock -> ~71 frames in 1 second */
    machine_run(m, 8021050);
    CHECK(m->shifter.frame >= 70 && m->shifter.frame <= 72);
    CHECK(frame_count >= 70 && frame_count <= 72);
    machine_destroy(m);
}

static void test_mono_render(void) {
    Machine *m = new_machine(1);
    uint8_t *px;
    shifter_write(m, 0xFF8260, 2);           /* high res */
    m->shifter.base = 0x10000;
    /* row 0: first pixel black (bit15 of word 0), rest white */
    bus_write16(m, 0x10000, 0x8000);
    /* row 1: first 16 pixels black */
    bus_write16(m, 0x10000 + 80, 0xFFFF);
    /* row 399 (last visible line 433): pixel 639 black (bit0 of word 39) */
    bus_write16(m, 0x10000 + 399 * 80 + 39 * 2, 0x0001);
    /* render the first visible line (line 34 -> fb row 0) directly */
    m->shifter.line = MONO_VIS_TOP;
    shifter_render_line(m);
    px = &m->shifter.fb[0];
    CHECK(px[0] == 0 && px[1] == 0 && px[2] == 0);       /* pixel 0 black */
    px = &m->shifter.fb[1 * 4];
    CHECK(px[0] == 255 && px[1] == 255 && px[2] == 255); /* pixel 1 white */
    /* row 1 via line 35 */
    m->shifter.line = MONO_VIS_TOP + 1;
    shifter_render_line(m);
    px = &m->shifter.fb[(1 * FB_WIDTH + 15) * 4];
    CHECK(px[0] == 0);                                  /* pixel 15 black */
    px = &m->shifter.fb[(1 * FB_WIDTH + 16) * 4];
    CHECK(px[0] == 255);                                /* pixel 16 white */
    /* last visible row */
    m->shifter.line = MONO_VIS_TOP + 399;
    shifter_render_line(m);
    px = &m->shifter.fb[(399 * FB_WIDTH + 639) * 4];
    CHECK(px[0] == 0);                                  /* pixel 639 black */
    px = &m->shifter.fb[(399 * FB_WIDTH + 638) * 4];
    CHECK(px[0] == 255);
    /* border lines are outside the fb: rendering them must not crash */
    m->shifter.line = 0;
    shifter_render_line(m);
    m->shifter.line = 500;
    shifter_render_line(m);
    /* a full frame through the timing path renders without crashing */
    machine_run_frame(m);
    machine_run_frame(m);
    machine_destroy(m);
}

static void test_mono_state(void) {
    Machine *m = new_machine(1);
    Machine *m2;
    uint8_t *buf;
    size_t len;
    shifter_write(m, 0xFF8260, 2);
    machine_run(m, 100000);
    len = machine_state_size(m);
    buf = malloc(len);
    CHECK(machine_state_write(m, buf, len) == 0);
    /* load into a machine created WITHOUT the mono flag: the state
       carries the video mode (shifter.mono + GPIP7 are serialized) */
    m2 = machine_create(1, 512 * 1024);
    CHECK(machine_state_read(m2, buf, len) == 0);
    CHECK(m2->shifter.mono == 1);
    CHECK(shifter_lines(m2) == MONO_LINES);
    CHECK(machine_frame_cycles(m2) == 112224u);
    CHECK((mfp_read(m2, MFP_BASE + MFP_GPIPDDR) & 0x80) == 0);
    CHECK(shifter_read(m2, 0xFF8260) == 2);
    free(buf);
    machine_destroy(m2);
    machine_destroy(m);
}

int main(void) {
    test_color_defaults();
    test_mono_timing();
    test_mono_render();
    test_mono_state();
    if (failures == 0) printf("test_mono: ALL PASS\n");
    return failures ? 1 : 0;
}
