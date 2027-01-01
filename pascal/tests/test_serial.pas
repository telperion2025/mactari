{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_serial.pas — MFP 68901 USART (RS-232) stub + host bridge tests.
  Ported from tests/test_serial.c }
program test_serial;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_mfp, st_state;

var
  failures: Integer = 0;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

const
  UCR = MFP_BASE + MFP_UCR;
  RSR = MFP_BASE + MFP_RSR;
  TSR = MFP_BASE + MFP_TSR;
  UDR = MFP_BASE + MFP_UDR;

var
  { host capture of ST->host bytes }
  cap_buf: array[0..255] of Byte;
  cap_n: Integer;

procedure on_tx(m: PMachine; b: Byte);
begin
  if cap_n < 256 then
  begin
    cap_buf[cap_n] := b;
    Inc(cap_n);
  end;
end;

{ advance emulated time without executing the CPU (register-level tests) }
procedure advance_cpu(m: PMachine; cpu_cycles: Double);
begin
  mfp_advance(m, cpu_cycles * mfp_cycles_per_cpu(m));
end;

{ program timer D as the baud generator: prescale /4, data 4 ->
  153.6 kHz; with UCR /16 that is 9600 baud.  One 8N1 char = 10 bits
  x 16 expiries x 16 MFP cycles = 2560 MFP cycles ~ 8356 CPU cycles. }
procedure program_9600(m: PMachine);
begin
  mfp_write(m, MFP_BASE + MFP_TCDCR, $01);  { timer D prescale /4 (low nibble) }
  mfp_write(m, MFP_BASE + MFP_TDDR, 4);     { timer D data = 4 }
  mfp_write(m, UCR, $88);                   { /16 clock, 8N1 }
end;

function new_machine: PMachine;
begin
  Result := machine_create(1, 512 * 1024);
  machine_reset(Result);
  cap_n := 0;
end;

procedure load_bin(m: PMachine; const path: string);
var
  f: File;
  n: Integer;
begin
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn('FAIL: cannot open ', path);
    Inc(failures);
    Exit;
  end;
  BlockRead(f, m^.ram^, Integer(m^.ram_size), n);
  Close(f);
end;

var
  m, m2, m3: PMachine;
  buf: PByte;
  len: SizeInt;
  f: File;
  b: Byte;
  path: string;

