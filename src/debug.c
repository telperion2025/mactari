/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* debug.c — debugger support: cycle-stamped event log, address/exception
 * breakpoints, a host-side symbol table, and the scriptable headless
 * frontend (dbg_repl).  None of this state is part of save states
 * (see include/state.h). */
#include "machine.h"
#include "disasm.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void dbg_log(Machine *m, int type, int32_t data) {
    int i;
    if (!m->dbg_log_enabled) return;
    i = m->dbg_log_head;
    m->dbg_log_cycle[i] = m->cycles;
    m->dbg_log_type[i] = (uint16_t)type;
    m->dbg_log_data[i] = data;
    m->dbg_log_head = (i + 1) % DBG_LOG_N;
    if (m->dbg_log_count < DBG_LOG_N) m->dbg_log_count++;
}

int dbg_add_breakpoint(Machine *m, uint32_t addr) {
    int i;
    addr &= 0xFFFFFF;
    for (i = 0; i < m->dbg_bp_count; i++)
        if (m->dbg_bp[i] == addr) return -1; /* duplicate */
    if (m->dbg_bp_count >= DBG_MAX_BP) return -1;
    m->dbg_bp[m->dbg_bp_count++] = addr;
    return 0;
}

void dbg_clear_breakpoints(Machine *m) {
    m->dbg_bp_count = 0;
    m->dbg_break_exception = 0;
}

int dbg_is_breakpoint(const Machine *m, uint32_t addr) {
    int i;
    addr &= 0xFFFFFF;
    for (i = 0; i < m->dbg_bp_count; i++)
        if (m->dbg_bp[i] == addr) return 1;
    return 0;
}

/* ---- symbol table (host-side display state) ---- */
#define DBG_MAX_SYM 4096
typedef struct { uint32_t addr; char name[64]; } SymEnt;
static SymEnt sym_tab[DBG_MAX_SYM];
static int sym_count;

static int sym_cmp(const void *a, const void *b) {
    uint32_t aa = ((const SymEnt *)a)->addr;
    uint32_t bb = ((const SymEnt *)b)->addr;
    return (aa > bb) - (aa < bb);
}

int dbg_sym_load(Machine *m, const char *path) {
    FILE *f = fopen(path, "r");
    char line[256], name[64];
    unsigned long addr;
    (void)m;
    if (!f) return -1;
    sym_count = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx %63s", &addr, name) == 2 && sym_count < DBG_MAX_SYM) {
            sym_tab[sym_count].addr = (uint32_t)(addr & 0xFFFFFF);
            snprintf(sym_tab[sym_count].name, sizeof sym_tab[sym_count].name,
                     "%s", name);
            sym_count++;
        }
    }
    fclose(f);
    qsort(sym_tab, sym_count, sizeof sym_tab[0], sym_cmp);
    return sym_count;
}

const char *dbg_sym_nearest(Machine *m, uint32_t addr, uint32_t *offset) {
    int i, best = -1;
    (void)m;
    addr &= 0xFFFFFF;
    for (i = 0; i < sym_count; i++) {
        if (sym_tab[i].addr <= addr) best = i;
        else break;
    }
    if (best < 0) return NULL;
    *offset = addr - sym_tab[best].addr;
    return sym_tab[best].name;
}

/* ---- headless frontend: line-based REPL on stdin (scriptable) ---- */

static uint32_t dbg_parse_num(const char *s) {
    if (s[0] == '$') return (uint32_t)strtoul(s + 1, NULL, 16);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return (uint32_t)strtoul(s + 2, NULL, 16);
    return (uint32_t)strtoul(s, NULL, 0);
}

/* parse an address argument: numeric ($hex, 0xhex, decimal) or a symbol
 * name from the loaded symbol table; returns 0 on success */
static int dbg_arg_addr(const char *s, uint32_t *out) {
    int i;
    if (s[0] == '$' || (s[0] >= '0' && s[0] <= '9')) {
        *out = dbg_parse_num(s);
        return 0;
    }
    for (i = 0; i < sym_count; i++) {
        if (!strcmp(sym_tab[i].name, s)) {
            *out = sym_tab[i].addr;
            return 0;
        }
    }
    return -1;
}

static void dbg_print_pc_sym(Machine *m, uint32_t pc) {
    uint32_t off;
    const char *name = dbg_sym_nearest(m, pc, &off);
    if (name) {
        if (off) printf(" <%s+$%X>", name, off);
        else printf(" <%s>", name);
    }
}

