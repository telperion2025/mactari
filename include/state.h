/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* state.h — full machine save states (snapshot / restore / hash).
 *
 * Format: little-endian, versioned, field-by-field (no raw struct dumps,
 * no padding) so the C and Pascal implementations produce byte-identical
 * files for identical machine states.
 *
 * Field encoding rules (mirrored exactly in pascal/src/st_state.pas):
 *   - header: 4 bytes magic "STST", u32 version
 *   - scalar integer fields (int/uint8_t/uint16_t/uint32_t): u32 LE
 *   - 64-bit fields (uint64_t/long): u64 LE
 *   - u8 arrays: raw bytes; u16/i16 arrays: per-element u16 LE
 *   - host hooks (frame_done/audio_samples/log/trace) and CPU back-pointers
 *     (cpu.m, cpu.iack) are NOT part of the state; they are re-linked on load
 *   - FDC/ACSI images are saved as file name + current file position and
 *     re-opened on load; if the file cannot be re-opened the drive is
 *     marked not present
 *   - v2 appends a USART (RS-232) tail after the event queue: rsr, tsr,
 *     rx_data, rx_full, tx_pending, tx_data (u32 each) + tx_timer (u64
 *     double bits).
 *   - v3 appends the baud-accurate USART clocking state: tx_bitmode,
 *     tx_bits, tx_bits_needed, usart_div, rx_pend, rx_bits,
 *     rx_bits_needed, rx_pend_data (u32 each).
 *   - Readers accept v1/v2/v3 (missing tails get power-on defaults);
 *     older readers reject newer files.
 *   - RS-232 host bridge fields (serial_tx/serial_rx_file/...) are host
 *     state, NOT serialized; they survive a load in the target machine.
 */
#ifndef STATE_H
#define STATE_H

#include "machine.h"
#include <stddef.h>
#include <stdint.h>

#define STATE_VERSION 3

/* exact serialized size in bytes */
size_t   machine_state_size(Machine *m);
/* serialize into buf; returns 0 on success, -1 if cap < machine_state_size */
int      machine_state_write(Machine *m, uint8_t *buf, size_t cap);
/* parse a serialized state; returns 0 on success, -1 on malformed input */
int      machine_state_read(Machine *m, const uint8_t *buf, size_t len);
/* file wrappers */
int      machine_save_state(Machine *m, const char *path);
int      machine_load_state(Machine *m, const char *path);
/* FNV-1a 64 over the serialized bytes — stable across C/Pascal */
uint64_t machine_state_hash(Machine *m);
/* FNV-1a 64 over the RGBA framebuffer — for golden frame tests */
uint64_t machine_fb_hash(Machine *m);

#endif
