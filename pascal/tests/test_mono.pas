{ test_mono.pas — high-res mono 71 Hz video mode.  Ported from tests/test_mono.c }
program test_mono;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_mfp, st_shifter, st_state;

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
  frame_count: Integer;

procedure on_frame(m: PMachine);
begin
  Inc(frame_count);
end;

function new_machine(mono: Integer): PMachine;
var
  m: PMachine;
begin
  m := machine_create(1, 512 * 1024);
  m^.machine_mono := mono;
  bus_write32(m, 0, $8000);          { reset SSP }
  bus_write32(m, 4, $1000);          { reset PC }
  bus_write32(m, $70 * 4, $2000);    { VBL autovector -> handler }
  bus_write16(m, $1000, $46FC);      { move.w #$2300,sr (IPL 3) }
  bus_write16(m, $1002, $2300);
  bus_write16(m, $1004, $60FE);      { bra.s * }
  bus_write16(m, $2000, $4E73);      { rte }
  machine_reset(m);
  frame_count := 0;
  m^.frame_done := @on_frame;
  Result := m;
end;

var
  m, m2: PMachine;
  buf: PByte;
  len: SizeInt;
  px: PByte;

begin
  { ---- color defaults ---- }
  m := new_machine(0);
  Check(shifter_lines(m) = 313, 'color lines');
  Check(machine_frame_cycles(m) = 313 * 512, 'color frame cycles');
  Check((mfp_read(m, MFP_BASE + MFP_GPIPDDR) and $80) <> 0, 'color: no mono detect');
  shifter_write(m, $FF8260, 2);
  Check(shifter_read(m, $FF8260) = 0, 'color: high-res bit masked');
  machine_destroy(m);

  { ---- mono timing ---- }
  m := new_machine(1);
  Check(m^.shifter.mono = 1, 'mono flag');
  Check(shifter_lines(m) = MONO_LINES, 'mono lines');
  Check(machine_frame_cycles(m) = LongWord(MONO_LINES) * MONO_CYCLES_PER_LINE, 'mono frame cycles');
  Check(machine_frame_cycles(m) = 112224, 'mono frame cycles value');
  Check((mfp_read(m, MFP_BASE + MFP_GPIPDDR) and $80) = 0, 'mono detect asserted');
  shifter_write(m, $FF8260, 2);
  Check(shifter_read(m, $FF8260) = 2, 'mono: high-res accepted');
  machine_run(m, 8021050);           { 1 second -> ~71 frames at 71.5 Hz }
  Check((m^.shifter.frame >= 70) and (m^.shifter.frame <= 72), 'mono VBL rate');
  Check((frame_count >= 70) and (frame_count <= 72), 'mono frame callback rate');
  machine_destroy(m);

  { ---- mono render ---- }
  m := new_machine(1);
  shifter_write(m, $FF8260, 2);
  m^.shifter.base := $10000;
  bus_write16(m, $10000, $8000);              { row 0: pixel 0 black }
  bus_write16(m, $10000 + 80, $FFFF);        { row 1: pixels 0..15 black }
  bus_write16(m, $10000 + 399 * 80 + 39 * 2, $0001);  { row 399: pixel 639 black }
  m^.shifter.line := MONO_VIS_TOP;
  shifter_render_line(m);
  px := @m^.shifter.fb[0];
  Check((px[0] = 0) and (px[1] = 0) and (px[2] = 0), 'render pixel 0 black');
  px := @m^.shifter.fb[1 * 4];
  Check((px[0] = 255) and (px[1] = 255) and (px[2] = 255), 'render pixel 1 white');
  m^.shifter.line := MONO_VIS_TOP + 1;
  shifter_render_line(m);
  px := @m^.shifter.fb[(1 * FB_WIDTH + 15) * 4];
  Check(px[0] = 0, 'render row1 pixel15 black');
  px := @m^.shifter.fb[(1 * FB_WIDTH + 16) * 4];
  Check(px[0] = 255, 'render row1 pixel16 white');
  m^.shifter.line := MONO_VIS_TOP + 399;
  shifter_render_line(m);
  px := @m^.shifter.fb[(399 * FB_WIDTH + 639) * 4];
  Check(px[0] = 0, 'render last row pixel639 black');
  px := @m^.shifter.fb[(399 * FB_WIDTH + 638) * 4];
  Check(px[0] = 255, 'render last row pixel638 white');
  m^.shifter.line := 0;                      { border lines: no crash }
  shifter_render_line(m);
  m^.shifter.line := 500;
  shifter_render_line(m);
  machine_run_frame(m);
  machine_run_frame(m);
  machine_destroy(m);

  { ---- state round-trip carries the video mode ---- }
  m := new_machine(1);
  shifter_write(m, $FF8260, 2);
  machine_run(m, 100000);
  len := machine_state_size(m);
  GetMem(buf, len);
  Check(machine_state_write(m, buf, len) = 0, 'state write');
  m2 := machine_create(1, 512 * 1024);       { created WITHOUT mono flag }
  Check(machine_state_read(m2, buf, len) = 0, 'state read');
  Check(m2^.shifter.mono = 1, 'state carries mono');
  Check(shifter_lines(m2) = MONO_LINES, 'state mono lines');
  Check(machine_frame_cycles(m2) = 112224, 'state mono frame cycles');
  Check((mfp_read(m2, MFP_BASE + MFP_GPIPDDR) and $80) = 0, 'state mono detect');
  Check(shifter_read(m2, $FF8260) = 2, 'state resolution');
  FreeMem(buf);
  machine_destroy(m2);
  machine_destroy(m);

  if failures = 0 then
    WriteLn('test_mono: ALL PASS');
  if failures <> 0 then Halt(1);
end.
