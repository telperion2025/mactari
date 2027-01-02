/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* host.c — headless host services: configuration (file + CLI), frame
 * pacing (realtime / warp), integer-scaled PPM dump. See host.h. */
#define _POSIX_C_SOURCE 199309L
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

/* ---- configuration ---- */

void hconfig_defaults(HostConfig *c) {
    memset(c, 0, sizeof *c);
    c->pal = 1;
    c->ram_kb = 1024;
    c->frames = 5;
    c->scale = 1;
    c->realtime = 0; /* warp: run flat out (historical default) */
}

static int parse_bool(const char *v, int *out) {
    if (!strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes") || !strcmp(v, "on")) { *out = 1; return 0; }
    if (!strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "no") || !strcmp(v, "off")) { *out = 0; return 0; }
    return -1;
}

static int parse_u32(const char *v, uint32_t *out) {
    char *end;
    unsigned long n = strtoul(v, &end, 0);
    if (end == v || *end) return -1;
    *out = (uint32_t)n;
    return 0;
}

static int parse_i64(const char *v, int64_t *out) {
    char *end;
    long long n = strtoll(v, &end, 0);
    if (end == v || *end) return -1;
    *out = n;
    return 0;
}

static void copy_path(char *dst, const char *src) {
    strncpy(dst, src, HOST_PATH_MAX - 1);
    dst[HOST_PATH_MAX - 1] = 0;
}

/* apply one key=value pair; returns 0, or -1 on unknown key/bad value */
static int hconfig_set(HostConfig *c, const char *key, const char *val) {
    int b;
    int64_t n;
    uint32_t u;
    if (!strcmp(key, "pal")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->pal = b;
    } else if (!strcmp(key, "mono")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->mono = b;
    } else if (!strcmp(key, "ram")) {
        if (parse_u32(val, &u) != 0) return -1;
        c->ram_kb = u;
    } else if (!strcmp(key, "rom")) copy_path(c->rom, val);
    else if (!strcmp(key, "bin")) copy_path(c->bin, val);
    else if (!strcmp(key, "load")) {
        if (parse_u32(val, &u) != 0) return -1;
        c->load_addr = u;
    }
    else if (!strcmp(key, "floppy0")) copy_path(c->floppy0, val);
    else if (!strcmp(key, "floppy1")) copy_path(c->floppy1, val);
    else if (!strcmp(key, "hd")) copy_path(c->hd, val);
    else if (!strcmp(key, "frames")) {
        if (parse_i64(val, &n) != 0) return -1;
        c->frames = (long)n;
        c->frames_set = 1;
    }
    else if (!strcmp(key, "cycles")) {
        if (parse_i64(val, &n) != 0 || n < 0) return -1;
        c->cycles = (uint64_t)n;
    }
    else if (!strcmp(key, "ppm")) copy_path(c->ppm, val);
    else if (!strcmp(key, "audio")) copy_path(c->audio, val);
    else if (!strcmp(key, "save_state")) copy_path(c->save_state, val);
    else if (!strcmp(key, "load_state")) copy_path(c->load_state, val);
    else if (!strcmp(key, "serial_tx")) copy_path(c->serial_tx, val);
    else if (!strcmp(key, "serial_rx")) copy_path(c->serial_rx, val);
    else if (!strcmp(key, "serial_loopback")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->serial_loopback = b;
    }
    else if (!strcmp(key, "debug")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->debug = b;
    }
    else if (!strcmp(key, "crt")) {
        int b;
        if (parse_bool(val, &b) != 0) return -1;
        c->crt = b;
    }
    else if (!strcmp(key, "keymap")) copy_path(c->keymap, val);
    else if (!strcmp(key, "gui")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->gui = b;
    }
    else if (!strcmp(key, "realtime")) {
        if (parse_bool(val, &b) != 0) return -1;
        c->realtime = b;
        c->realtime_set = 1;
    }
    else if (!strcmp(key, "scale")) {
        if (parse_i64(val, &n) != 0 || n < 1 || n > HOST_MAX_SCALE) return -1;
        c->scale = (int)n;
    }
    else if (!strcmp(key, "bench")) {
        if (parse_i64(val, &n) != 0 || n < 0) return -1;
        c->bench = (uint64_t)n;
    }
    else return -1;
    return 0;
}

