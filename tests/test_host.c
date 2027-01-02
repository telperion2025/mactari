/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_host.c — headless host services: config file + CLI parsing
 * (precedence, errors), integer-scaled PPM dump, frame pacing
 * (realtime lower bound / warp no-sleep). */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    fputs(content, f);
    fclose(f);
}

static void test_defaults(void) {
    HostConfig c;
    hconfig_defaults(&c);
    CHECK(c.pal == 1);
    CHECK(c.ram_kb == 1024);
    CHECK(c.frames == 5);
    CHECK(c.scale == 1);
    CHECK(c.realtime == 0);
    CHECK(c.rom[0] == 0 && c.ppm[0] == 0);
}

static void test_config_file(void) {
    HostConfig c;
    const char *path = "/tmp/test_host.cfg";
    write_file(path,
        "# comment line\n"
        "\n"
        "pal=0\n"
        "ram=2048\n"
        "rom=build/emutos.img\n"
        "floppy0=disk a.st\n"
        "frames=100\n"
        "realtime=yes\n"
        "scale=3\n"
        "debug=on\n"
        "load=0x1000\n"
        "  cycles = 5000  \n"
        "crt=yes\n"
        "keymap=keys.map\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == 0);
    CHECK(c.pal == 0);
    CHECK(c.ram_kb == 2048);
    CHECK(!strcmp(c.rom, "build/emutos.img"));
    CHECK(!strcmp(c.floppy0, "disk a.st"));   /* inner spaces preserved */
    CHECK(c.frames == 100);
    CHECK(c.realtime == 1);
    CHECK(c.scale == 3);
    CHECK(c.debug == 1);
    CHECK(c.load_addr == 0x1000);
    CHECK(c.cycles == 5000);
    CHECK(c.crt == 1);
    CHECK(!strcmp(c.keymap, "keys.map"));
    remove(path);
}

static void test_config_errors(void) {
    HostConfig c;
    const char *path = "/tmp/test_host_bad.cfg";
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, "/tmp/test_host_nonexistent.cfg") == -1);

    write_file(path, "bogus=1\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);

    write_file(path, "ram=abc\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);

    write_file(path, "no equals sign\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);

    write_file(path, "scale=0\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);

    write_file(path, "pal=maybe\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);
    remove(path);
}

static void test_cli_precedence(void) {
    HostConfig c;
    const char *path = "/tmp/test_host.cfg";
    char *argv1[] = { "prog", "--config", (char *)path, "--pal", "--scale", "2", "--frames", "7" };
    char *argv2[] = { "prog", "--pal", "--config", (char *)path }; /* config after CLI: CLI still wins */
    char *argv3[] = { "prog", "--bogus" };
    char *argv4[] = { "prog", "--scale", "0" };
    char *argv5[] = { "prog", "--scale", "9" };
    char *argv6[] = { "prog", "--ram", "xyz" };
    char *argv7[] = { "prog", "--realtime", "--warp" };

    write_file(path, "pal=0\nram=2048\nscale=3\nframes=100\n");

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 8, argv1) == 0);
    CHECK(c.pal == 1);            /* CLI overrides file */
    CHECK(c.scale == 2);
    CHECK(c.frames == 7);
    CHECK(c.ram_kb == 2048);      /* file value retained */

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 4, argv2) == 0);
    CHECK(c.pal == 1);            /* CLI wins even when --config comes later */
    CHECK(c.ram_kb == 2048);

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 2, argv3) == -1);
    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 3, argv4) == -1);
    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 3, argv5) == -1);
    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 3, argv6) == -1);

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 3, argv7) == 0);
    CHECK(c.realtime == 0);       /* last one wins */

    /* frontend extras: --crt / --keymap (SDL2 frontend options, parsed
       by the shared host config) */
    {
        char *argv8[] = { "prog", "--crt", "--keymap", "keys.map" };
        char *argv9[] = { "prog", "--keymap" };
        hconfig_defaults(&c);
        CHECK(c.crt == 0 && c.keymap[0] == 0);
        CHECK(hconfig_parse_args(&c, 4, argv8) == 0);
        CHECK(c.crt == 1);
        CHECK(!strcmp(c.keymap, "keys.map"));
        hconfig_defaults(&c);
        CHECK(hconfig_parse_args(&c, 2, argv9) == -1);   /* missing value */
    }
    remove(path);
}

/* read a P6 PPM header; returns data offset or -1 */
static long ppm_header(FILE *f, int *w, int *h) {
    char magic[3] = { 0, 0, 0 };
    int maxval;
    if (fscanf(f, "%2s", magic) != 1 || strcmp(magic, "P6")) return -1;
    if (fscanf(f, "%d %d", w, h) != 2) return -1;
    if (fscanf(f, "%d", &maxval) != 1 || maxval != 255) return -1;
    fgetc(f); /* single whitespace after maxval */
    return ftell(f);
}