static void dbg_cmd_registers(Machine *m) {
    char text[128];
    int i;
    for (i = 0; i < 8; i++)
        printf("d%d=%08X a%d=%08X%s", i, m->cpu.d[i], i, m->cpu.a[i],
               i == 7 ? "\n" : "  ");
    printf("usp=%08X ssp=%08X pc=%06X sr=%04X ipl=%d cycles=%llu\n",
           m->cpu.usp, m->cpu.ssp, m->cpu.pc, m->cpu.sr, m->cpu.ipl,
           (unsigned long long)m->cycles);
    if (disasm_one(m, m->cpu.pc, text, sizeof text) > 0) {
        printf("  %06X: %s", m->cpu.pc, text);
        dbg_print_pc_sym(m, m->cpu.pc);
        printf("\n");
    }
}

static void dbg_cmd_memory(Machine *m, uint32_t addr, int len) {
    int i, j;
    for (i = 0; i < len; i += 16) {
        printf("%06X:", (addr + i) & 0xFFFFFF);
        for (j = 0; j < 16 && i + j < len; j++)
            printf(" %02X", bus_read8(m, addr + i + j));
        printf("  ");
        for (j = 0; j < 16 && i + j < len; j++) {
            uint8_t b = bus_read8(m, addr + i + j);
            putchar(b >= 32 && b < 127 ? b : '.');
        }
        printf("\n");
    }
}

static void dbg_cmd_disasm(Machine *m, uint32_t addr, int n) {
    char text[128];
    int i;
    uint32_t pc = addr;
    for (i = 0; i < n; i++) {
        int len = disasm_one(m, pc, text, sizeof text);
        if (len <= 0) break;
        printf("%06X: %-28s", pc, text);
        dbg_print_pc_sym(m, pc);
        printf("\n");
        pc += len;
    }
}

static void dbg_cmd_viewer(Machine *m) {
    Mfp *f = &m->mfp;
    Shifter *s = &m->shifter;
    int i;
    printf("MFP: GPIP=%02X DDR=%02X IERA=%02X IERB=%02X IPRA=%02X IPRB=%02X\n",
           mfp_read(m, MFP_BASE + MFP_GPIPDDR), mfp_read(m, MFP_BASE + MFP_DDR),
           f->reg[MFP_IERA], f->reg[MFP_IERB], f->reg[MFP_IPRA], f->reg[MFP_IPRB]);
    printf("     ISRA=%02X ISRB=%02X IMRA=%02X IMRB=%02X VR=%02X irq_line=%d\n",
           f->reg[MFP_ISRA], f->reg[MFP_ISRB], f->reg[MFP_IMRA], f->reg[MFP_IMRB],
           f->reg[MFP_VR], f->irq_line);
    printf("     TACR=%02X TBCR=%02X TCDCR=%02X TADR=%02X TBDR=%02X TCDR=%02X TDDR=%02X\n",
           f->reg[MFP_TACR], f->reg[MFP_TBCR], f->reg[MFP_TCDCR],
           mfp_read(m, MFP_BASE + MFP_TADR), mfp_read(m, MFP_BASE + MFP_TBDR),
           mfp_read(m, MFP_BASE + MFP_TCDR), mfp_read(m, MFP_BASE + MFP_TDDR));
    printf("     tcount: A=%d B=%d C=%d D=%d  psc: %d %d %d %d\n",
           f->tcount[0], f->tcount[1], f->tcount[2], f->tcount[3],
           f->psc[0], f->psc[1], f->psc[2], f->psc[3]);
    printf("     USART: UCR=%02X RSR=%02X TSR=%02X rx_full=%d tx_pending=%d loopback=%d\n",
           f->reg[MFP_UCR], f->rsr, f->tsr, f->rx_full, f->tx_pending,
           m->serial_loopback);
    printf("Shifter: res=%d base=%06X line=%d cic=%d frame=%d vbl_pending=%d mono=%d\n",
           s->resolution, s->base, s->line, s->cycle_in_line, s->frame,
           s->vbl_pending, s->mono);
    printf("Palette:");
    for (i = 0; i < 16; i++) printf(" %03X", s->palette[i] & 0xFFF);
    printf("\n");
}

static const char *dbg_ev_name(int type) {
    switch (type) {
    case DBG_EV_VBL: return "VBL";
    case DBG_EV_HBL: return "HBL";
    case DBG_EV_MFP_TIMER: return "MFP";
    case DBG_EV_FDC_CMD: return "FDC";
    case DBG_EV_EXCEPTION: return "EXC";
    case DBG_EV_BUS_ERROR: return "BERR";
    case DBG_EV_BREAKPOINT: return "BP";
    case DBG_EV_IKBD_IRQ: return "IKBD";
    case DBG_EV_FDC_INDEX: return "IDX";
    }
    return "?";
}

