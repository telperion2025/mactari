/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* main.c — headless host: load flat binary/ROM, run frames (warp or
 * realtime-paced), dump scaled PPM framebuffer and raw audio.
 * Configuration: defaults < --config FILE < CLI args (see host.h). */
#include "machine.h"
#include "state.h"
#include "host.h"
#ifdef HAVE_SDL2
#include "sdl_host.h"   /* gui/ — optional SDL2 frontend (make gui) */
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void usage(const char *p) {
    fprintf(stderr,
        "usage: %s [--config FILE] [--pal|--ntsc] [--mono] [--ram KB] [--rom FILE] [--bin FILE --load ADDR]\n"
        "          [--floppy0 FILE] [--floppy1 FILE] [--hd FILE]\n"
        "          [--frames N] [--cycles N] [--ppm FILE] [--audio FILE] [--trace]\n"
        "          [--save-state FILE] [--load-state FILE] [--debug]\n"
        "          [--serial-tx FILE] [--serial-rx FILE] [--serial-loopback]\n"
        "          [--realtime|--warp] [--scale N] [--gui] [--crt] [--keymap FILE]\n"
        "          [--bench CYCLES]   run a DBRA stress loop and report emulated MHz\n"
        "config file: key=value lines (# comments); keys match long options without '--'\n"
        "precedence: defaults < config file < command line\n", p);
}

static int frame_count;
static FILE *g_audio;
static FILE *g_serial_tx;
static void on_frame(Machine *m) { frame_count++; }
static void on_audio(Machine *m, const int16_t *buf, int n) {
    (void)m;
    if (g_audio) fwrite(buf, sizeof(int16_t), n, g_audio);
}
static void on_serial_tx(Machine *m, uint8_t byte) {
    (void)m;
    if (g_serial_tx) { fputc(byte, g_serial_tx); fflush(g_serial_tx); }
}

