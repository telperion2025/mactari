{ test_integration.pas — hand-assembled 68000 program: video fill + VBL counting.
  Ported from tests/test_integration.c }
program test_integration;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine;

var
  failures: Integer = 0;
  frames: Integer = 0;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

procedure on_frame(m: PMachine);
begin
  Inc(frames);
end;

var
  m: PMachine;
  handler: array[0..3] of Word;
  i, pix_nonzero: Integer;
  vbl_count: LongWord;
  px: PByte;
  full: array[0..29] of Word;
begin
  m := machine_create(1, 1024 * 1024);
  m^.frame_done := @on_frame;

  full[0] := $46FC; full[1] := $2000;               { MOVE.W #$2000,SR }
  full[2] := $41F9; full[3] := $0001; full[4] := $0000; { LEA $10000,A0 }
  full[5] := $203C; full[6] := $AA55; full[7] := $AA55; { MOVE.L #$AA55AA55,D0 }
  full[8] := $7264;                                 { MOVEQ #100,D1 }
  full[9] := $20C0;                                 { loop: MOVE.L D0,(A0)+ }
  full[10] := $51C9; full[11] := $FFFC;              { DBRA D1,loop }
  full[12] := $33FC; full[13] := $0F00; full[14] := $00FF; full[15] := $8242;
  { palette[15] = yellow: planar fill 0xAA55AA55 puts the same word in all four
    planes, so every pixel gets color index 0xF }
  full[16] := $33FC; full[17] := $0FF0; full[18] := $00FF; full[19] := $825E;
  full[20] := $13FC; full[21] := $01; full[22] := $00; full[23] := $00FF; full[24] := $8201;
  full[25] := $13FC; full[26] := $00; full[27] := $00; full[28] := $00FF; full[29] := $8203;

  handler[0] := $52B9; handler[1] := $0000; handler[2] := $3000; handler[3] := $4E73;

  for i := 0 to 29 do
    bus_write16(m, $1000 + LongWord(i) * 2, full[i]);
  bus_write16(m, $1000 + 30 * 2, $60FE);

  for i := 0 to 3 do
    bus_write16(m, $2000 + LongWord(i) * 2, handler[i]);

  bus_write32(m, $00, $8000);
  bus_write32(m, $04, $1000);
  bus_write32(m, $70, $2000);

  machine_reset(m);
  for i := 1 to 3 do machine_run_frame(m);
  machine_run(m, 1024);

  Check(frames = 3, 'frames=3');
  vbl_count := bus_read32(m, $3000);
  Check(vbl_count = 3, 'vbl_count=3');
  Check(bus_read32(m, $10000) = $AA55AA55, 'fill');
  pix_nonzero := 0;
  for i := 0 to 320 * 200 - 1 do
    if (m^.shifter.fb[i * 4] <> 0) or (m^.shifter.fb[i * 4 + 1] <> 0) or
       (m^.shifter.fb[i * 4 + 2] <> 0) then
    begin
      pix_nonzero := 1;
      Break;
    end;
  Check(pix_nonzero = 1, 'pixels');
  px := @m^.shifter.fb[2 * FB_WIDTH * 4];
  Check((px[0] = 255) and (px[1] = 255) and (px[2] = 0) and (px[3] = 255), 'pixel row2');
  WriteLn('vbl_count=' + IntToStr(vbl_count) + ' frames=' + IntToStr(frames) +
          ' pix=' + IntToStr(pix_nonzero));

  machine_destroy(m);
  if failures = 0 then WriteLn('test_integration: ALL PASS');
  if failures <> 0 then Halt(1);
end.
