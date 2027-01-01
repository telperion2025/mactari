/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* ikbd.h — keyboard/mouse/joystick via 6850 ACIA + IKBD protocol */
#ifndef IKBD_H
#define IKBD_H
#include <stdint.h>

#define IKBD_BUF 64

typedef struct Ikbd {
    /* ACIA 6850 at 0xFFFC00 */
    uint8_t ctrl, status;
    uint8_t rx_buf[IKBD_BUF]; int rx_n;
    uint8_t tx_buf[IKBD_BUF]; int tx_n;
    int irq;
    /* IKBD controller state */
    int mouse_x, mouse_y;
    int mouse_buttons;
    int joy[2];       /* joystick 0/1: bit0 up,1 down,2 left,3 right, bit7 fire? use bits */
    int joy_buttons[2];
    int abs_mode;
    int abs_x, abs_y, abs_max_x, abs_max_y;
    int clock[6];     /* time of day */
    uint8_t pending[32]; int pending_n; /* bytes to deliver to ACIA rx */
    /* host input injection */
    uint8_t host_keys[128]; int host_keys_n;
} Ikbd;

struct Machine;
void ikbd_reset(struct Machine *m);
void ikbd_write(struct Machine *m, uint32_t a, uint8_t v);
uint8_t ikbd_read(struct Machine *m, uint32_t a);
void ikbd_tick(struct Machine *m);
void ikbd_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */
void ikbd_key(struct Machine *m, uint8_t scancode, int pressed);
void ikbd_mouse_move(struct Machine *m, int dx, int dy);
void ikbd_mouse_button(struct Machine *m, int button, int pressed);
void ikbd_joystick(struct Machine *m, int joy, int mask, int buttons);

#endif
