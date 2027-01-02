{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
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

  { MFP base address on the ST (registers at odd addresses) }
  MFP_BASE    = $FFFA00;

  { MFP register indices (byte offset from MFP_BASE) }
  MFP_GPIPDDR = $01;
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
  MFP_UCR     = $29;
  MFP_RSR     = $2B;
  MFP_TSR     = $2D;
  MFP_UDR     = $2F;

  { USART (RS-232) interrupt sources (spec 8.2) }
  MFP_SRC_USART_RX_FULL  = 12;
  MFP_SRC_USART_RX_ERR   = 11;
  MFP_SRC_USART_TX_EMPTY = 10;

  { RSR/TSR status bits }
  MFP_RSR_ENABLE  = $01;   { bit0: receiver enable (writable) }
  MFP_RSR_FULL    = $80;   { bit7: receive buffer full }
  MFP_RSR_OVERRUN = $40;   { bit6: overrun error }
  MFP_TSR_ENABLE  = $01;   { bit0: transmitter enable (writable) }
  MFP_TSR_EMPTY   = $80;   { bit7: transmit buffer empty }

  { USART stub timing (mirrors include/mfp.h): legacy fixed char time
    (~1 ms) when timer D is stopped; host rx-file poll every ~2 ms }
  SERIAL_CHAR_CPU_CYCLES = 8192.0;
  SERIAL_POLL_CPU_CYCLES = 16384.0;

  { blitter register map (word offsets from BLIT_BASE) }
  BLIT_BASE        = $FF8A00;
  BLIT_HALFTONE    = $00;   { 16 words: 0x00-0x1E }
  BLIT_SRC_X_INC   = $20;
  BLIT_SRC_Y_INC   = $22;
  BLIT_SRC_ADDR_HI = $24;
  BLIT_SRC_ADDR_LO = $26;
  BLIT_ENDMASK1    = $28;
  BLIT_ENDMASK2    = $2A;
  BLIT_ENDMASK3    = $2C;
  BLIT_DST_X_INC   = $2E;
  BLIT_DST_Y_INC   = $30;
  BLIT_DST_ADDR_HI = $32;
  BLIT_DST_ADDR_LO = $34;
  BLIT_X_COUNT     = $36;
  BLIT_Y_COUNT     = $38;
  BLIT_HOP_OP      = $3A;   { byte 0x3A = HOP, byte 0x3B = OP }
  BLIT_STATUS_SKEW = $3C;   { byte 0x3C = status, byte 0x3D = skew }

  BLIT_HOP_ALL_ONES   = 0;
  BLIT_HOP_HALFTONE   = 1;
  BLIT_HOP_SOURCE     = 2;
  BLIT_HOP_SRC_AND_HT = 3;

  BLIT_STATUS_BUSY   = $80;
  BLIT_STATUS_HOG    = $40;
  BLIT_STATUS_SMUDGE = $20;
  BLIT_STATUS_LINE   = $0F;

  BLIT_SKEW_FXSR  = $80;
  BLIT_SKEW_NFSR  = $40;
  BLIT_SKEW_MASK  = $0F;

  IKBD_BUF = 64;

  { STX (Pasti) sector descriptor flags — bits 3/4/5 map directly onto
    WD1772 status register bits (CRC error / record not found / deleted
    data mark); bits 0 and 7 are format-only (timing record, fuzzy). }
  STX_SECTOR_TIMING  = $01;
  STX_SECTOR_CRC     = $08;
  STX_SECTOR_RNF     = $10;
  STX_SECTOR_DELETED = $20;
  STX_SECTOR_FUZZY   = $80;
  STX_NO_FUZZY       = $FFFFFFFF;
  STX_NO_TIMING      = $FFFFFFFF;

  { STX track-record flags (header word at offset 10) }
  STX_TRACK_SECTORS    = $01;   { sector descriptor block present }
  STX_TRACK_IMAGE      = $40;   { raw MFM track image present }
  STX_TRACK_IMAGE_SYNC = $80;   { image preceded by a sync-position word }
  STX_RAW_NONE         = $FFFFFFFF;

  { standard track layout used to synthesize a track for READ TRACK when
    the image has no raw track dump (Hatari FDC_TRACK_LAYOUT_STANDARD_*) }
  FDC_TRACK_BYTES_STANDARD = 6268;
  FDC_GAP1  = 60;               { 0x4E track pre-gap }
  FDC_GAP2  = 12;               { 0x00 sector ID pre-gap }
  FDC_GAP3A = 22;               { 0x4E sector ID post-gap }
  FDC_GAP3B = 12;               { 0x00 sector data pre-gap }
  FDC_GAP4  = 40;               { 0x4E sector data post-gap }

type
  PMachine = ^Machine;

  TIackFn  = function(m: PMachine; level: Integer): Integer;
  TEventFn = procedure(m: PMachine; data: Integer);
  TFrameFn = procedure(m: PMachine);
  TAudioFn = procedure(m: PMachine; buf: PInt16; n: Integer);
  TSerialTxFn = procedure(m: PMachine; b: Byte);

  M68k = record
    d: array[0..7] of LongWord;   { data registers }
    a: array[0..7] of LongWord;   { address registers (a7 = USP/SSP) }
    usp, ssp: LongWord;
    pc: LongWord;
    insn_pc: LongWord;            { PC of the instruction currently executing }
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
    mfp_acc: Double;              { fractional MFP-clock accumulator }
    psc: array[0..3] of Integer;  { per-timer prescale counters }
    { USART (RS-232); register semantics documented in st_mfp.pas }
    rsr: Byte;                    { receiver status (bit0 = rx enable) }
    tsr: Byte;                    { transmitter status (bit0 = tx enable) }
    rx_data: Byte;                { received byte, valid while rx_full }
    rx_full: Integer;             { receiver buffer holds an unread byte }
    tx_pending: Integer;          { a transmitted byte is in flight }
    tx_data: Byte;                { byte being transmitted }
    tx_timer: Double;             { legacy mode: MFP clocks until tx completes }
    { baud-accurate mode (timer D bit clock; see st_mfp.pas) }
    tx_bitmode: Integer;          { 1 = tx clocked by the timer D bit clock }
    tx_bits: Integer;
    tx_bits_needed: Integer;
    usart_div: Integer;           { timer D expiries accumulated toward 1 bit }
    rx_pend: Integer;             { host byte on the wire, not yet landed }
    rx_bits: Integer;
    rx_bits_needed: Integer;
    rx_pend_data: Byte;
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
    halftone: array[0..15] of Word;
    src_x_incr, src_y_incr: SmallInt;
    src_addr: LongWord;                 { 24-bit }
    endmask_1, endmask_2, endmask_3: Word;
    dst_x_incr, dst_y_incr: SmallInt;
    dst_addr: LongWord;                 { 24-bit }
    x_count, y_count: Word;
    hop, op, status, skew: Byte;
    done_pulse: Integer;                { deferred GPIP3 done interrupt }
  end;

  { Per-sector protection metadata for STX images (host state: rebuilt
    from img_name on state load, NOT serialized — no format change). }
  PStxSectorMeta = ^StxSectorMeta;
  StxSectorMeta = record
    flags: Byte;          { STX_SECTOR_* bits }
    fuzzy_off: LongWord;  { offset into Fdc.stx_fuzzy[], or STX_NO_FUZZY }
    { ID field as mastered in the descriptor (READ ADDRESS returns these,
      which may deliberately disagree with the physical location) }
    id_track, id_head, id_sector, id_size: Byte;
    id_crc: Word;         { big-endian in the file }
    bit_pos: Word;        { ID field bit position within the track }
    id_valid: Byte;       { 1 when a descriptor carried this sector }
    { variable bit rate (DEVLOG §25): whole-sector read time in us
      (0 = standard 32 us/byte) and word offset into Fdc.stx_timing[]
      for the per-16-byte-block timing table, or STX_NO_TIMING }
    read_time: Word;
    timing_off: LongWord;
    { variable sector sizes (DEVLOG §27): byte offset and length of this
      slot's data in the decoded temp image. data_size = 128 << (id_size
      and 3) for descriptor sectors, 512 for slots without one; 0 when
      the drive has no STX layout (fixed .ST formula applies) }
    data_off: LongWord;
    data_size: Word;
  end;

  { Per-track STX info (host state, indexed cyl*geom_heads + side) }
  PStxTrackInfo = ^StxTrackInfo;
  StxTrackInfo = record
    raw_off: LongWord;    { raw image offset into Fdc.stx_track_blob, or STX_RAW_NONE }
    raw_size: Word;       { raw image bytes }
    sync_pos: Word;       { sync word position (STX_TRACK_IMAGE_SYNC), else 0 }
    mfm_size: Word;       { track header MFMSize (bits for simple tracks) }
    is_simple: Byte;      { track record without a descriptor block }
    has_descr: Byte;      { descriptor block present: sectors without a
                            descriptor are absent from the image }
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
    img_readonly: array[0..1] of Integer; { 1 = MSA-decoded temp image (write-protect) }
    img_tmpname: array[0..1] of string;   { Pascal-only: temp file path for MSA decode }
    cur_drive: Integer;
    cur_side: Integer;
    selected: Integer;      { a drive is currently selected via PSG port A }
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
    { STX protection metadata per drive (nil for plain images);
      indexed ((cyl*geom_heads + side)*geom_spt + sector-1) }
    stx_meta: array[0..1] of PStxSectorMeta;
    stx_meta_count: array[0..1] of LongWord;
    stx_fuzzy: array[0..1] of PByte;      { fuzzy mask blob }
    stx_fuzzy_size: array[0..1] of LongWord;
    stx_raw: array[0..1] of PStxTrackInfo; { per-track raw image index }
    stx_raw_count: array[0..1] of LongWord;
    stx_track_blob: array[0..1] of PByte;  { raw MFM track images }
    stx_track_blob_size: array[0..1] of LongWord;
    stx_timing: array[0..1] of PWord;      { per-16-byte-block timing tables }
    stx_timing_size: array[0..1] of LongWord; { in words }
    dma_next_sector: Integer;              { READ ADDRESS: ID field being streamed }
    { WRITE TRACK save buffer (host state, not serialized) }
    wt_buf: array[0..1] of PByte;
    wt_size: array[0..1] of LongWord;
    wt_track: array[0..1] of Integer;
    wt_side: array[0..1] of Integer;
    wt_valid: array[0..1] of Integer;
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
    machine_mono: Integer;   { 1 = mono monitor attached (71 Hz high-res);
                               host config applied at reset — runtime state
                               lives in shifter.mono/GPIP7 (serialized) }
    low_rom_overlay: Integer;
    st_mmu_config: Byte;   { ST MMU memory config register at 0xFF8001 }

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
    { RS-232 host bridge (host state; NOT part of save states) }
    serial_tx: TSerialTxFn;       { ST -> host, per transmitted byte }
    serial_rx_file: File;         { host -> ST: polled for appended bytes }
    serial_rx_open: Integer;      { 1 = serial_rx_file is open }
    serial_rx_pos: QWord;         { read offset within serial_rx_file }
    serial_poll_acc: Double;      { MFP-clock accumulator for rx polling }
    serial_loopback: Integer;     { 1 = tx bytes loop back into the receiver }
    log: Text;
    trace: Integer;

    { bus error state: set by the bus layer on unmapped access, raised by
      the CPU at the next instruction boundary (68000 vector 2) }
    bus_error_pending: Integer;
    bus_error_addr: LongWord;
    bus_error_write: Integer;
    bus_error_size: Integer;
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
