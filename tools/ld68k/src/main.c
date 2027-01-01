/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* ld68k — linker for .o68 object files (see ../asm68k/include/o68.h)
 *
 * usage: ld68k [-o out] [--prg] [-T addr] [-D addr] [-B addr] file.o68 ...
 *
 *   -o FILE   output file (default: a.out.bin, or a.out.prg with --prg)
 *   --prg     emit a TOS .PRG executable instead of a flat binary
 *   -T ADDR   text base (default $0)
 *   -D ADDR   data base (default: after text, even-aligned)
 *   -B ADDR   bss base  (default: after data, even-aligned)
 */
#include "o68.h"
#include "asm68k.h" /* for Image helpers (image.c is compiled in) */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char    *name;
    uint32_t value;
    uint8_t  section;
    uint8_t  flags;
    int      defined;
    int      module;      /* owning module index */
} LSym;

typedef struct {
    uint32_t offset;
    uint8_t  section;
    uint8_t  type;
    uint16_t symidx;
    uint32_t addend;
} LRel;

typedef struct {
    char    *path;
    uint8_t *data;
    size_t   size;
    uint32_t sec_dataoff[3];
    uint32_t sec_size[3];
    LSym    *syms;
    uint32_t nsyms;
    LRel    *rels;
    uint32_t nrels;
    /* link-time */
    uint32_t base[3];     /* assigned section base */
} Obj;

static int errors = 0;

static void err(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "ld68k: error: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    errors++;
}

static uint16_t r16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t r32(const uint8_t *p) {
    return ((uint32_t)r16(p) << 16) | r16(p + 2);
}
static void w16(FILE *f, uint16_t v) { fputc((v >> 8) & 0xFF, f); fputc(v & 0xFF, f); }
static void w32(FILE *f, uint32_t v) { w16(f, (uint16_t)(v >> 16)); w16(f, (uint16_t)v); }

