{ test_fdc.pas — WD1772 + DMA read sector from a .ST image.  Ported from tests/test_fdc.c }
program test_fdc;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_fdc;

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

var
  path: string;
  f: File;
  sector: array[0..511] of Byte;
  zero: array[0..511] of Byte;
  i: LongInt;
  m: PMachine;
  fd: PFdc;
begin
  path := '/tmp/test_fdc_pascal.st';
  FillChar(sector[0], 512, $5A);
  FillChar(zero[0], 512, 0);
  Assign(f, path);
  Rewrite(f, 1);
  for i := 0 to (80 * 1 * 9 * 512) div 512 - 1 do
  begin
    if i = 0 then BlockWrite(f, sector[0], 512)
    else BlockWrite(f, zero[0], 512);
  end;
  Close(f);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $4E71);
  machine_reset(m);
  Check(fdc_open_image(m, 0, path) = 0, 'open image');

  fd := @m^.fdc;
  { emulate TOS-style access: select FDC registers via the control word
    (0xFF8606) and read/write them through the data word (0xFF8604) }
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, 0);    { track = 0 }
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);    { sector = 1 }
  fdc_write(m, $FF8609, $00);                               { dma addr high }
  fdc_write(m, $FF860B, $40);                               { dma addr mid }
  fdc_write(m, $FF860D, $00);                               { dma addr low }
  fdc_write(m, $FF8606, $80);                               { select cmd/status }
  fdc_write(m, $FF8604, $80); { READ SECTOR (single) }
  machine_run(m, 100000);
  Check(bus_read8(m, $4000) = $5A, 'byte0');
  Check(bus_read8(m, $4000 + 511) = $5A, 'byte511');
  Check(fd^.irq = 1, 'irq');

  { runtime eject (M7 disk UI): present cleared, idempotent, and a
    subsequent read on the empty drive reports the error status bit }
  Check(fdc_eject_image(m, 0) = 0, 'eject ok');
  Check(fd^.present[0] = 0, 'eject clears present');
  Check(fd^.img_name[0] = '', 'eject clears name');
  Check(fdc_eject_image(m, 0) = 0, 'eject idempotent');
  Check(fdc_eject_image(m, 2) = -1, 'eject invalid drive');
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);
  fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $80);
  machine_run(m, 1000);
  Check((fd^.status and $04) <> 0, 'read on empty drive errors');

  machine_destroy(m);
  DeleteFile(path);
  if failures = 0 then WriteLn('test_fdc: ALL PASS');
  if failures <> 0 then Halt(1);
end.
