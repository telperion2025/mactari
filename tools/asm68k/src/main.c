/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* main.c — asm68k command line: assemble a .s file to a flat binary */
#include "asm68k.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *prog) {
    fprintf(stderr,
        "usage: %s [-c] [-O] [-o out] [-l list.txt] [-I incdir] file.s\n"
        "  -c        object mode: emit a relocatable .o68 for ld68k\n"
        "  -O        optimize: relax branches to .s when they fit\n"
        "  -o FILE   output file (default: input name with .bin, or .o68 with -c)\n"
        "  -l FILE   write a listing file\n"
        "  -I DIR    add an include search directory\n", prog);
}

int main(int argc, char **argv) {
    const char *out = NULL, *list = NULL, *input = NULL, *incdir = NULL;
    char outbuf[512];
    int objmode = 0, optimize = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "-l") && i + 1 < argc) list = argv[++i];
        else if (!strcmp(argv[i], "-I") && i + 1 < argc) incdir = argv[++i];
        else if (!strcmp(argv[i], "-c")) objmode = 1;
        else if (!strcmp(argv[i], "-O")) optimize = 1;
        else if (argv[i][0] == '-') { usage(argv[0]); return 1; }
        else input = argv[i];
    }
    if (!input) { usage(argv[0]); return 1; }

    if (!out) {
        snprintf(outbuf, sizeof outbuf, "%s", input);
        char *dot = strrchr(outbuf, '.');
        if (dot && !strchr(dot, '/')) *dot = 0;
        snprintf(outbuf + strlen(outbuf), sizeof outbuf - strlen(outbuf),
                 objmode ? ".o68" : ".bin");
        out = outbuf;
    }

    Asm a;
    asm_init(&a);
    a.incdir = incdir;
    a.object_mode = objmode;
    a.optimize = optimize;
    if (list) {
        a.listing = fopen(list, "w");
        if (!a.listing) { perror(list); return 1; }
    }

    if (asm_file(&a, input) != 0) {
        fprintf(stderr, "asm68k: %d error(s), no output written\n", a.errors);
        asm_free(&a);
        return 1;
    }

    FILE *f = fopen(out, "wb");
    if (!f) { perror(out); asm_free(&a); return 1; }
    int wrc = objmode ? asm_write_obj(&a, f) : asm_write_bin(&a, f);
    if (wrc != 0) { perror(out); fclose(f); asm_free(&a); return 1; }
    fclose(f);

    if (objmode)
        fprintf(stderr, "asm68k: %s -> %s (object: %u text + %u data + %u bss bytes, "
                "%u symbols, %d relocs)\n",
                input, out, a.sec_img[0].size, a.sec_img[1].size, a.sec_pc[2],
                a.prev.count, a.nrelocs);
    else
        fprintf(stderr, "asm68k: %s -> %s (%u bytes at $%06X, %u symbols)\n",
                input, out, a.img.size, a.img.base, a.prev.count);

    if (a.listing) fclose(a.listing);
    asm_free(&a);
    return 0;
}