static void dbg_cmd_log(Machine *m) {
    int i, idx;
    int start = (m->dbg_log_head - m->dbg_log_count + DBG_LOG_N) % DBG_LOG_N;
    for (i = 0; i < m->dbg_log_count; i++) {
        idx = (start + i) % DBG_LOG_N;
        printf("%10llu %-5s %08X\n",
               (unsigned long long)m->dbg_log_cycle[idx],
               dbg_ev_name(m->dbg_log_type[idx]), (uint32_t)m->dbg_log_data[idx]);
    }
    if (!m->dbg_log_count) printf("(event log empty — enabled=%d)\n", m->dbg_log_enabled);
}

static void dbg_help(void) {
    printf("commands:\n"
           "  s [n]              step n instructions (default 1)\n"
           "  c                  continue until breakpoint/exception\n"
           "  b <addr>           add address breakpoint ($hex, 0xhex or dec)\n"
           "  b exc              toggle break-on-exception\n"
           "  bc                 clear all breakpoints\n"
           "  r                  registers + current instruction\n"
           "  m <addr> [len]     memory dump (default 64 bytes)\n"
           "  d [addr] [n]       disassemble n instructions (default 8, at pc)\n"
           "  v                  MFP + shifter register viewer\n"
           "  l                  cycle-stamped event log\n"
           "  sym <file>         load symbols (asm68k --sym output)\n"
           "  state save <file>  save snapshot\n"
           "  state load <file>  restore snapshot (rewind)\n"
           "  disk               show floppy A/B + hd status\n"
           "  disk <a|b> <file>  insert floppy image at runtime\n"
           "  eject <a|b>        eject floppy at runtime\n"
           "  serial             show USART (RS-232) status\n"
           "  serial send <hex>  inject host->ST bytes (e.g. serial send 41 42 0D)\n"
           "  q                  quit\n");
}

