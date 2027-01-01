/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* image.c — flat binary image with absolute-address writes and gap filling */
#include "asm68k.h"
#include <stdlib.h>
#include <string.h>

void image_init(Image *im) {
    memset(im, 0, sizeof *im);
}

void image_free(Image *im) {
    free(im->data);
    memset(im, 0, sizeof *im);
}

/* ensure [addr, addr+n) is inside the image, zero-filling any gap */
static void image_reserve(Image *im, uint32_t addr, uint32_t n) {
    if (im->size == 0) {
        im->base = addr;
    } else if (addr < im->base) {
        /* rare: org moved backwards below the image base — prepend */
        uint32_t shift = im->base - addr;
        uint32_t need = im->size + shift;
        if (need > im->cap) {
            uint32_t cap = im->cap ? im->cap : 256;
            while (cap < need) cap *= 2;
            im->data = realloc(im->data, cap);
            im->cap = cap;
        }
        memmove(im->data + shift, im->data, im->size);
        memset(im->data, 0, shift);
        im->base = addr;
        im->size = need;
        return;
    }
    uint32_t off = addr - im->base;
    uint32_t need = off + n;
    if (need > im->cap) {
        uint32_t cap = im->cap ? im->cap : 256;
        while (cap < need) cap *= 2;
        im->data = realloc(im->data, cap);
        im->cap = cap;
    }
    if (need > im->size) {
        memset(im->data + im->size, 0, need - im->size);
        im->size = need;
    }
}

void image_put8(Image *im, uint32_t addr, uint8_t v) {
    image_reserve(im, addr, 1);
    im->data[addr - im->base] = v;
}

void image_put16(Image *im, uint32_t addr, uint16_t v) {
    image_reserve(im, addr, 2);
    uint32_t o = addr - im->base;
    im->data[o]     = (uint8_t)(v >> 8);
    im->data[o + 1] = (uint8_t)(v & 0xFF);
}

void image_put32(Image *im, uint32_t addr, uint32_t v) {
    image_put16(im, addr, (uint16_t)(v >> 16));
    image_put16(im, addr + 2, (uint16_t)(v & 0xFFFF));
}
