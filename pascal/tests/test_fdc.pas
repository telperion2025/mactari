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
  fdc_write(m, $FF8609, 1 shl 3); fdc_write(m, $FF8606, 0);
  fdc_write(m, $FF8609, 2 shl 3); fdc_write(m, $FF8606, 1);
  fd^.dma_addr := $4000;
  fdc_write(m, $FF8609, 0);
  fdc_write(m, $FF8606, $80);
  machine_run(m, 100000);
  Check(bus_read8(m, $4000) = $5A, 'byte0');
  Check(bus_read8(m, $4000 + 511) = $5A, 'byte511');
  Check(fd^.irq = 1, 'irq');

  machine_destroy(m);
  DeleteFile(path);
  if failures = 0 then WriteLn('test_fdc: ALL PASS');
  if failures <> 0 then Halt(1);
end.