static char *trim(char *s) {
    char *end;
    while (*s == ' ' || *s == '\t') s++;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
        *--end = 0;
    return s;
}

int hconfig_load_file(HostConfig *c, const char *path) {
    FILE *f = fopen(path, "r");
    char line[512];
    int lineno = 0, rc = 0;
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *s, *eq, *key, *val;
        lineno++;
        s = trim(line);
        if (!*s || *s == '#') continue;
        eq = strchr(s, '=');
        if (!eq) { rc = -1; break; }
        *eq = 0;
        key = trim(s);
        val = trim(eq + 1);
        if (hconfig_set(c, key, val) != 0) {
            fprintf(stderr, "config %s:%d: bad key or value: %s\n", path, lineno, key);
            rc = -1;
            break;
        }
    }
    fclose(f);
    return rc;
}

int hconfig_parse_args(HostConfig *c, int argc, char **argv) {
    int i;
    /* pass 1: config files, so CLI always overrides regardless of order */
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--config") && i + 1 < argc) {
            if (hconfig_load_file(c, argv[i + 1]) != 0) return -1;
            i++;
        }
    }
    /* pass 2: command line */
    for (i = 1; i < argc; i++) {
        int64_t n;
        uint32_t u;
        if (!strcmp(argv[i], "--config") && i + 1 < argc) { i++; continue; }
        else if (!strcmp(argv[i], "--pal")) c->pal = 1;
        else if (!strcmp(argv[i], "--ntsc")) c->pal = 0;
        else if (!strcmp(argv[i], "--mono")) c->mono = 1;
        else if (!strcmp(argv[i], "--ram") && i + 1 < argc) {
            if (parse_u32(argv[++i], &u) != 0) return -1;
            c->ram_kb = u;
        }
        else if (!strcmp(argv[i], "--rom") && i + 1 < argc) copy_path(c->rom, argv[++i]);
        else if (!strcmp(argv[i], "--bin") && i + 1 < argc) copy_path(c->bin, argv[++i]);
        else if (!strcmp(argv[i], "--load") && i + 1 < argc) {
            if (parse_u32(argv[++i], &u) != 0) return -1;
            c->load_addr = u;
        }
        else if (!strcmp(argv[i], "--floppy0") && i + 1 < argc) copy_path(c->floppy0, argv[++i]);
        else if (!strcmp(argv[i], "--floppy1") && i + 1 < argc) copy_path(c->floppy1, argv[++i]);
        else if (!strcmp(argv[i], "--hd") && i + 1 < argc) copy_path(c->hd, argv[++i]);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            if (parse_i64(argv[++i], &n) != 0) return -1;
            c->frames = (long)n;
            c->frames_set = 1;
        }
        else if (!strcmp(argv[i], "--cycles") && i + 1 < argc) {
            if (parse_i64(argv[++i], &n) != 0 || n < 0) return -1;
            c->cycles = (uint64_t)n;
        }
        else if (!strcmp(argv[i], "--ppm") && i + 1 < argc) copy_path(c->ppm, argv[++i]);
        else if (!strcmp(argv[i], "--audio") && i + 1 < argc) copy_path(c->audio, argv[++i]);
        else if (!strcmp(argv[i], "--save-state") && i + 1 < argc) copy_path(c->save_state, argv[++i]);
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) copy_path(c->load_state, argv[++i]);
        else if (!strcmp(argv[i], "--serial-tx") && i + 1 < argc) copy_path(c->serial_tx, argv[++i]);
        else if (!strcmp(argv[i], "--serial-rx") && i + 1 < argc) copy_path(c->serial_rx, argv[++i]);
        else if (!strcmp(argv[i], "--serial-loopback")) c->serial_loopback = 1;
        else if (!strcmp(argv[i], "--debug")) c->debug = 1;
        else if (!strcmp(argv[i], "--gui")) c->gui = 1;
        else if (!strcmp(argv[i], "--crt")) c->crt = 1;
        else if (!strcmp(argv[i], "--keymap") && i + 1 < argc) copy_path(c->keymap, argv[++i]);
        else if (!strcmp(argv[i], "--trace")) { } /* accepted, no-op */
        else if (!strcmp(argv[i], "--realtime")) { c->realtime = 1; c->realtime_set = 1; }
        else if (!strcmp(argv[i], "--warp")) { c->realtime = 0; c->realtime_set = 1; }
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
            if (parse_i64(argv[++i], &n) != 0 || n < 1 || n > HOST_MAX_SCALE) return -1;
            c->scale = (int)n;
        }
        else if (!strcmp(argv[i], "--bench") && i + 1 < argc) {
            if (parse_i64(argv[++i], &n) != 0 || n < 0) return -1;
            c->bench = (uint64_t)n;
        }
        else return -1;
    }
    return 0;
}

