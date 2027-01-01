{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_ikbd.pas — 6850 ACIA + IKBD protocol.  Ported from src/ikbd.c. }
unit st_ikbd;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys, st_mfp;

procedure ikbd_reset(m: PMachine);
procedure ikbd_write(m: PMachine; a: LongWord; v: Byte);
function  ikbd_read(m: PMachine; a: LongWord): Byte;
procedure ikbd_tick(m: PMachine);
procedure ikbd_advance(m: PMachine; cpu_cycles: QWord);
procedure ikbd_key(m: PMachine; scancode: Byte; pressed: Integer);
procedure ikbd_mouse_move(m: PMachine; dx, dy: Integer);
procedure ikbd_mouse_button(m: PMachine; button: Integer; pressed: Integer);
procedure ikbd_joystick(m: PMachine; joy, mask, buttons: Integer);

implementation

procedure ikbd_reset(m: PMachine);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  FillChar(k^, SizeOf(k^), 0);
  k^.ctrl := $16;
  k^.status := $02;
  k^.abs_max_x := 319; k^.abs_max_y := 199;
end;

procedure ikbd_push_rx(m: PMachine; b: Byte);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  if k^.rx_n < IKBD_BUF then
  begin
    k^.rx_buf[k^.rx_n] := b;
    Inc(k^.rx_n);
  end;
  k^.status := k^.status or $01;
  if (k^.ctrl and $80) <> 0 then
  begin
    k^.irq := 1;
    mfp_set_gpip(m, 4, 1);
  end;
end;

procedure ikbd_report_mouse(m: PMachine);
var
  k: PIkbd;
  h: Byte;
begin
  k := @m^.ikbd;
  if k^.abs_mode <> 0 then
    ikbd_push_rx(m, $F6 + 2);
  h := $F8;
  if (k^.mouse_buttons and 1) <> 0 then h := h or $02;
  if (k^.mouse_buttons and 2) <> 0 then h := h or $01;
  ikbd_push_rx(m, h);
  ikbd_push_rx(m, Byte(k^.mouse_x));
  ikbd_push_rx(m, Byte(k^.mouse_y));
  k^.mouse_x := 0; k^.mouse_y := 0;
end;

procedure ikbd_report_joy(m: PMachine);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  ikbd_push_rx(m, $FC + 0);
  ikbd_push_rx(m, Byte(k^.joy[0] or (Ord(k^.joy_buttons[0] <> 0) shl 7)));
  ikbd_push_rx(m, $FC + 1);
  ikbd_push_rx(m, Byte(k^.joy[1] or (Ord(k^.joy_buttons[1] <> 0) shl 7)));
end;

procedure ikbd_command(m: PMachine; b: Byte);
var
  k: PIkbd;
  i: Integer;
begin
  k := @m^.ikbd;
  case b of
    $07: begin k^.abs_mode := 0; ikbd_report_joy(m); end;
    $08: k^.abs_mode := 0;
    $09: begin k^.abs_mode := 0; ikbd_report_mouse(m); end;
    $0A: ;
    $12: k^.abs_mode := 1;
    $14: ikbd_report_joy(m);
    $16: begin
      ikbd_push_rx(m, $F6);
      for i := 0 to 7 do ikbd_push_rx(m, 0);
      ikbd_report_joy(m);
    end;
    $1A: ;
    $1C: ikbd_push_rx(m, $F6);
  end;
end;

procedure ikbd_host_write(m: PMachine; b: Byte);
begin
  ikbd_command(m, b);
end;

procedure ikbd_write(m: PMachine; a: LongWord; v: Byte);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  if a = $FFFC00 then
  begin
    k^.ctrl := v;
    if (v and 3) = 3 then ikbd_reset(m);
    Exit;
  end;
  if a = $FFFC02 then begin ikbd_host_write(m, v); Exit; end;
end;

function ikbd_read(m: PMachine; a: LongWord): Byte;
var
  k: PIkbd;
  b: Byte;
  i: Integer;
begin
  k := @m^.ikbd;
  if a = $FFFC00 then Exit(k^.status); { 6850: reads return STATUS }
  if a = $FFFC02 then
  begin
    b := $FF;
    if k^.rx_n > 0 then
    begin
      b := k^.rx_buf[0];
      for i := 1 to k^.rx_n - 1 do
        k^.rx_buf[i - 1] := k^.rx_buf[i];
      Dec(k^.rx_n);
      if k^.rx_n = 0 then
      begin
        k^.status := k^.status and (not $01);
        k^.irq := 0;
        mfp_set_gpip(m, 4, 0);
      end;
    end;
    Exit(b);
  end;
  if a = $FFFC04 then Exit($FF);
  if a = $FFFC06 then Exit($02);
  Result := $FF;
end;

procedure ikbd_advance(m: PMachine; cpu_cycles: QWord);
begin
  ikbd_tick(m);
end;

procedure ikbd_tick(m: PMachine);
var
  k: PIkbd;
  sc: Byte;
  i: Integer;
begin
  k := @m^.ikbd;
  while k^.host_keys_n > 0 do
  begin
    sc := k^.host_keys[0];
    for i := 1 to k^.host_keys_n - 1 do
      k^.host_keys[i - 1] := k^.host_keys[i];
    Dec(k^.host_keys_n);
    ikbd_push_rx(m, sc);
  end;
end;

procedure ikbd_key(m: PMachine; scancode: Byte; pressed: Integer);
var
  k: PIkbd;
  b: Byte;
begin
  k := @m^.ikbd;
  if pressed <> 0 then b := scancode else b := scancode or $80;
  if k^.host_keys_n < 128 then
  begin
    k^.host_keys[k^.host_keys_n] := b;
    Inc(k^.host_keys_n);
  end;
end;

procedure ikbd_mouse_move(m: PMachine; dx, dy: Integer);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  Inc(k^.mouse_x, dx); Inc(k^.mouse_y, dy);
  if k^.abs_mode = 0 then
    ikbd_report_mouse(m);
end;

procedure ikbd_mouse_button(m: PMachine; button: Integer; pressed: Integer);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  if pressed <> 0 then k^.mouse_buttons := k^.mouse_buttons or (1 shl button)
  else k^.mouse_buttons := k^.mouse_buttons and (not (1 shl button));
  if k^.abs_mode = 0 then
    ikbd_report_mouse(m);
end;

procedure ikbd_joystick(m: PMachine; joy, mask, buttons: Integer);
var
  k: PIkbd;
begin
  k := @m^.ikbd;
  if (joy >= 0) and (joy < 2) then
  begin
    k^.joy[joy] := mask;
    k^.joy_buttons[joy] := buttons;
  end;
end;

end.