int main(int argc, char **argv) {
    HostConfig cfg;
    Machine *m;
    double cpu_hz, frame_seconds;

    hconfig_defaults(&cfg);
    if (hconfig_parse_args(&cfg, argc, argv) != 0) {
        usage(argv[0]);
        return 1;
    }

    m = machine_create(cfg.pal, cfg.ram_kb * 1024);
    m->machine_mono = cfg.mono; /* applied at reset; a loaded state carries its own video mode */
    m->frame_done = on_frame;

    if (cfg.load_state[0]) {
        /* resume from a snapshot: the state carries ROM, RAM and all
           device state, so no rom/bin/floppy options are applied */
        if (machine_load_state(m, cfg.load_state) != 0) {
            fprintf(stderr, "cannot load state %s\n", cfg.load_state);
            return 1;
        }
    } else {
    if (cfg.rom[0]) {
        FILE *f = fopen(cfg.rom, "rb");
        if (!f) { perror("rom"); return 1; }
        m->rom_size = (uint32_t)fread(m->rom, 1, ROM_SIZE, f);
        fclose(f);
        m->rom_loaded = 1;
        /* 256KB images (TOS 2.x / EmuTOS 256k) map at 0xE00000; 192KB at 0xFC0000 */
        m->rom_base = (m->rom_size > 200000) ? 0xE00000 : 0xFC0000;
        fprintf(stderr, "rom: %u bytes at %06X\n", m->rom_size, m->rom_base);
    }
    if (cfg.bin[0]) {
        FILE *f = fopen(cfg.bin, "rb");
        long sz;
        if (!f) { perror("bin"); return 1; }
        fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
        if ((long)cfg.load_addr + sz > (long)(cfg.ram_kb * 1024)) { fprintf(stderr, "bin too large\n"); return 1; }
        fread(m->ram + cfg.load_addr, 1, sz, f);
        fclose(f);
    }
    if (cfg.floppy0[0]) fdc_open_image(m, 0, cfg.floppy0);
    if (cfg.floppy1[0]) fdc_open_image(m, 1, cfg.floppy1);
    if (cfg.hd[0]) fdc_open_hd(m, cfg.hd);

    machine_reset(m);
    }

    if (cfg.audio[0]) {
        g_audio = fopen(cfg.audio, "wb");
        m->audio_samples = on_audio;
    }

    /* RS-232 host bridge: host state, so it applies on the load-state
     * path too (unlike rom/bin/floppy options) */
    if (cfg.serial_tx[0]) {
        g_serial_tx = fopen(cfg.serial_tx, "ab");
        if (!g_serial_tx) { perror("serial-tx"); machine_destroy(m); return 1; }
        m->serial_tx = on_serial_tx;
    }
    if (cfg.serial_rx[0]) {
        m->serial_rx_file = fopen(cfg.serial_rx, "rb");
        if (!m->serial_rx_file) { perror("serial-rx"); machine_destroy(m); return 1; }
        m->serial_rx_pos = 0; /* deliver from the start of the file */
    }
    if (cfg.serial_loopback) m->serial_loopback = 1;

    if (cfg.bench > 0) {
        /* DBRA stress loop: MOVEQ #-1,D0 ; DBRA D0,* */
        struct timespec t0, t1;
        double wall, emu_mhz;
        bus_write32(m, 0, 0x8000);
        bus_write32(m, 4, 0x1000);
        bus_write16(m, 0x1000, 0x70FF);
        bus_write16(m, 0x1002, 0x51C8);
        bus_write16(m, 0x1004, 0xFFFC);
        machine_reset(m);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        machine_run(m, cfg.bench);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        wall = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        emu_mhz = (m->cycles / 1e6) / wall;
        fprintf(stderr, "bench: %llu cycles in %.3f s -> %.1f emulated MHz (%.1fx realtime 8MHz)\n",
                (unsigned long long)m->cycles, wall, emu_mhz, emu_mhz / 8.021);
        machine_destroy(m);
        return 0;
    }

    cpu_hz = m->machine_pal ? CPU_HZ_PAL : CPU_HZ_NTSC;
    frame_seconds = (double)machine_frame_cycles(m) / cpu_hz;

    if (cfg.gui) {
#ifdef HAVE_SDL2
        /* windowed frontend: runs until the window is closed, or
           --frames N when given; paced to the video rate unless
           --warp/--realtime was passed explicitly */
        if (sdl_run(m, &cfg) != 0) {
            machine_destroy(m);
            return 1;
        }
#else
        fprintf(stderr, "this binary was built without SDL2 support; "
                        "rebuild with 'make gui' (needs SDL2 headers)\n");
        machine_destroy(m);
        return 1;
#endif
    } else if (cfg.debug) {
        dbg_repl(m);
    } else if (cfg.cycles > 0) {
        machine_run(m, cfg.cycles);
    } else {
        HostPacer pacer;
        long i;
        double wall;
        host_pacer_init(&pacer, cfg.realtime, frame_seconds);
        for (i = 0; i < cfg.frames; i++) {
            machine_run_frame(m);
            host_pacer_frame(&pacer);
        }
        wall = host_pacer_elapsed(&pacer);
        fprintf(stderr, "ran %llu cycles, %d frames, pc=%06X\n",
                (unsigned long long)m->cycles, frame_count, m->cpu.pc);
        if (cfg.frames > 0 && wall > 0)
            fprintf(stderr, "pace: %s, %.3f s wall, %.1f fps (target %.2f Hz)\n",
                    cfg.realtime ? "realtime" : "warp", wall,
                    cfg.frames / wall, 1.0 / frame_seconds);
    }

    if (cfg.debug || cfg.cycles > 0)
        fprintf(stderr, "ran %llu cycles, %d frames, pc=%06X\n",
                (unsigned long long)m->cycles, frame_count, m->cpu.pc);

    if (cfg.ppm[0]) {
        if (host_write_ppm(m, cfg.ppm, cfg.scale) != 0)
            fprintf(stderr, "cannot write ppm %s\n", cfg.ppm);
    }
    if (cfg.save_state[0]) {
        if (machine_save_state(m, cfg.save_state) != 0) {
            fprintf(stderr, "cannot save state %s\n", cfg.save_state);
            machine_destroy(m);
            return 1;
        }
        fprintf(stderr, "state saved to %s (hash %016llX)\n", cfg.save_state,
                (unsigned long long)machine_state_hash(m));
    }
    if (g_audio) fclose(g_audio);
    if (g_serial_tx) fclose(g_serial_tx);
    machine_destroy(m);
    return 0;
}