static void test_ppm_scale(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    FILE *f;
    long off;
    int w, h;
    uint8_t px[3];

    /* source pixels: (3,7) = (10,20,30), (4,7) = (40,50,60) */
    m->shifter.fb[(7 * FB_WIDTH + 3) * 4 + 0] = 10;
    m->shifter.fb[(7 * FB_WIDTH + 3) * 4 + 1] = 20;
    m->shifter.fb[(7 * FB_WIDTH + 3) * 4 + 2] = 30;
    m->shifter.fb[(7 * FB_WIDTH + 4) * 4 + 0] = 40;
    m->shifter.fb[(7 * FB_WIDTH + 4) * 4 + 1] = 50;
    m->shifter.fb[(7 * FB_WIDTH + 4) * 4 + 2] = 60;

    /* scale 1: identity dimensions */
    CHECK(host_write_ppm(m, "/tmp/test_host_s1.ppm", 1) == 0);
    f = fopen("/tmp/test_host_s1.ppm", "rb");
    off = ppm_header(f, &w, &h);
    CHECK(off > 0 && w == FB_WIDTH && h == FB_HEIGHT);
    fseek(f, off + (7 * FB_WIDTH + 3) * 3, SEEK_SET);
    CHECK(fread(px, 1, 3, f) == 3 && px[0] == 10 && px[1] == 20 && px[2] == 30);
    fclose(f);

    /* scale 2: doubled dimensions, each source pixel becomes a 2x2 block */
    CHECK(host_write_ppm(m, "/tmp/test_host_s2.ppm", 2) == 0);
    f = fopen("/tmp/test_host_s2.ppm", "rb");
    off = ppm_header(f, &w, &h);
    CHECK(off > 0 && w == FB_WIDTH * 2 && h == FB_HEIGHT * 2);
    /* all four pixels of the block for source (3,7) */
    for (int dy = 0; dy < 2; dy++) {
        for (int dx = 0; dx < 2; dx++) {
            fseek(f, off + ((14 + dy) * w + 6 + dx) * 3, SEEK_SET);
            CHECK(fread(px, 1, 3, f) == 3 && px[0] == 10 && px[1] == 20 && px[2] == 30);
        }
    }
    /* neighbour source pixel (4,7) -> block at x=8..9, no bleed into x=7 */
    fseek(f, off + (14 * w + 8) * 3, SEEK_SET);
    CHECK(fread(px, 1, 3, f) == 3 && px[0] == 40 && px[1] == 50 && px[2] == 60);
    fseek(f, off + (14 * w + 7) * 3, SEEK_SET);
    CHECK(fread(px, 1, 3, f) == 3 && px[0] == 10);
    fclose(f);

    /* scale clamps: 0 -> 1, 99 -> HOST_MAX_SCALE */
    CHECK(host_write_ppm(m, "/tmp/test_host_s0.ppm", 0) == 0);
    f = fopen("/tmp/test_host_s0.ppm", "rb");
    off = ppm_header(f, &w, &h);
    CHECK(off > 0 && w == FB_WIDTH);
    fclose(f);

    CHECK(host_write_ppm(m, "/tmp/test_host_no_dir/x.ppm", 1) == -1);
    machine_destroy(m);
    remove("/tmp/test_host_s1.ppm");
    remove("/tmp/test_host_s2.ppm");
    remove("/tmp/test_host_s0.ppm");
}

static void test_pacer(void) {
    HostPacer p;
    double e;

    /* realtime: 3 frames at 20 ms must take at least ~50 ms wall time
     * (nanosleep can only overshoot, never undershoot) */
    host_pacer_init(&p, 1, 0.02);
    host_pacer_frame(&p);
    host_pacer_frame(&p);
    host_pacer_frame(&p);
    e = host_pacer_elapsed(&p);
    CHECK(e >= 0.05);
    CHECK(e < 5.0);

    /* warp: never sleeps */
    host_pacer_init(&p, 0, 0.02);
    host_pacer_frame(&p);
    host_pacer_frame(&p);
    host_pacer_frame(&p);
    e = host_pacer_elapsed(&p);
    CHECK(e < 0.5);
}

static void test_serial_config(void) {
    HostConfig c;
    const char *path = "/tmp/test_host_serial.cfg";
    char *argv1[] = { "prog", "--serial-tx", "tx.bin", "--serial-rx", "rx.bin", "--serial-loopback" };
    char *argv2[] = { "prog", "--serial-tx" }; /* missing value */

    write_file(path, "serial_tx=out.bin\nserial_rx=in.bin\nserial_loopback=yes\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == 0);
    CHECK(!strcmp(c.serial_tx, "out.bin"));
    CHECK(!strcmp(c.serial_rx, "in.bin"));
    CHECK(c.serial_loopback == 1);

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 6, argv1) == 0);
    CHECK(!strcmp(c.serial_tx, "tx.bin"));
    CHECK(!strcmp(c.serial_rx, "rx.bin"));
    CHECK(c.serial_loopback == 1);

    hconfig_defaults(&c);
    CHECK(hconfig_parse_args(&c, 2, argv2) == -1);

    write_file(path, "serial_loopback=maybe\n");
    hconfig_defaults(&c);
    CHECK(hconfig_load_file(&c, path) == -1);
    remove(path);
}

int main(void) {
    test_defaults();
    test_config_file();
    test_config_errors();
    test_cli_precedence();
    test_serial_config();
    test_ppm_scale();
    test_pacer();
    if (failures == 0) printf("test_host: ALL PASS\n");
    return failures ? 1 : 0;
}
