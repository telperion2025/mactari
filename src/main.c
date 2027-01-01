/* main.c — headless host: load flat binary, run frames, dump PPM framebuffer */
#include "machine.h"
#include "state.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void usage(const char *p) {
    fprintf(stderr,
        "usage: %s [--pal|--ntsc] [--ram KB] [--rom FILE] [--bin FILE --load ADDR]\n"
        "          [--floppy0 FILE] [--floppy1 FILE] [--hd FILE]\n"
        "          [--frames N] [--cycles N] [--ppm FILE] [--audio FILE] [--trace]\n"
        "          [--save-state FILE] [--load-state FILE] [--debug]\n"
        "          [--bench CYCLES]   run a DBRA stress loop and report emulated MHz\n", p);
}

static int frame_count;
static FILE *g_audio;
static void on_frame(Machine *m) { frame_count++; }
static void on_audio(Machine *m, const int16_t *buf, int n) {
    (void)m;
    if (g_audio) fwrite(buf, sizeof(int16_t), n, g_audio);
}

int main(int argc, char **argv) {
    int pal = 1;
    uint32_t ram = 1024 * 1024;
    const char *rom = NULL, *bin = NULL, *ppm = NULL, *audio = NULL;
    const char *fl0 = NULL, *fl1 = NULL, *hd = NULL;
    const char *save_state = NULL, *load_state = NULL;
    int debug = 0;
    uint32_t load_addr = 0;
    long frames = 5, cycles = 0, bench = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--pal")) pal = 1;
        else if (!strcmp(argv[i], "--ntsc")) pal = 0;
        else if (!strcmp(argv[i], "--ram") && i + 1 < argc) ram = (uint32_t)atoi(argv[++i]) * 1024;
        else if (!strcmp(argv[i], "--rom") && i + 1 < argc) rom = argv[++i];
        else if (!strcmp(argv[i], "--bin") && i + 1 < argc) bin = argv[++i];
        else if (!strcmp(argv[i], "--load") && i + 1 < argc) load_addr = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--floppy0") && i + 1 < argc) fl0 = argv[++i];
        else if (!strcmp(argv[i], "--floppy1") && i + 1 < argc) fl1 = argv[++i];
        else if (!strcmp(argv[i], "--hd") && i + 1 < argc) hd = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--cycles") && i + 1 < argc) cycles = atol(argv[++i]);
        else if (!strcmp(argv[i], "--ppm") && i + 1 < argc) ppm = argv[++i];
        else if (!strcmp(argv[i], "--audio") && i + 1 < argc) audio = argv[++i];
        else if (!strcmp(argv[i], "--save-state") && i + 1 < argc) save_state = argv[++i];
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) load_state = argv[++i];
        else if (!strcmp(argv[i], "--debug")) debug = 1;
        else if (!strcmp(argv[i], "--trace")) { }
        else if (!strcmp(argv[i], "--bench") && i + 1 < argc) bench = atol(argv[++i]);
        else { usage(argv[0]); return 1; }
    }

    Machine *m = machine_create(pal, ram);
    m->frame_done = on_frame;

    if (load_state) {
        /* resume from a snapshot: the state carries ROM, RAM and all
           device state, so no rom/bin/floppy options are applied */
        if (machine_load_state(m, load_state) != 0) {
            fprintf(stderr, "cannot load state %s\n", load_state);
            return 1;
        }
    } else {
    if (rom) {
        FILE *f = fopen(rom, "rb");
        if (!f) { perror("rom"); return 1; }
        m->rom_size = (uint32_t)fread(m->rom, 1, ROM_SIZE, f);
        fclose(f);
        m->rom_loaded = 1;
        /* 256KB images (TOS 2.x / EmuTOS 256k) map at 0xE00000; 192KB at 0xFC0000 */
        m->rom_base = (m->rom_size > 200000) ? 0xE00000 : 0xFC0000;
        fprintf(stderr, "rom: %u bytes at %06X\n", m->rom_size, m->rom_base);
    }
    if (bin) {
        FILE *f = fopen(bin, "rb");
        if (!f) { perror("bin"); return 1; }
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if ((long)load_addr + sz > (long)ram) { fprintf(stderr, "bin too large\n"); return 1; }
        fread(m->ram + load_addr, 1, sz, f);
        fclose(f);
        /* if no ROM, set reset vectors from loaded binary */
        if (!m->rom_loaded) {
            uint32_t ssp = bus_read32(m, 0);
            uint32_t pc = bus_read32(m, 4);
            (void)ssp; (void)pc;
        }
    }
    if (fl0) fdc_open_image(m, 0, fl0);
    if (fl1) fdc_open_image(m, 1, fl1);
    if (hd) fdc_open_hd(m, hd);

    machine_reset(m);
    }

    if (audio) {
        g_audio = fopen(audio, "wb");
        m->audio_samples = on_audio;
    }

    if (bench > 0) {
        /* DBRA stress loop: MOVEQ #-1,D0 ; DBRA D0,* */
        bus_write32(m, 0, 0x8000);
        bus_write32(m, 4, 0x1000);
        bus_write16(m, 0x1000, 0x70FF);
        bus_write16(m, 0x1002, 0x51C8);
        bus_write16(m, 0x1004, 0xFFFC);
        machine_reset(m);
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        machine_run(m, (uint64_t)bench);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double wall = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        double emu_mhz = (m->cycles / 1e6) / wall;
        fprintf(stderr, "bench: %llu cycles in %.3f s -> %.1f emulated MHz (%.1fx realtime 8MHz)\n",
                (unsigned long long)m->cycles, wall, emu_mhz, emu_mhz / 8.021);
        machine_destroy(m);
        return 0;
    }

    if (debug) {
        dbg_repl(m);
    } else if (cycles > 0) machine_run(m, (uint64_t)cycles);
    else for (long i = 0; i < frames; i++) machine_run_frame(m);

    fprintf(stderr, "ran %llu cycles, %d frames, pc=%06X\n",
            (unsigned long long)m->cycles, frame_count, m->cpu.pc);

    if (ppm) {
        FILE *f = fopen(ppm, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", FB_WIDTH, FB_HEIGHT);
            for (int i = 0; i < FB_WIDTH * FB_HEIGHT; i++)
                fwrite(&m->shifter.fb[i * 4], 1, 3, f);
            fclose(f);
        }
    }
    if (save_state) {
        if (machine_save_state(m, save_state) != 0) {
            fprintf(stderr, "cannot save state %s\n", save_state);
            machine_destroy(m);
            return 1;
        }
        fprintf(stderr, "state saved to %s (hash %016llX)\n", save_state,
                (unsigned long long)machine_state_hash(m));
    }
    if (g_audio) fclose(g_audio);
    machine_destroy(m);
    return 0;
}