void dbg_repl(Machine *m) {
    char line[256];
    m->dbg_log_enabled = 1;
    printf("debugger ready (pc=%06X). 'h' for help.\n", m->cpu.pc);
    for (;;) {
        char cmd[32], arg1[64], arg2[64];
        int nargs;
        printf("dbg> ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) { printf("\n"); break; }
        nargs = sscanf(line, "%31s %63s %63s", cmd, arg1, arg2);
        if (nargs < 1) continue;
        if (!strcmp(cmd, "q")) break;
        else if (!strcmp(cmd, "h") || !strcmp(cmd, "?")) dbg_help();
        else if (!strcmp(cmd, "s")) {
            int n = nargs >= 2 ? (int)dbg_parse_num(arg1) : 1;
            int i;
            m->dbg_stop = 0;
            for (i = 0; i < n; i++) {
                if (m->dbg_bp_count && dbg_is_breakpoint(m, m->cpu.pc)) {
                    m->dbg_stop = DBG_STOP_BP;
                    dbg_log(m, DBG_EV_BREAKPOINT, (int32_t)m->cpu.pc);
                    break;
                }
                machine_step(m);
                if (m->dbg_stop) break;
            }
            printf("pc=%06X%s\n", m->cpu.pc, m->dbg_stop ? " (stop)" : "");
        }
        else if (!strcmp(cmd, "c")) {
            m->dbg_stop = 0;
            machine_run(m, 0x4000000); /* ~400 frames safety budget */
            if (m->dbg_stop == DBG_STOP_BP)
                printf("breakpoint at pc=%06X\n", m->cpu.pc);
            else if (m->dbg_stop == DBG_STOP_EXCEPTION)
                printf("exception stop at pc=%06X\n", m->cpu.pc);
            else
                printf("cycle budget reached at pc=%06X\n", m->cpu.pc);
        }
        else if (!strcmp(cmd, "b") && nargs >= 2 && !strcmp(arg1, "exc")) {
            m->dbg_break_exception = !m->dbg_break_exception;
            printf("break-on-exception %s\n", m->dbg_break_exception ? "on" : "off");
        }
        else if (!strcmp(cmd, "b") && nargs >= 2) {
            uint32_t addr;
            if (dbg_arg_addr(arg1, &addr) != 0) {
                printf("unknown address or symbol '%s'\n", arg1);
            } else if (dbg_add_breakpoint(m, addr) == 0)
                printf("breakpoint %d at $%06X\n", m->dbg_bp_count, addr & 0xFFFFFF);
            else
                printf("cannot add breakpoint (full or duplicate)\n");
        }
        else if (!strcmp(cmd, "bc")) {
            dbg_clear_breakpoints(m);
            printf("breakpoints cleared\n");
        }
        else if (!strcmp(cmd, "r")) dbg_cmd_registers(m);
        else if (!strcmp(cmd, "m") && nargs >= 2) {
            uint32_t addr;
            int len = nargs >= 3 ? (int)dbg_parse_num(arg2) : 64;
            if (dbg_arg_addr(arg1, &addr) != 0) { printf("unknown address or symbol '%s'\n", arg1); continue; }
            if (len > 4096) len = 4096;
            dbg_cmd_memory(m, addr, len);
        }
        else if (!strcmp(cmd, "d")) {
            uint32_t addr = m->cpu.pc;
            int n = nargs >= 3 ? (int)dbg_parse_num(arg2) : 8;
            if (nargs >= 2 && dbg_arg_addr(arg1, &addr) != 0) {
                printf("unknown address or symbol '%s'\n", arg1);
                continue;
            }
            if (n > 256) n = 256;
            dbg_cmd_disasm(m, addr, n);
        }
        else if (!strcmp(cmd, "v")) dbg_cmd_viewer(m);
        else if (!strcmp(cmd, "l")) dbg_cmd_log(m);
        else if (!strcmp(cmd, "sym") && nargs >= 2) {
            int n = dbg_sym_load(m, arg1);
            if (n >= 0) printf("loaded %d symbols\n", n);
            else printf("cannot load %s\n", arg1);
        }
        else if (!strcmp(cmd, "state") && nargs >= 3 && !strcmp(arg1, "save")) {
            if (machine_save_state(m, arg2) == 0) printf("state saved to %s\n", arg2);
            else printf("save failed\n");
        }
        else if (!strcmp(cmd, "state") && nargs >= 3 && !strcmp(arg1, "load")) {
            if (machine_load_state(m, arg2) == 0)
                printf("state loaded from %s (pc=%06X)\n", arg2, m->cpu.pc);
            else
                printf("load failed\n");
        }
        else if (!strcmp(cmd, "disk") && nargs >= 3 &&
                 (!strcmp(arg1, "a") || !strcmp(arg1, "b"))) {
            int drive = arg1[0] - 'a';
            if (fdc_open_image(m, drive, arg2) == 0)
                printf("drive %s: inserted %s\n", arg1, arg2);
            else
                printf("drive %s: cannot open %s\n", arg1, arg2);
        }
        else if (!strcmp(cmd, "disk")) {
            int d;
            for (d = 0; d < 2; d++)
                printf("drive %c: %s\n", 'a' + d,
                       m->fdc.present[d] ? m->fdc.img_name[d] : "(empty)");
            printf("hd: %s\n", m->fdc.hd_name[0] ? m->fdc.hd_name : "(none)");
        }
        else if (!strcmp(cmd, "eject") && nargs >= 2 &&
                 (!strcmp(arg1, "a") || !strcmp(arg1, "b"))) {
            int drive = arg1[0] - 'a';
            if (fdc_eject_image(m, drive) == 0) printf("drive %s: ejected\n", arg1);
            else printf("drive %s: eject failed\n", arg1);
        }
        else if (!strcmp(cmd, "serial") && nargs >= 2 && !strcmp(arg1, "send")) {
            /* inject host->ST bytes: hex pairs anywhere after "send" */
            char *p = line;
            int sent = 0;
            while (*p) {
                char *end;
                long v;
                while (*p == ' ' || *p == '\t') p++;
                if (!*p || *p == '\n' || *p == '\r') break;
                v = strtol(p, &end, 16);
                if (end == p) { /* skip non-hex token (e.g. "serial"/"send") */
                    while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
                    continue;
                }
                if (v < 0 || v > 255) { printf("byte out of range: %ld\n", v); break; }
                serial_rx_push(m, (uint8_t)v);
                sent++;
                p = end;
            }
            printf("sent %d byte(s) to the ST receiver\n", sent);
        }
        else if (!strcmp(cmd, "serial")) {
            Mfp *f = &m->mfp;
            printf("USART: UCR=%02X RSR=%02X TSR=%02X rx_full=%d rx_data=%02X "
                   "tx_pending=%d tx_data=%02X loopback=%d rx_file=%s\n",
                   f->reg[MFP_UCR], f->rsr, f->tsr, f->rx_full, f->rx_data,
                   f->tx_pending, f->tx_data, m->serial_loopback,
                   m->serial_rx_file ? "open" : "(none)");
        }
        else printf("unknown command '%s' ('h' for help)\n", cmd);
    }
}