/* ---- scaled PPM dump ---- */

int host_write_ppm(const Machine *m, const char *path, int scale) {
    FILE *f;
    uint8_t *row;
    int x, y, sx, sy, w;
    if (scale < 1) scale = 1;
    if (scale > HOST_MAX_SCALE) scale = HOST_MAX_SCALE;
    f = fopen(path, "wb");
    if (!f) return -1;
    w = FB_WIDTH * scale;
    row = malloc((size_t)w * 3);
    if (!row) { fclose(f); return -1; }
    fprintf(f, "P6\n%d %d\n255\n", w, FB_HEIGHT * scale);
    for (y = 0; y < FB_HEIGHT; y++) {
        uint8_t *p = row;
        for (x = 0; x < FB_WIDTH; x++) {
            const uint8_t *px = &m->shifter.fb[((size_t)y * FB_WIDTH + x) * 4];
            for (sx = 0; sx < scale; sx++) {
                *p++ = px[0];
                *p++ = px[1];
                *p++ = px[2];
            }
        }
        for (sy = 0; sy < scale; sy++)
            fwrite(row, 3, (size_t)w, f);
    }
    free(row);
    fclose(f);
    return 0;
}

/* ---- frame pacing ---- */

static double ts_diff(struct timespec a, struct timespec b) {
    return (double)(a.tv_sec - b.tv_sec) + (double)(a.tv_nsec - b.tv_nsec) / 1e9;
}

void host_pacer_init(HostPacer *p, int realtime, double frame_seconds) {
    memset(p, 0, sizeof *p);
    p->realtime = realtime;
    p->frame_seconds = frame_seconds;
    clock_gettime(CLOCK_MONOTONIC, &p->t0);
    p->next = p->t0;
}

void host_pacer_frame(HostPacer *p) {
    struct timespec now, req;
    double behind;
    if (!p->realtime) return;
    /* advance the deadline by one frame */
    p->next.tv_nsec += (long)(p->frame_seconds * 1e9);
    while (p->next.tv_nsec >= 1000000000L) {
        p->next.tv_nsec -= 1000000000L;
        p->next.tv_sec++;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    behind = ts_diff(now, p->next); /* > 0: deadline already passed */
    if (behind > p->frame_seconds) {
        /* more than one frame behind: resync instead of spiralling */
        p->next = now;
        return;
    }
    if (behind < 0) {
        double remain = -behind;
        req.tv_sec = (time_t)remain;
        req.tv_nsec = (long)((remain - (double)req.tv_sec) * 1e9);
        while (nanosleep(&req, &req) != 0 && errno == EINTR)
            ;
    }
}

double host_pacer_elapsed(const HostPacer *p) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return ts_diff(now, p->t0);
}