static uint8_t *read_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { err("cannot open '%s'", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(sz ? sz : 1);
    if (sz && fread(buf, 1, sz, f) != (size_t)sz) {
        err("cannot read '%s'", path);
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

static int load_obj(Obj *o, const char *path) {
    memset(o, 0, sizeof *o);
    o->path = (char *)path;
    o->data = read_file(path, &o->size);
    if (!o->data) return -1;
    if (o->size < O68_HEADER_SIZE ||
        o->data[0] != O68_MAGIC0 || o->data[1] != O68_MAGIC1 ||
        o->data[2] != O68_MAGIC2 || o->data[3] != O68_MAGIC3) {
        err("'%s': not an O68 object", path);
        return -1;
    }
    uint16_t version = r16(o->data + 4);
    uint16_t nsec = r16(o->data + 6);
    uint32_t nsyms = r32(o->data + 8);
    uint32_t nrels = r32(o->data + 12);
    if (version != O68_VERSION || nsec != 3) {
        err("'%s': bad version/sections", path);
        return -1;
    }
    if ((size_t)O68_HEADER_SIZE + nsec * O68_SECENTRY_SIZE > o->size) {
        err("'%s': truncated section table", path);
        return -1;
    }
    const uint8_t *st = o->data + O68_HEADER_SIZE;
    for (int i = 0; i < 3; i++) {
        o->sec_dataoff[i] = r32(st + i * O68_SECENTRY_SIZE + 4);
        o->sec_size[i] = r32(st + i * O68_SECENTRY_SIZE + 8);
    }
    size_t syms_off = O68_HEADER_SIZE + 3 * O68_SECENTRY_SIZE;
    for (int i = 0; i < 2; i++)
        syms_off += (i == 0 ? o->sec_size[0] : o->sec_size[1]);
    size_t rels_off = syms_off + (size_t)nsyms * O68_SYMENTRY_SIZE;
    size_t strs_off = rels_off + (size_t)nrels * O68_RELENTRY_SIZE;
    if (strs_off > o->size) {
        err("'%s': truncated file", path);
        return -1;
    }
    const uint8_t *strtab = o->data + strs_off;
    size_t strtab_size = o->size - strs_off;

    o->syms = calloc(nsyms ? nsyms : 1, sizeof(LSym));
    o->nsyms = nsyms;
    const uint8_t *sp = o->data + syms_off;
    for (uint32_t i = 0; i < nsyms; i++) {
        const uint8_t *e = sp + i * O68_SYMENTRY_SIZE;
        uint32_t noff = r32(e);
        LSym *s = &o->syms[i];
        s->name = (char *)(strtab + noff); /* NUL-terminated inside file */
        (void)strtab_size;
        s->value = r32(e + 4);
        s->section = e[8];
        s->flags = e[9];
        s->defined = (s->section != O68_SEC_IMPORT);
    }
    o->rels = calloc(nrels ? nrels : 1, sizeof(LRel));
    o->nrels = nrels;
    const uint8_t *rp = o->data + rels_off;
    for (uint32_t i = 0; i < nrels; i++) {
        const uint8_t *e = rp + i * O68_RELENTRY_SIZE;
        o->rels[i].offset = r32(e);
        o->rels[i].section = e[4];
        o->rels[i].type = e[5];
        o->rels[i].symidx = r16(e + 6);
        o->rels[i].addend = r32(e + 8);
    }
    return 0;
}

/* global symbol pool: name -> (module, sym index) for xdef'd defined syms */
typedef struct {
    const char *name;
    int module;
    uint32_t symidx;
} Global;

static Global *globals;
static int nglobals, capglobals;

static void add_global(const char *name, int module, uint32_t symidx) {
    for (int i = 0; i < nglobals; i++)
        if (!strcmp(globals[i].name, name)) {
            err("duplicate global symbol '%s'", name);
            return;
        }
    if (nglobals >= capglobals) {
        capglobals = capglobals ? capglobals * 2 : 64;
        globals = realloc(globals, capglobals * sizeof(Global));
    }
    globals[nglobals].name = name;
    globals[nglobals].module = module;
    globals[nglobals].symidx = symidx;
    nglobals++;
}

static Global *find_global(const char *name) {
    for (int i = 0; i < nglobals; i++)
        if (!strcmp(globals[i].name, name)) return &globals[i];
    return NULL;
}

int main(int argc, char **argv) {
    const char *out = NULL;
    int prg = 0;
    uint32_t t_base = 0, d_base = 0, b_base = 0;
    int have_t = 0, have_d = 0, have_b = 0;
    const char **inputs = malloc(sizeof(char *) * argc);
    int ninputs = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--prg")) prg = 1;
        else if (!strcmp(argv[i], "-T") && i + 1 < argc) { t_base = strtoul(argv[++i], NULL, 0); have_t = 1; }
        else if (!strcmp(argv[i], "-D") && i + 1 < argc) { d_base = strtoul(argv[++i], NULL, 0); have_d = 1; }
        else if (!strcmp(argv[i], "-B") && i + 1 < argc) { b_base = strtoul(argv[++i], NULL, 0); have_b = 1; }
        else if (argv[i][0] == '-') {
            fprintf(stderr, "ld68k: unknown option '%s'\n", argv[i]);
            return 1;
        } else inputs[ninputs++] = argv[i];
    }
    if (!ninputs) {
        fprintf(stderr, "usage: ld68k [-o out] [--prg] [-T addr] [-D addr] [-B addr] file.o68 ...\n");
        return 1;
    }
    if (!out) out = prg ? "a.out.prg" : "a.out.bin";

    Obj *objs = calloc(ninputs, sizeof(Obj));
    for (int i = 0; i < ninputs; i++)
        if (load_obj(&objs[i], inputs[i]) != 0) return 1;

    /* placement: text run at t_base (default $0), then data run (at d_base
       if given, else after text), then bss run; each run even-aligned */
    uint32_t tcur = have_t ? t_base : 0;
    for (int i = 0; i < ninputs; i++) {
        objs[i].base[O68_SEC_TEXT] = tcur;
        tcur += objs[i].sec_size[O68_SEC_TEXT];
        if (tcur & 1) tcur++;
    }
    uint32_t dcur = have_d ? d_base : tcur;
    for (int i = 0; i < ninputs; i++) {
        objs[i].base[O68_SEC_DATA] = dcur;
        dcur += objs[i].sec_size[O68_SEC_DATA];
        if (dcur & 1) dcur++;
    }
    uint32_t bcur = have_b ? b_base : dcur;
    for (int i = 0; i < ninputs; i++) {
        objs[i].base[O68_SEC_BSS] = bcur;
        bcur += objs[i].sec_size[O68_SEC_BSS];
        if (bcur & 1) bcur++;
    }

    /* collect globals */
    for (int i = 0; i < ninputs; i++)
        for (uint32_t k = 0; k < objs[i].nsyms; k++) {
            LSym *s = &objs[i].syms[k];
            s->module = i;
            if (s->defined && (s->flags & O68_SYM_GLOBAL))
                add_global(s->name, i, k);
        }

    /* resolve a symbol reference inside module m to a final address */
    uint32_t total_text = 0, total_data = 0, total_bss = 0;
    for (int i = 0; i < ninputs; i++) {
        total_text += objs[i].sec_size[O68_SEC_TEXT];
        total_data += objs[i].sec_size[O68_SEC_DATA];
        total_bss += objs[i].sec_size[O68_SEC_BSS];
    }

    /* image spanning [text_base, end of data) */
    uint32_t img_base = objs[0].base[O68_SEC_TEXT];
    uint32_t img_end = 0;
    for (int i = 0; i < ninputs; i++) {
        uint32_t e = objs[i].base[O68_SEC_DATA] + objs[i].sec_size[O68_SEC_DATA];
        if (e > img_end) img_end = e;
    }
    Image img;
    image_init(&img);
    if (img_end > img_base) {
        image_put8(&img, img_base, 0);
        image_put8(&img, img_end - 1, 0);
    }

    /* copy section data into the image */
    for (int i = 0; i < ninputs; i++) {
        for (int sec = 0; sec < 2; sec++) {
            uint32_t sz = objs[i].sec_size[sec];
            if (!sz) continue;
            uint32_t dst = objs[i].base[sec];
            const uint8_t *src = objs[i].data + objs[i].sec_dataoff[sec];
            for (uint32_t k = 0; k < sz; k++) image_put8(&img, dst + k, src[k]);
        }
    }

    /* resolve + apply relocations */
    for (int m = 0; m < ninputs; m++) {
        Obj *o = &objs[m];
        for (uint32_t r = 0; r < o->nrels; r++) {
            LRel *rel = &o->rels[r];
            if (rel->symidx >= o->nsyms) { err("bad reloc sym index in '%s'", o->path); continue; }
            LSym *s = &o->syms[rel->symidx];
            uint32_t symval;
            if (s->defined) {
                symval = o->base[s->section] + s->value;
            } else {
                Global *g = find_global(s->name);
                if (!g) { err("undefined symbol '%s' (referenced from '%s')", s->name, o->path); continue; }
                LSym *gs = &objs[g->module].syms[g->symidx];
                symval = objs[g->module].base[gs->section] + gs->value;
            }
            uint32_t S = symval + rel->addend;
            uint32_t field = o->base[rel->section] + rel->offset;
            switch (rel->type) {
            case R_ABS32:
                image_put32(&img, field, S);
                break;
            case R_ABS16: {
                image_put16(&img, field, (uint16_t)S);
                if (S > 0xFFFF && S < 0xFFFF8000u)
                    err("ABS16 relocation out of range: '%s'+%u = $%X", s->name, rel->addend, S);
                break;
            }
            case R_PCREL16: {
                int64_t d = (int64_t)S - (int64_t)field;
                if (d < -32768 || d > 32767)
                    err("PCREL16 out of range at $%X: %lld", field, (long long)d);
                image_put16(&img, field, (uint16_t)d);
                break;
            }
            case R_PCREL8: {
                int64_t d = (int64_t)S - (int64_t)field;
                if (d < -128 || d > 127)
                    err("PCREL8 out of range at $%X: %lld", field, (long long)d);
                image_put8(&img, field, (uint8_t)d);
                break;
            }
            default:
                err("bad reloc type %d", rel->type);
                break;
            }
        }
    }
    if (errors) return 1;

    /* write output */
    FILE *f = fopen(out, "wb");
    if (!f) { perror(out); return 1; }
    if (prg) {
        /* TOS .PRG: header + text + data + relocation chain */
        uint32_t text_base = objs[0].base[O68_SEC_TEXT];
        w16(f, 0x601A);
        w32(f, total_text);
        w32(f, total_data);
        w32(f, total_bss);
        w32(f, 0);          /* symbol table size: none */
        w32(f, 0);          /* reserved */
        /* collect ABS32 reloc fields (image offsets relative to text base) */
        uint32_t *chain = malloc(sizeof(uint32_t) * 64);
        int nchain = 0, capchain = 64;
        for (int m = 0; m < ninputs; m++)
            for (uint32_t r = 0; r < objs[m].nrels; r++)
                if (objs[m].rels[r].type == R_ABS32) {
                    if (nchain >= capchain) {
                        capchain *= 2;
                        chain = realloc(chain, capchain * sizeof(uint32_t));
                    }
                    chain[nchain++] = objs[m].base[objs[m].rels[r].section] +
                                      objs[m].rels[r].offset - text_base;
                }
        /* sort ascending */
        for (int i = 0; i < nchain; i++)
            for (int j = i + 1; j < nchain; j++)
                if (chain[j] < chain[i]) { uint32_t t = chain[i]; chain[i] = chain[j]; chain[j] = t; }
        /* write chain into the image fields, then emit first offset */
        for (int i = 0; i < nchain; i++)
            image_put32(&img, text_base + chain[i], i + 1 < nchain ? chain[i + 1] : 0);
        w16(f, nchain ? 0x0001 : 0x0000); /* flags at offset 22: relocation table present */
        w32(f, 0);                        /* offset 24: reserved longword */
        /* text + data */
        for (uint32_t a = text_base; a < text_base + total_text + total_data; a++)
            fputc(img.size && a >= img.base && a < img.base + img.size ? img.data[a - img.base] : 0, f);
        if (nchain) w32(f, chain[0]);
        free(chain);
        fprintf(stderr, "ld68k: %d object(s) -> %s (PRG: text=%u data=%u bss=%u, %d relocs)\n",
                ninputs, out, total_text, total_data, total_bss, nchain);
    } else {
        if (img.size && fwrite(img.data, 1, img.size, f) != img.size) {
            perror(out);
            fclose(f);
            return 1;
        }
        fprintf(stderr, "ld68k: %d object(s) -> %s (flat: %u bytes at $%06X, "
                "text=%u data=%u bss=%u)\n",
                ninputs, out, img.size, img.base, total_text, total_data, total_bss);
    }
    fclose(f);
    return 0;
}
