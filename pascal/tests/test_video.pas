{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_video.pas — shifter frame timing + PSG smoke test.  Ported from tests/test_video.c }
program test_video;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_psg;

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
begin
  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $4E71);
  bus_write16(m, $1002, $4E71);
  bus_write16(m, $1004, $4E71);
  bus_write16(m, $1006, $4E71);
  m^.frame_done := @on_frame;
  machine_reset(m);

  Check(machine_frame_cycles(m) = 313 * 512, 'frame cycles');
  machine_run_frame(m);
  Check(frames = 1, 'frames=1');
  Check((m^.shifter.line = 0) or (m^.shifter.line < 313), 'line');

  psg_write(m, $FF8800, 0); psg_write(m, $FF8802, 100);
  psg_write(m, $FF8800, 1); psg_write(m, $FF8802, 0);
  psg_write(m, $FF8800, 8); psg_write(m, $FF8802, 15);
  psg_write(m, $FF8800, 7); psg_write(m, $FF8802, $3E);
  machine_run(m, 80000);
  Check(m^.psg.out_n > 0, 'psg samples');

  machine_destroy(m);
  if failures = 0 then WriteLn('test_video: ALL PASS');
  if failures <> 0 then Halt(1);
end.
