/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* ikbd.c — 6850 ACIA + IKBD keyboard/mouse/joystick protocol */
#include "machine.h"
#include <string.h>

void ikbd_reset(Machine *m) {
    Ikbd *k = &m->ikbd;
    memset(k, 0, sizeof *k);
    k->ctrl = 0x16; /* typical: 8N1, /16, rx irq enabled? start disabled */
    k->status = 0x02; /* TDRE */
    k->abs_max_x = 319; k->abs_max_y = 199;
}

static void ikbd_push_rx(Machine *m, uint8_t b) {
    Ikbd *k = &m->ikbd;
    if (k->rx_n < IKBD_BUF) k->rx_buf[k->rx_n++] = b;
    k->status |= 0x01; /* RDRF */
    if (k->ctrl & 0x80) { /* rx interrupt enable */
        k->irq = 1;
        mfp_set_gpip(m, 4, 1);
    }
}

static void ikbd_report_mouse(Machine *m) {
    Ikbd *k = &m->ikbd;
    if (k->abs_mode) {
        ikbd_push_rx(m, 0xF6 + 2); /* not standard; absolute handled separately */
    }
    /* relative mouse packet: 0xF8 | buttons, dx, dy */
    uint8_t h = 0xF8;
    if (k->mouse_buttons & 1) h |= 0x02; /* left */
    if (k->mouse_buttons & 2) h |= 0x01; /* right */
    ikbd_push_rx(m, h);
    ikbd_push_rx(m, (uint8_t)k->mouse_x);
    ikbd_push_rx(m, (uint8_t)k->mouse_y);
    k->mouse_x = 0; k->mouse_y = 0;
}

static void ikbd_report_joy(Machine *m) {
    Ikbd *k = &m->ikbd;
    ikbd_push_rx(m, 0xFC + 0); /* joystick 0 report */
    ikbd_push_rx(m, (uint8_t)(k->joy[0] | (k->joy_buttons[0] ? 0x80 : 0)));
    ikbd_push_rx(m, 0xFC + 1);
    ikbd_push_rx(m, (uint8_t)(k->joy[1] | (k->joy_buttons[1] ? 0x80 : 0)));
}

static void ikbd_command(Machine *m, uint8_t b) {
    Ikbd *k = &m->ikbd;
    /* state machine simplified: single-byte commands mostly */
    switch (b) {
        case 0x07: k->abs_mode = 0; ikbd_report_joy(m); break; /* joystick event reporting */
        case 0x08: k->abs_mode = 0; break; /* relative mouse */
        case 0x09: k->abs_mode = 0; ikbd_report_mouse(m); break;
        case 0x0A: break; /* disable mouse */
        case 0x12: k->abs_mode = 1; break; /* absolute mouse */
        case 0x14: ikbd_report_joy(m); break; /* joystick interrogation */
        case 0x16: /* joystick interrogation */
            ikbd_push_rx(m, 0xF6);
            for (int i = 0; i < 8; i++) ikbd_push_rx(m, 0);
            ikbd_report_joy(m);
            break;
        case 0x1A: /* disable joysticks */ break;
        case 0x1C: /* time-of-day clock interrogation */
            ikbd_push_rx(m, 0xF6 + 0); /* placeholder */
            break;
        default: break;
    }
}

/* process bytes written by CPU to ACIA data register (commands to IKBD) */
static void ikbd_host_write(Machine *m, uint8_t b) {
    ikbd_command(m, b);
}

void ikbd_write(Machine *m, uint32_t a, uint8_t v) {
    Ikbd *k = &m->ikbd;
    if (a == 0xFFFC00) { k->ctrl = v; if ((v & 3) == 3) ikbd_reset(m); return; }
    if (a == 0xFFFC02) { ikbd_host_write(m, v); return; }
    if (a == 0xFFFC04) { return; } /* MIDI out: ignore */
    if (a == 0xFFFC06) { return; }
}

uint8_t ikbd_read(Machine *m, uint32_t a) {
    Ikbd *k = &m->ikbd;
    if (a == 0xFFFC00) return k->status; /* 6850: reads return STATUS */
    if (a == 0xFFFC02) {
        uint8_t b = 0xFF;
        if (k->rx_n > 0) {
            b = k->rx_buf[0];
            memmove(k->rx_buf, k->rx_buf + 1, --k->rx_n);
            if (k->rx_n == 0) { k->status &= ~0x01; k->irq = 0; mfp_set_gpip(m, 4, 0); }
        }
        return b;
    }
    if (a == 0xFFFC04) return 0xFF;
    if (a == 0xFFFC06) return 0x02;
    return 0xFF;
}

void ikbd_advance(Machine *m, uint64_t cpu_cycles) {
    (void)cpu_cycles;
    ikbd_tick(m);
}

void ikbd_tick(Machine *m) {
    Ikbd *k = &m->ikbd;
    /* deliver pending host key events */
    while (k->host_keys_n > 0) {
        uint8_t sc = k->host_keys[0];
        memmove(k->host_keys, k->host_keys + 1, --k->host_keys_n);
        if (sc & 0x80) ikbd_push_rx(m, sc); /* break */
        else ikbd_push_rx(m, sc);            /* make */
    }
}

/* ---- host input injection ---- */
void ikbd_key(Machine *m, uint8_t scancode, int pressed) {
    Ikbd *k = &m->ikbd;
    uint8_t b = pressed ? scancode : (scancode | 0x80);
    if (k->host_keys_n < 128) k->host_keys[k->host_keys_n++] = b;
}

void ikbd_mouse_move(Machine *m, int dx, int dy) {
    Ikbd *k = &m->ikbd;
    k->mouse_x += dx; k->mouse_y += dy;
    if (!k->abs_mode) ikbd_report_mouse(m);
}

void ikbd_mouse_button(Machine *m, int button, int pressed) {
    Ikbd *k = &m->ikbd;
    if (pressed) k->mouse_buttons |= (1 << button); else k->mouse_buttons &= ~(1 << button);
    if (!k->abs_mode) ikbd_report_mouse(m);
}

void ikbd_joystick(Machine *m, int joy, int mask, int buttons) {
    Ikbd *k = &m->ikbd;
    if (joy >= 0 && joy < 2) { k->joy[joy] = mask; k->joy_buttons[joy] = buttons; }
}