begin
  { ---- reset defaults ---- }
  m := new_machine;
  Check(mfp_read(m, TSR) = MFP_TSR_EMPTY, 'reset TSR buffer empty');
  Check(mfp_read(m, RSR) = 0, 'reset RSR');
  Check(mfp_read(m, UCR) = 0, 'reset UCR');
  Check((m^.mfp.rx_full = 0) and (m^.mfp.tx_pending = 0), 'reset flags');
  machine_destroy(m);

  { ---- UCR readback ---- }
  m := new_machine;
  mfp_write(m, UCR, $88);
  Check(mfp_read(m, UCR) = $88, 'UCR readback');
  machine_destroy(m);

  { ---- tx disabled ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  mfp_write(m, UDR, $41);
  Check(m^.mfp.tx_pending = 0, 'tx disabled: no pending');
  advance_cpu(m, 20000);
  Check(cap_n = 0, 'tx disabled: nothing delivered');
  machine_destroy(m);

  { ---- tx delivery + I10 ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  Check(mfp_read(m, TSR) = (MFP_TSR_ENABLE or MFP_TSR_EMPTY), 'tx enable sets empty');
  mfp_write(m, UDR, $41);
  Check(m^.mfp.tx_pending = 1, 'tx pending');
  Check(mfp_read(m, TSR) = MFP_TSR_ENABLE, 'tx buffer not empty');
  advance_cpu(m, 4000);
  Check(cap_n = 0, 'tx not yet delivered');
  advance_cpu(m, 8000);
  Check((cap_n = 1) and (cap_buf[0] = $41), 'tx delivered');
  Check(mfp_read(m, TSR) = (MFP_TSR_ENABLE or MFP_TSR_EMPTY), 'tx empty again');
  Check((m^.mfp.reg[MFP_IPRA] and $04) <> 0, 'I10 pending (IPRA bit 2)');
  machine_destroy(m);

  { ---- tx interrupt ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  mfp_write(m, MFP_BASE + MFP_VR, $40);
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, MFP_BASE + MFP_IERA, $04);
  mfp_write(m, MFP_BASE + MFP_IMRA, $04);
  mfp_write(m, UDR, $42);
  Check(m^.mfp.irq_line = 0, 'no irq before delivery');
  advance_cpu(m, 12000);
  Check(m^.mfp.irq_line = 6, 'I10 asserts irq line 6');
  Check(mfp_iack(m) = $40 + MFP_SRC_USART_TX_EMPTY, 'I10 vector');
  machine_destroy(m);

  { ---- tx flush on fast write ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, UDR, $41);
  mfp_write(m, UDR, $42);
  Check((cap_n = 1) and (cap_buf[0] = $41), 'in-flight byte flushed');
  advance_cpu(m, 12000);
  Check((cap_n = 2) and (cap_buf[1] = $42), 'second byte delivered');
  machine_destroy(m);

  { ---- rx disabled ---- }
  m := new_machine;
  serial_rx_push(m, $55);
  Check(m^.mfp.rx_full = 0, 'rx disabled: dropped');
  Check(mfp_read(m, RSR) = 0, 'rx disabled: RSR clear');
  machine_destroy(m);

  { ---- rx receive + I12 ---- }
  m := new_machine;
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  serial_rx_push(m, $55);
  Check(m^.mfp.rx_full = 1, 'rx full');
  Check(mfp_read(m, RSR) = (MFP_RSR_ENABLE or MFP_RSR_FULL), 'RSR full flag');
  Check((m^.mfp.reg[MFP_IPRA] and $10) <> 0, 'I12 pending (IPRA bit 4)');
  Check(mfp_read(m, UDR) = $55, 'UDR read');
  Check(mfp_read(m, RSR) = MFP_RSR_ENABLE, 'flags cleared on UDR read');
  machine_destroy(m);

  { ---- rx overrun + I11 ---- }
  m := new_machine;
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  serial_rx_push(m, $11);
  serial_rx_push(m, $22);
  Check(mfp_read(m, RSR) = (MFP_RSR_ENABLE or MFP_RSR_FULL or MFP_RSR_OVERRUN), 'overrun flag');
  Check((m^.mfp.reg[MFP_IPRA] and $08) <> 0, 'I11 pending (IPRA bit 3)');
  Check(mfp_read(m, UDR) = $22, 'latest byte wins');
  machine_destroy(m);

  { ---- rx disable clears ---- }
  m := new_machine;
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  serial_rx_push(m, $33);
  mfp_write(m, RSR, 0);
  Check(mfp_read(m, RSR) = 0, 'disable clears RSR');
  Check(m^.mfp.rx_full = 0, 'disable clears rx_full');
  machine_destroy(m);

  { ---- rx interrupt ---- }
  m := new_machine;
  mfp_write(m, MFP_BASE + MFP_VR, $40);
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  mfp_write(m, MFP_BASE + MFP_IERA, $10);
  mfp_write(m, MFP_BASE + MFP_IMRA, $10);
  serial_rx_push(m, $66);
  Check(m^.mfp.irq_line = 6, 'I12 asserts irq line 6');
  Check(mfp_iack(m) = $40 + MFP_SRC_USART_RX_FULL, 'I12 vector');
  machine_destroy(m);

  { ---- baud-accurate tx (timer D bit clock) ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  program_9600(m);
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, UDR, $41);
  Check(m^.mfp.tx_bitmode = 1, 'baud tx: bitmode');
  Check(m^.mfp.tx_bits_needed = 10, 'baud tx: 10 bits per char');
  advance_cpu(m, 8300);
  Check(cap_n = 0, 'baud tx: not yet delivered');
  advance_cpu(m, 200);
  Check((cap_n = 1) and (cap_buf[0] = $41), 'baud tx: delivered at 9600');
  machine_destroy(m);

  { ---- baud-accurate tx without the /16 bit (16x faster) ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  mfp_write(m, MFP_BASE + MFP_TCDCR, $01);
  mfp_write(m, MFP_BASE + MFP_TDDR, 4);
  mfp_write(m, UCR, $08);                   { /1 clock, 8N1 }
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, UDR, $42);
  advance_cpu(m, 400);
  Check(cap_n = 0, 'baud /1: not yet delivered');
  advance_cpu(m, 200);
  Check((cap_n = 1) and (cap_buf[0] = $42), 'baud /1: delivered');
  machine_destroy(m);

  { ---- baud-accurate rx (lands after one char time) ---- }
  m := new_machine;
  program_9600(m);
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  serial_rx_push(m, $55);
  Check(m^.mfp.rx_pend = 1, 'baud rx: on the wire');
  Check(m^.mfp.rx_full = 0, 'baud rx: not landed');
  advance_cpu(m, 8300);
  Check(m^.mfp.rx_full = 0, 'baud rx: still shifting');
  advance_cpu(m, 200);
  Check(m^.mfp.rx_pend = 0, 'baud rx: landed');
  Check(mfp_read(m, UDR) = $55, 'baud rx: byte');
  machine_destroy(m);

  { ---- baud-accurate loopback ---- }
  m := new_machine;
  m^.serial_loopback := 1;
  program_9600(m);
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  mfp_write(m, UDR, $42);
  advance_cpu(m, 9000);
  Check(m^.mfp.rx_full = 0, 'baud loopback: rx still shifting');
  advance_cpu(m, 9000);
  Check(mfp_read(m, UDR) = $42, 'baud loopback: byte returned');
  machine_destroy(m);

  { ---- loopback (callback still fires) ---- }
  m := new_machine;
  m^.serial_tx := @on_tx;
  m^.serial_loopback := 1;
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  mfp_write(m, UDR, $42);
  advance_cpu(m, 12000);
  Check((cap_n = 1) and (cap_buf[0] = $42), 'loopback: callback fires');
  Check(m^.mfp.rx_full = 1, 'loopback: rx full');
  Check(mfp_read(m, UDR) = $42, 'loopback: byte returned');
  machine_destroy(m);

  { ---- host rx-file bridge ---- }
  m := new_machine;
  path := GetTempDir + 'mactari_test_serial_rx.bin';
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  { host writes 'A' }
  b := Ord('A');
  Assign(f, path);
  {$I-} Rewrite(f, 1); {$I+}
  BlockWrite(f, b, 1);
  Close(f);
  { emulator opens the rx file }
  Assign(m^.serial_rx_file, path);
  {$I-} Reset(m^.serial_rx_file, 1); {$I+}
  Check(IOResult = 0, 'rx file open');
  m^.serial_rx_open := 1;
  m^.serial_rx_pos := 0;
  advance_cpu(m, 20000);
  Check(mfp_read(m, UDR) = Ord('A'), 'rx file byte A');
  { host appends 'B' }
  b := Ord('B');
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  Seek(f, FileSize(f));
  BlockWrite(f, b, 1);
  Close(f);
  advance_cpu(m, 20000);
  Check(mfp_read(m, UDR) = Ord('B'), 'rx file byte B');
  Check(m^.serial_rx_pos = 2, 'rx file position');
  m^.serial_rx_open := 0;
  Close(m^.serial_rx_file);
  DeleteFile(path);
  machine_destroy(m);

  { ---- state round-trip (v2+v3 tails) ---- }
  m := new_machine;
  program_9600(m);
  mfp_write(m, TSR, MFP_TSR_ENABLE);
  mfp_write(m, RSR, MFP_RSR_ENABLE);
  mfp_write(m, UDR, $77);
  serial_rx_push(m, $88);
  advance_cpu(m, 1000);
  len := machine_state_size(m);
  GetMem(buf, len);
  Check(machine_state_write(m, buf, len) = 0, 'state write');
  m2 := machine_create(1, 512 * 1024);
  Check(machine_state_read(m2, buf, len) = 0, 'state read');
  Check(m2^.mfp.rsr = m^.mfp.rsr, 'state rsr');
  Check(m2^.mfp.tsr = m^.mfp.tsr, 'state tsr');
  Check((m2^.mfp.rx_pend = 1) and (m2^.mfp.rx_pend_data = $88), 'state rx pend');
  Check((m2^.mfp.tx_pending = 1) and (m2^.mfp.tx_data = $77), 'state tx');
  Check(m2^.mfp.tx_bitmode = 1, 'state tx_bitmode');
  Check(m2^.mfp.tx_bits = m^.mfp.tx_bits, 'state tx_bits');
  Check(m2^.mfp.tx_bits_needed = 10, 'state tx_bits_needed');
  Check(m2^.mfp.usart_div = m^.mfp.usart_div, 'state usart_div');
  m2^.serial_tx := @on_tx;
  cap_n := 0;
  advance_cpu(m2, 9000);
  Check((cap_n = 1) and (cap_buf[0] = $77), 'restored machine keeps transmitting');
  advance_cpu(m2, 9000);
  Check(mfp_read(m2, UDR) = $88, 'restored rx byte landed');

  { ---- v2 compatibility: version patched to 2, 32-byte v3 tail cut ---- }
  m3 := machine_create(1, 512 * 1024);
  buf[4] := 2; buf[5] := 0; buf[6] := 0; buf[7] := 0;
  Check(machine_state_read(m3, buf, len - 32) = 0, 'v2 state read');
  Check((m3^.mfp.tx_pending = 1) and (m3^.mfp.tx_data = $77), 'v2 tx kept');
  Check(m3^.mfp.tx_bitmode = 0, 'v2 bitmode default');
  Check(m3^.mfp.rx_pend = 0, 'v2 rx_pend default');
  machine_destroy(m3);

  { ---- v1 compatibility: version patched to 1, both tails (64) cut ---- }
  m3 := machine_create(1, 512 * 1024);
  buf[4] := 1; buf[5] := 0; buf[6] := 0; buf[7] := 0;
  Check(machine_state_read(m3, buf, len - 64) = 0, 'v1 state read');
  Check(m3^.mfp.rsr = 0, 'v1 rsr default');
  Check(m3^.mfp.tsr = MFP_TSR_EMPTY, 'v1 tsr default');
  Check((m3^.mfp.rx_full = 0) and (m3^.mfp.tx_pending = 0), 'v1 usart defaults');
  Check((m3^.mfp.tx_bitmode = 0) and (m3^.mfp.rx_pend = 0), 'v1 baud defaults');
  machine_destroy(m3);
  FreeMem(buf);
  machine_destroy(m2);
  machine_destroy(m);

  { ---- guest demo: full-duplex echo through the virtualized link ---- }
  m := machine_create(1, 512 * 1024);
  load_bin(m, '../tests/demos/serial.bin');
  machine_reset(m);
  m^.serial_tx := @on_tx;
  cap_n := 0;
  machine_run(m, 120000);
  Check(cap_n = 3, 'demo greeting length');
  Check((cap_buf[0] = Ord('S')) and (cap_buf[1] = Ord('T')) and
        (cap_buf[2] = Ord('>')), 'demo greeting bytes');
  serial_rx_push(m, Ord('H'));
  machine_run(m, 40000);
  serial_rx_push(m, Ord('I'));
  machine_run(m, 40000);
  Check(cap_n = 5, 'demo echo count');
  Check((cap_buf[3] = Ord('H')) and (cap_buf[4] = Ord('I')), 'demo echo bytes');
  Check(bus_read8(m, $4000) = Ord('H'), 'demo rx buffer H');
  Check(bus_read8(m, $4001) = Ord('I'), 'demo rx buffer I');
  Check((m^.mfp.rsr and MFP_RSR_OVERRUN) = 0, 'demo no overrun');
  machine_destroy(m);

  if failures = 0 then
    WriteLn('test_serial: ALL PASS (', cap_n, ' host bytes captured in demo)');
  if failures <> 0 then Halt(1);
end.
