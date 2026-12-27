{ st_types.pas — shared record types for the Pascal port of the Atari ST
  emulator.  Mirrors include/*.h from the C implementation. }
unit st_types;

{$mode objfpc}{$H+}

interface

const
  RAM_MAX   = 4 * 1024 * 1024;
  ROM_SIZE  = 256 * 1024;
  FB_WIDTH  = 640;
  FB_HEIGHT = 400;

  { flag bit positions in sr }
  SR_C   = $0001;
  SR_V   = $0002;
  SR_Z   = $0004;
  SR_N   = $0008;
  SR_X   = $0010;
  SR_IPL = $0700;
  SR_S   = $2000;
  SR_T   = $8000;

  { MFP register indices: real 68901 byte offsets from base (0xFFFA00 or alias 0xFF8900) }
  MFP_GPIP    = $01;
  MFP_AER     = $03;
  MFP_DDR     = $05;
  MFP_IERA    = $07;
  MFP_IERB    = $09;
  MFP_IPRA    = $0B;
  MFP_IPRB    = $0D;
  MFP_ISRA    = $0F;
  MFP_ISRB    = $11;
  MFP_IMRA    = $13;
  MFP_IMRB    = $15;
  MFP_VR      = $17;
  MFP_TACR    = $19;
  MFP_TBCR    = $1B;
  MFP_TCDCR   = $1D;
  MFP_TADR    = $1F;
  MFP_TBDR    = $21;
  MFP_TCDR    = $23;
  MFP_TDDR    = $25;
  MFP_SCR     = $27;
  MFP_UCR     = $2B;
  MFP_RSR     = $2D;
  MFP_TSR     = $2F;
  MFP_UDR     = $31;

  IKBD_BUF = 64;

type
  PMachine = ^Machine;

  TIackFn  = function(m: PMachine; level: Integer): Integer;
  TEventFn = procedure(m: PMachine; data: Integer);
  TFrameFn = procedure(m: PMachine);
  TAudioFn = procedure(m: PMachine; buf: PInt16; n: Integer);

  M68k = record
    d: array[0..7] of LongWord;   { data registers }
    a: array[0..7] of LongWord;   { address registers (a7 = USP/SSP) }
    usp, ssp: LongWord;
    pc: LongWord;
    sr: Word;
    stopped: Integer;             { STOP state }
    halted: Integer;              { double bus fault }
    cycles: QWord;                { local cycle counter (mirrors machine) }
    ipl: Integer;                 { interrupt lines: 0-7, 0 = none }
    iack: TIackFn;                { MFP vector acknowledge callback }
    m: PMachine;
  end;

  Shifter = record
    palette: array[0..15] of Word;      { 12-bit 0x0RGB }
    resolution: Byte;                   { 0=low 1=mid 2=high(mono) }
    sync: Word;
    line_offset: Byte;
    base: LongWord;                     { video base address }
    line: Integer;                      { current scanline }
    cycle_in_line: Integer;             { 0..511 }
    frame: Integer;                     { frame counter }
    fb: array[0..FB_WIDTH * FB_HEIGHT * 4 - 1] of Byte; { RGBA framebuffer }
    mono: Integer;
    de: Integer;
    hbl, vbl: Integer;
    vbl_pending: Integer;
  end;

  Mfp = record
    reg: array[0..63] of Byte;
    tdr: array[0..3] of Word;
    tcr: Word;
    tcount: array[0..3] of Integer;
    gpddr, gpireg: Byte;
    gpip_state: Integer;
    next_timer_evt: QWord;
    irq_line: Integer;
  end;

  Psg = record
    reg: array[0..15] of Byte;
    selected: Integer;
    tone_cnt: array[0..2] of LongWord;
    tone_out: array[0..2] of Integer;
    noise_cnt: LongWord;
    noise_lfsr: LongWord;
    noise_out: Integer;
    env_cnt: LongWord;
    env_shape: Integer;
    env_pos: Integer;
    env_holding: Integer;
    env_period: LongWord;
    env_dir: Integer;
    last_tick: QWord;
    sample_acc: Int16;
    samples_since_host: Integer;
    out_buf: array[0..4095] of Int16;
    out_n: Integer;
  end;

  Ikbd = record
    ctrl, status: Byte;
    rx_buf: array[0..IKBD_BUF - 1] of Byte; rx_n: Integer;
    tx_buf: array[0..IKBD_BUF - 1] of Byte; tx_n: Integer;
    irq: Integer;
    mouse_x, mouse_y: Integer;
    mouse_buttons: Integer;
    joy: array[0..1] of Integer;
    joy_buttons: array[0..1] of Integer;
    abs_mode: Integer;
    abs_x, abs_y, abs_max_x, abs_max_y: Integer;
    clock: array[0..5] of Integer;
    pending: array[0..31] of Byte; pending_n: Integer;
    host_keys: array[0..127] of Byte; host_keys_n: Integer;
  end;

  Blitter = record
    reg: array[0..31] of Word;
    halftone: array[0..15] of Word;
    busy: Integer;
    done_cycle: QWord;
    cycles_left: LongWord;
  end;

  Fdc = record
    cmd, status, track, sector, data: Byte;
    cmd_sel: Integer;
    motor: Integer;
    irq: Integer;
    drq: Integer;
    img: array[0..1] of File;
    img_name: array[0..1] of string;
    present: array[0..1] of Integer;
    cur_drive: Integer;
    cur_side: Integer;
    track_pos: array[0..1] of Int64;
    geom_spt: array[0..1] of Integer;
    geom_heads: array[0..1] of Integer;
    geom_tracks: array[0..1] of Integer;
    dma_addr: LongWord;
    dma_mode: Word;
    sector_count: Word;
    dma_dir: Integer;
    dma_active: Integer;
    hd_img: File;
    hd_name: string;
    acsi_cmd: array[0..9] of Byte;
    acsi_len: Integer;
    acsi_state: Integer;
    acsi_buf: array[0..1023] of Byte;
    acsi_buf_len: Integer;
    acsi_buf_pos: Integer;
    cmd_done_cycle: QWord;
    pending_cmd: Integer;
    sector_bytes_left: Integer;
    byte_cycle: QWord;
  end;

  TEvent = record
    cycle: QWord;
    fn: TEventFn;
    data: Integer;
  end;

  Machine = record
    cycles: QWord;
    ram: PByte;
    ram_size: LongWord;
    rom: array[0..ROM_SIZE - 1] of Byte;
    rom_size: LongWord;
    rom_base: LongWord;
    rom_loaded: Integer;
    machine_pal: Integer;
    low_rom_overlay: Integer;
    bus_fault_addr: LongWord;
    bus_fault_guard: Integer;

    cpu: M68k;
    shifter: Shifter;
    mfp: Mfp;
    psg: Psg;
    fdc: Fdc;
    ikbd: Ikbd;
    blitter: Blitter;

    ev: array[0..255] of TEvent;
    ev_count: Integer;

    frame_done: TFrameFn;
    audio_samples: TAudioFn;
    log: Text;
    trace: Integer;
  end;

  { effective address decode result (m68k) }
  Ea = record
    mode, reg: Integer;
    is_reg: Integer;   { 0=memory, 1=register direct, 2=immediate }
    addr: LongWord;
    size: Integer;
  end;

  PM68k    = ^M68k;
  PShifter = ^Shifter;
  PMfp     = ^Mfp;
  PPsg     = ^Psg;
  PIkbd    = ^Ikbd;
  PBlitter = ^Blitter;
  PFdc     = ^Fdc;
  PEa      = ^Ea;

{ SR helpers }
function SrGetIpl(sr: Word): Integer; inline;

implementation

function SrGetIpl(sr: Word): Integer;
begin
  Result := (sr and SR_IPL) shr 8;
end;

end.
