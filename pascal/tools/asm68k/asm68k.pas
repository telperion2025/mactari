{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm68k.pas — line parser, directives, multi-pass fixpoint driver, .o68 writer.
  Ported from tools/asm68k/src/asm68k.c }
unit asm68k;

{$mode objfpc}{$H+}

interface

uses
  SysUtils, asm_types, o68, asm_symtab, asm_image, asm_expr, asm_encode;

procedure asm_init(var a: AsmState);
procedure asm_free(var a: AsmState);
function  asm_source(var a: AsmState; const source, filename: string): Integer;
function  asm_file(var a: AsmState; const path: string): Integer;
function  asm_write_bin(var a: AsmState; var f: File): Integer;
function  asm_write_obj(var a: AsmState; var f: File): Integer;
function  asm_symbol(a: PAsmState; const name: string): PSymbol;
function  asm_known_name(const name: string): Boolean;

implementation

const
  known_names: array[0..79] of string = (
    'nop', 'reset', 'rte', 'rts', 'rtr', 'trapv', 'illegal', 'stop', 'trap',
    'swap', 'ext', 'move', 'moveq', 'lea', 'jmp', 'jsr', 'addq', 'subq',
    'ori', 'andi', 'subi', 'addi', 'eori', 'cmpi',
    'add', 'adda', 'sub', 'suba', 'cmp', 'cmpa', 'and', 'or', 'eor',
    'negx', 'clr', 'neg', 'not', 'tst',
    'asl', 'asr', 'lsl', 'lsr', 'roxl', 'roxr', 'rol', 'ror',
    'movem', 'btst', 'bchg', 'bclr', 'bset',
    'abcd', 'sbcd', 'nbcd', 'addx', 'subx', 'cmpm', 'chk',
    'mulu', 'muls', 'divu', 'divs', 'exg', 'link', 'unlk', 'pea', 'tas',
    'org', 'dc', 'ds', 'dcb', 'even', 'end', 'section', 'align', 'cnop',
    'include', 'equ', 'xdef', 'xref'
  );

function asm_known_name(const name: string): Boolean;
var
  buf: string;
  dot: Integer;
  i: Integer;
begin
  buf := name;
  dot := Pos('.', buf);
  if dot > 0 then buf := Copy(buf, 1, dot - 1);
  for i := 0 to High(known_names) do
    if ci_eq(buf, known_names[i]) then Exit(True);
  Result := asm_pattern_mnemonic(buf);
end;

{ ---------- source line storage ---------- }
procedure clear_lines(var a: AsmState);
begin
  SetLength(a.text, 0);
  SetLength(a.file_, 0);
  SetLength(a.lineno, 0);
  a.nlines := 0;
  a.caplines := 0;
end;

procedure add_line(var a: AsmState; const fname: string; lineno: Integer; const text: string);
var
  cap: Integer;
begin
  if a.nlines >= a.caplines then
  begin
    if a.caplines = 0 then cap := 256 else cap := a.caplines * 2;
    SetLength(a.text, cap);
    SetLength(a.file_, cap);
    SetLength(a.lineno, cap);
    a.caplines := cap;
  end;
  a.text[a.nlines] := text;
  a.file_[a.nlines] := fname;
  a.lineno[a.nlines] := lineno;
  Inc(a.nlines);
end;

{ ---------- file reading with include expansion ---------- }
function resolve_path(var a: AsmState; const name, curfile: string): string;
var
  slash, i: Integer;
  f: File;
begin
  Result := '';
  if curfile <> '' then
  begin
    slash := 0;
    for i := Length(curfile) downto 1 do
      if curfile[i] = '/' then begin slash := i; Break; end;
    if slash > 0 then
    begin
      Result := Copy(curfile, 1, slash) + name;
      Assign(f, Result);
      {$I-} Reset(f, 1); {$I+}
      if IOResult = 0 then begin Close(f); Exit; end;
    end;
  end;
  Result := name;
  Assign(f, Result);
  {$I-} Reset(f, 1); {$I+}
  if IOResult = 0 then begin Close(f); Exit; end;
  if a.incdir <> '' then
  begin
    Result := a.incdir + '/' + name;
    Assign(f, Result);
    {$I-} Reset(f, 1); {$I+}
    if IOResult = 0 then begin Close(f); Exit; end;
  end;
  Result := '';
end;

function read_file_into(var a: AsmState; const path, curfile: string; depth: Integer): Integer;
var
  f: File;
  resolved: string;
  buf: array[0..1023] of Char;
  line: string;
  lineno: Integer;
  p: PChar;
  n, nr: Integer;
  q: PChar;
  b: Byte;
begin
  if depth > 8 then
  begin
    asm_error(@a, 'include nesting too deep at ''' + path + '''');
    Exit(-1);
  end;
  resolved := resolve_path(a, path, curfile);
  if resolved = '' then
  begin
    asm_error(@a, 'cannot open ''' + path + '''');
    Exit(-1);
  end;
  Assign(f, resolved);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    asm_error(@a, 'cannot open ''' + path + '''');
    Exit(-1);
  end;
  lineno := 0;
  while True do
  begin
    FillChar(buf[0], SizeOf(buf), 0);
    { fgets equivalent }
    n := 0;
    nr := 1;
    while n < 1023 do
    begin
      BlockRead(f, b, 1, nr);
      if (nr <> 1) or (b = 10) then Break;
      buf[n] := Char(b);
      Inc(n);
    end;
    if (n = 0) and (nr <> 1) then Break;
    buf[n] := #0;
    Inc(lineno);
    line := StrPas(@buf[0]);
    while (Length(line) > 0) and ((line[Length(line)] = #13) or (line[Length(line)] = #10)) do
      line := Copy(line, 1, Length(line) - 1);

    p := @buf[0];
    while (p^ = ' ') or (p^ = #9) do Inc(p);
    if (StrLIComp(p, 'include', 7) = 0) and ((p[7] = ' ') or (p[7] = #9)) then
    begin
      Inc(p, 7);
      while (p^ = ' ') or (p^ = #9) do Inc(p);
      if p^ = '"' then
      begin
        q := StrScan(p + 1, '"');
        if q <> nil then
        begin
          q^ := #0;
          a.cur_file := resolved;
          a.cur_line := lineno;
          if read_file_into(a, StrPas(p + 1), resolved, depth + 1) <> 0 then
          begin
            Close(f);
            Exit(-1);
          end;
          Continue;
        end;
      end;
      a.cur_file := resolved;
      a.cur_line := lineno;
      asm_error(@a, 'malformed include directive (expected include "file")');
      Close(f);
      Exit(-1);
    end;
    add_line(a, resolved, lineno, line);
    if nr <> 1 then Break;
  end;
  Close(f);
  Result := 0;
end;

{ ---------- line parsing ---------- }
procedure skip_ws(var p: PChar);
begin
  while (p^ = ' ') or (p^ = #9) do Inc(p);
end;

function parse_ident(p: PChar; out out_: string; outsz: Integer): PChar;
begin
  Result := nil;
  out_ := '';
  if not (((p^ >= 'a') and (p^ <= 'z')) or ((p^ >= 'A') and (p^ <= 'Z')) or (p^ = '_') or (p^ = '.')) then
    Exit;
  while (((p^ >= 'a') and (p^ <= 'z')) or ((p^ >= 'A') and (p^ <= 'Z')) or
         ((p^ >= '0') and (p^ <= '9')) or (p^ = '_') or (p^ = '.')) do
  begin
    if Length(out_) + 1 >= outsz then Exit(nil);
    out_ := out_ + p^;
    Inc(p);
  end;
  Result := p;
end;

function split_operands(const rest: string; out ops: array of string; maxops: Integer): Integer;
var
  buf: array[0..1023] of Char;
  p, start: PChar;
  n, depth: Integer;
  inq: Boolean;
  c: Char;
  endp: PChar;
begin
  StrPCopy(@buf[0], rest);
  p := @buf[0];
  skip_ws(p);
  if p^ = #0 then Exit(0);
  n := 0; depth := 0; inq := False;
  start := p;
  while True do
  begin
    c := p^;
    if c = '"' then inq := not inq
    else if not inq then
    begin
      if c = '(' then Inc(depth)
      else if c = ')' then Dec(depth)
      else if ((c = ',') and (depth = 0)) or (c = #0) then
      begin
        if n >= maxops then Exit(-1);
        endp := p;
        while (endp > start) and ((endp[-1] = ' ') or (endp[-1] = #9)) do Dec(endp);
        endp^ := #0;
        ops[n] := StrPas(start);
        Inc(n);
        if c = #0 then Break;
        Inc(p);
        skip_ws(p);
        start := p;
        Continue;
      end;
    end;
    if c = #0 then Break;
    Inc(p);
  end;
  Result := n;
end;

procedure define_label(var a: AsmState; const name: string);
var
  s: PSymbol;
begin
  s := symtab_intern(@a.cur, name);
  if s^.defined <> 0 then
  begin
    asm_error(@a, 'duplicate label ''' + name + '''');
    Exit;
  end;
  s^.value := a.pc;
  s^.defined := 1;
  if a.object_mode <> 0 then s^.section := a.cur_section
  else s^.section := O68_SEC_ABSOLUTE;
end;

procedure do_equ(var a: AsmState; const name: string; const expr: string);
var
  ev: ExprVal;
  err: string;
  v: Int64;
  s: PSymbol;
begin
  v := expr_eval_x(@a.ctx, expr, ev, err);
  if err <> '' then
  begin
    asm_error(@a, 'equ ' + name + ': ' + err);
    Exit;
  end;
  if (a.object_mode <> 0) and (ev.has_sym <> 0) and (ev.complex <> 0) then
  begin
    asm_error(@a, 'equ ' + name + ': complex symbol expression not supported in object mode');
    Exit;
  end;
  if (a.ctx.undefined <> 0) and (a.object_mode = 0) then
  begin
    if a.emit <> 0 then
      asm_error(@a, 'equ ' + name + ': undefined symbol in expression');
    Exit;
  end;
  s := symtab_intern(@a.cur, name);
  if s^.defined <> 0 then
  begin
    asm_error(@a, 'duplicate symbol ''' + name + '''');
    Exit;
  end;
  if (a.object_mode <> 0) and (ev.has_sym <> 0) then
  begin
    s^.defined := Ord(ev.external = 0);
    s^.value := ev.value;
    if ev.external <> 0 then s^.section := O68_SEC_IMPORT
    else s^.section := ev.sym^.section;
    s^.flags := ev.sym^.flags and O68_SYM_GLOBAL;
  end
  else
  begin
    s^.defined := 1;
    s^.value := v;
    s^.section := O68_SEC_ABSOLUTE;
  end;
end;

procedure do_org(var a: AsmState; const rest: string);
var
  ev: ExprVal;
  err: string;
  v: Int64;
begin
  v := expr_eval_x(@a.ctx, rest, ev, err);
  if err <> '' then begin asm_error(@a, 'org: ' + err); Exit; end;
  if a.ctx.undefined <> 0 then begin asm_error(@a, 'org: expression must be defined'); Exit; end;
  if (a.object_mode <> 0) and (ev.has_sym <> 0) then begin asm_error(@a, 'org: must be constant in object mode'); Exit; end;
  if (v < 0) or (v > $FFFFFF) then begin asm_error(@a, 'org: address out of range'); Exit; end;
  a.pc := LongWord(v);
end;

function dc_size(var a: AsmState; const suf, what: string): Integer;
begin
  if suf = '' then Exit(2);
  if ci_eq(suf, 'b') then Exit(1);
  if ci_eq(suf, 'w') then Exit(2);
  if ci_eq(suf, 'l') then Exit(4);
  asm_error(@a, what + ': bad suffix ''.' + suf + ''' (use .b, .w or .l)');
  Result := -1;
end;

procedure do_dc(var a: AsmState; const suf: string; const rest: string);
var
  size, nops, i: Integer;
  ops: array[0..31] of string;
  op: string;
  ev: ExprVal;
  err: string;
  v: Int64;
  tmp: TEA;
  k, n: Integer;
begin
  size := dc_size(a, suf, 'dc');
  if size < 0 then Exit;
  nops := split_operands(rest, ops, 32);
  if nops < 0 then begin asm_error(@a, 'dc: too many operands'); Exit; end;
  if nops = 0 then begin asm_error(@a, 'dc: expected at least one operand'); Exit; end;
  for i := 0 to nops - 1 do
  begin
    op := ops[i];
    if (size = 1) and (Length(op) > 0) and (op[1] = '"') then
    begin
      n := Length(op);
      if (n < 2) or (op[n] <> '"') then
      begin
        asm_error(@a, 'dc.b: unterminated string literal');
        Exit;
      end;
      for k := 2 to n - 1 do
        out8(@a, Byte(op[k]));
      Continue;
    end;
    v := expr_eval_x(@a.ctx, op, ev, err);
    if err <> '' then begin asm_error(@a, 'dc: ' + err); Exit; end;
    if (a.emit <> 0) and (a.ctx.undefined <> 0) and (a.object_mode = 0) then
    begin
      asm_error(@a, 'dc: undefined symbol in ''' + op + '''');
      Exit;
    end;
    if (a.object_mode <> 0) and (a.emit <> 0) and (ev.has_sym <> 0) and (ev.complex <> 0) then
    begin
      asm_error(@a, 'dc: complex symbol expression not supported in object mode');
      Exit;
    end;
    if size = 1 then
    begin
      if (a.object_mode <> 0) and (ev.has_sym <> 0) then
      begin
        asm_error(@a, 'dc.b: cannot relocate a byte value');
        Exit;
      end;
      if (a.emit <> 0) and ((v < -128) or (v > 255)) then
        asm_error(@a, 'dc.b: value out of byte range (' + IntToStr(v) + ')');
      out8(@a, Byte(v));
    end
    else if size = 2 then
    begin
      FillChar(tmp, SizeOf(tmp), 0);
      tmp.is_imm := 1; tmp.value := v; tmp.ev := ev;
      if (a.object_mode <> 0) and (a.emit <> 0) and (ev.has_sym <> 0) and (ev.complex = 0) then
        add_reloc(@a, R_ABS16, ev.sym, ev.addend);
      emit_imm(@a, @tmp, 2);
    end
    else
    begin
      if (a.object_mode <> 0) and (a.emit <> 0) and (ev.has_sym <> 0) and (ev.complex = 0) then
        add_reloc(@a, R_ABS32, ev.sym, ev.addend);
      out32(@a, LongWord(v));
    end;
  end;
end;

procedure do_dcb(var a: AsmState; const suf, rest: string);
var
  size, nops: Integer;
  ops: array[0..3] of string;
  evc, evv: ExprVal;
  err: string;
  count, value, v, bytes: Int64;
  i: Int64;
begin
  size := dc_size(a, suf, 'dcb');
  if size < 0 then Exit;
  nops := split_operands(rest, ops, 4);
  if (nops < 1) or (nops > 2) then begin asm_error(@a, 'dcb: expected count[,value]'); Exit; end;
  count := expr_eval_x(@a.ctx, ops[0], evc, err);
  if err <> '' then begin asm_error(@a, 'dcb: ' + err); Exit; end;
  if a.ctx.undefined <> 0 then begin asm_error(@a, 'dcb: count must be defined'); Exit; end;
  if (a.object_mode <> 0) and (evc.has_sym <> 0) then begin asm_error(@a, 'dcb: count must be constant in object mode'); Exit; end;
  if (count < 0) or (count > $1000000) then begin asm_error(@a, 'dcb: bad count ' + IntToStr(count)); Exit; end;
  value := 0;
  if nops = 2 then
  begin
    v := expr_eval_x(@a.ctx, ops[1], evv, err);
    if err <> '' then begin asm_error(@a, 'dcb: ' + err); Exit; end;
    if (a.emit <> 0) and (a.ctx.undefined <> 0) and (a.object_mode = 0) then
    begin
      asm_error(@a, 'dcb: undefined symbol in value');
      Exit;
    end;
    value := v;
  end;
  bytes := count * size;
  if (a.emit <> 0) and (a.object_mode <> 0) and (a.cur_section = O68_SEC_BSS) then
  begin
    Inc(a.pc, LongWord(bytes));
    Exit;
  end;
  if a.emit <> 0 then
  begin
    for i := 0 to count - 1 do
    begin
      if size = 1 then out8(@a, Byte(value))
      else if size = 2 then out16(@a, Word(value))
      else out32(@a, LongWord(value));
    end;
  end
  else
    Inc(a.pc, LongWord(bytes));
end;

procedure do_align(var a: AsmState; const rest: string);
var
  ev: ExprVal;
  err: string;
  n, pad: Int64;
begin
  n := expr_eval_x(@a.ctx, rest, ev, err);
  if err <> '' then begin asm_error(@a, 'align: ' + err); Exit; end;
  if a.ctx.undefined <> 0 then begin asm_error(@a, 'align: expression must be defined'); Exit; end;
  if (a.object_mode <> 0) and (ev.has_sym <> 0) then begin asm_error(@a, 'align: must be constant in object mode'); Exit; end;
  if (n < 1) or (n > 65536) then begin asm_error(@a, 'align: bad boundary ' + IntToStr(n)); Exit; end;
  if (Int64(a.pc) mod n) <> 0 then pad := n - (Int64(a.pc) mod n) else pad := 0;
  if (a.emit <> 0) and (a.object_mode <> 0) and (a.cur_section = O68_SEC_BSS) then
  begin
    Inc(a.pc, LongWord(pad));
    Exit;
  end;
  if a.emit <> 0 then
    while pad > 0 do begin out8(@a, 0); Dec(pad); end
  else
    Inc(a.pc, LongWord(pad));
end;

procedure do_cnop(var a: AsmState; const rest: string);
var
  ops: array[0..3] of string;
  nops: Integer;
  ev1, ev2: ExprVal;
  err: string;
  off, al, target, pad: Int64;
begin
  nops := split_operands(rest, ops, 4);
  if nops <> 2 then begin asm_error(@a, 'cnop: expected offset,align'); Exit; end;
  off := expr_eval_x(@a.ctx, ops[0], ev1, err);
  if err <> '' then begin asm_error(@a, 'cnop: ' + err); Exit; end;
  al := expr_eval_x(@a.ctx, ops[1], ev2, err);
  if err <> '' then begin asm_error(@a, 'cnop: ' + err); Exit; end;
  if a.ctx.undefined <> 0 then begin asm_error(@a, 'cnop: expressions must be defined'); Exit; end;
  if (a.object_mode <> 0) and ((ev1.has_sym <> 0) or (ev2.has_sym <> 0)) then
  begin
    asm_error(@a, 'cnop: must be constant in object mode');
    Exit;
  end;
  if (al < 1) or (al > 65536) then begin asm_error(@a, 'cnop: bad align ' + IntToStr(al)); Exit; end;
  if (a.object_mode <> 0) and (a.cur_section = O68_SEC_BSS) then
  begin
    asm_error(@a, 'cnop: not allowed in bss');
    Exit;
  end;
  target := Int64(a.pc) + off;
  if (target mod al) <> 0 then pad := al - (target mod al) else pad := 0;
  if (pad and 1) <> 0 then begin asm_error(@a, 'cnop: padding would be odd (' + IntToStr(pad) + ')'); Exit; end;
  if a.emit <> 0 then
    while pad > 0 do begin out16(@a, $4E71); Dec(pad, 2); end
  else
    Inc(a.pc, LongWord(pad));
end;

procedure do_ds(var a: AsmState; const suf, rest: string);
var
  size: Integer;
  ev: ExprVal;
  err: string;
  count, bytes: Int64;
  i: Int64;
begin
  size := dc_size(a, suf, 'ds');
  if size < 0 then Exit;
  count := expr_eval_x(@a.ctx, rest, ev, err);
  if err <> '' then begin asm_error(@a, 'ds: ' + err); Exit; end;
  if a.ctx.undefined <> 0 then begin asm_error(@a, 'ds: count must be defined'); Exit; end;
  if (a.object_mode <> 0) and (ev.has_sym <> 0) then begin asm_error(@a, 'ds: count must be constant in object mode'); Exit; end;
  if (count < 0) or (count > $1000000) then begin asm_error(@a, 'ds: bad count ' + IntToStr(count)); Exit; end;
  bytes := count * size;
  if (a.emit <> 0) and (a.object_mode <> 0) and (a.cur_section = O68_SEC_BSS) then
    Inc(a.pc, LongWord(bytes))
  else if a.emit <> 0 then
    for i := 0 to bytes - 1 do out8(@a, 0)
  else
    Inc(a.pc, LongWord(bytes));
end;

procedure do_mnemonic(var a: AsmState; const id, rest: string);
var
  base, suf: string;
  dot: Integer;
  ops: array[0..7] of string;
  nops: Integer;
  p: Integer;
  name: string;
  q: PChar;
  buf: array[0..1023] of Char;
  s: PSymbol;
begin
  base := id;
  suf := '';
  dot := Pos('.', base);
  if dot > 0 then
  begin
    suf := Copy(base, dot + 1, MaxInt);
    base := Copy(base, 1, dot - 1);
  end;

  if ci_eq(base, 'org')     then begin do_org(a, rest); Exit; end;
  if ci_eq(base, 'dc')      then begin do_dc(a, suf, rest); Exit; end;
  if ci_eq(base, 'ds')      then begin do_ds(a, suf, rest); Exit; end;
  if ci_eq(base, 'dcb')     then begin do_dcb(a, suf, rest); Exit; end;
  if ci_eq(base, 'even')    then begin if (a.pc and 1) <> 0 then out8(@a, 0); Exit; end;
  if ci_eq(base, 'end')     then begin a.ended := 1; Exit; end;
  if ci_eq(base, 'include') then begin asm_error(@a, 'malformed include directive'); Exit; end;
  if ci_eq(base, 'equ')     then begin asm_error(@a, 'equ requires a symbol name'); Exit; end;
  if ci_eq(base, 'align')   then begin do_align(a, rest); Exit; end;
  if ci_eq(base, 'cnop')    then begin do_cnop(a, rest); Exit; end;
  if ci_eq(base, 'section') then
  begin
    if a.object_mode = 0 then
    begin
      asm_error(@a, 'section requires -c (object mode)');
      Exit;
    end;
    if ci_eq(Trim(rest), 'text') then a.pending_section := O68_SEC_TEXT
    else if ci_eq(Trim(rest), 'data') then a.pending_section := O68_SEC_DATA
    else if ci_eq(Trim(rest), 'bss') then a.pending_section := O68_SEC_BSS
    else asm_error(@a, 'section: expected text, data or bss');
    Exit;
  end;
  if ci_eq(base, 'xdef') or ci_eq(base, 'xref') then
  begin
    StrPCopy(@buf[0], rest);
    p := 1;
    while p <= Length(rest) do
    begin
      while (p <= Length(rest)) and ((buf[p - 1] = ' ') or (buf[p - 1] = #9) or (buf[p - 1] = ',')) do Inc(p);
      if p > Length(rest) then Break;
      q := parse_ident(@buf[p - 1], name, 128);
      if q = nil then begin asm_error(@a, base + ': bad symbol name'); Exit; end;
      s := symtab_intern(@a.cur, name);
      if ci_eq(base, 'xdef') then s^.flags := s^.flags or O68_SYM_GLOBAL;
      p := (q - @buf[0]) + 1;
    end;
    Exit;
  end;

  nops := split_operands(rest, ops, 8);
  if nops < 0 then begin asm_error(@a, 'too many operands'); Exit; end;
  encode_instruction(@a, base, suf, ops, nops);
end;

procedure parse_line(var a: AsmState; const line_in: string);
var
  buf: array[0..1023] of Char;
  p, q, r, save: PChar;
  id, id2: string;
  inq: Boolean;
  i: Integer;
begin
  a.ctx.cur := @a.cur;
  if a.have_prev <> 0 then a.ctx.prev := @a.prev else a.ctx.prev := nil;
  a.ctx.pc := a.pc;
  a.ctx.emit := a.emit;
  a.ctx.undefined := 0;
  a.ctx.any_undefined := 0;

  StrPCopy(@buf[0], line_in);
  { strip comment (respecting string literals) }
  inq := False;
  p := @buf[0];
  while p^ <> #0 do
  begin
    if p^ = '"' then inq := not inq
    else if (p^ = ';') and (not inq) then
    begin
      p^ := #0;
      Break;
    end;
    Inc(p);
  end;

  p := @buf[0];
  skip_ws(p);
  if p^ = #0 then Exit;

  { label loop }
  while True do
  begin
    save := p;
    q := parse_ident(p, id, 128);
    if q = nil then
    begin
      asm_error(@a, 'syntax error');
      Exit;
    end;
    r := q;
    skip_ws(r);
    if r^ <> ':' then
    begin
      p := save;
      Break;
    end;
    define_label(a, id);
    Inc(r);
    skip_ws(r);
    p := r;
    if p^ = #0 then Exit;
  end;

  q := parse_ident(p, id, 128);
  if q = nil then
  begin
    asm_error(@a, 'syntax error');
    Exit;
  end;
  r := q;
  skip_ws(r);

  if r^ = '=' then
  begin
    Inc(r);
    do_equ(a, id, StrPas(r));
    Exit;
  end;

  q := parse_ident(r, id2, 128);
  if (q <> nil) and ci_eq(id2, 'equ') then
  begin
    skip_ws(q);
    do_equ(a, id, StrPas(q));
    Exit;
  end;

  if (r^ = #0) and (not asm_known_name(id)) then
  begin
    define_label(a, id);
    Exit;
  end;

  do_mnemonic(a, id, StrPas(r));
end;

{ ---------- pass driver ---------- }
function run_pass(var a: AsmState): Integer;
var
  err0, i, sec: Integer;
  pc0: LongWord;
  im: PImage;
  k, n: LongWord;
  addr: LongWord;
begin
  err0 := a.errors;
  a.ended := 0;
  a.cur_section := O68_SEC_TEXT;
  a.pending_section := -1;
  for i := 0 to 2 do a.sec_pc[i] := 0;
  a.pc := 0;
  for i := 0 to a.nlines - 1 do
  begin
    a.cur_file := a.file_[i];
    a.cur_line := a.lineno[i];
    if a.pending_section >= 0 then
    begin
      a.cur_section := a.pending_section;
      a.pending_section := -1;
    end;
    sec := a.cur_section;
    a.pc := a.sec_pc[sec];
    pc0 := a.pc;
    parse_line(a, a.text[i]);
    a.sec_pc[sec] := a.pc;

    if (a.emit <> 0) and a.listing_open then
    begin
      if a.object_mode <> 0 then im := @a.sec_img[a.cur_section]
      else im := @a.img;
      Write(a.listing, 'TDB'[a.cur_section + 1], ':', IntToHex(pc0, 6), ': ');
      if (a.pc >= pc0) and (a.pc - pc0 <= 64) then
      begin
        n := a.pc - pc0;
        for k := 0 to n - 1 do
        begin
          if k >= 12 then Break;
          addr := pc0 + k;
          if (im^.size <> 0) and (addr >= im^.base) and (addr < im^.base + im^.size) then
            Write(a.listing, IntToHex((im^.data + (addr - im^.base))^, 2), ' ')
          else
            Write(a.listing, '?? ');
        end;
        if n > 12 then Write(a.listing, '...');
      end;
      WriteLn(a.listing, #9, a.text[i]);
    end;
    if (a.emit <> 0) and (a.ctx.any_undefined <> 0) and (a.object_mode = 0) then
      asm_error(@a, 'undefined symbol');
    if a.ended <> 0 then Break;
    if a.errors - err0 > 50 then
    begin
      asm_error(@a, 'too many errors, stopping');
      Break;
    end;
  end;
  if a.errors > err0 then Result := -1 else Result := 0;
end;

function assemble_lines(var a: AsmState): Integer;
var
  diag: Boolean;
  iter, rc: Integer;
  converged: Boolean;
begin
  diag := a.diag_open;

  symtab_free(a.cur);  symtab_init(a.cur);
  symtab_free(a.prev); symtab_init(a.prev);
  a.have_prev := 0;
  a.emit := 0;

  if run_pass(a) <> 0 then Exit(-1);

  converged := False;
  for iter := 1 to 9 do
  begin
    symtab_free(a.prev);
    a.prev := a.cur;
    symtab_init(a.cur);
    a.have_prev := 1;
    a.diag_open := False;
    rc := run_pass(a);
    a.diag_open := diag;
    if rc <> 0 then Exit(-1);
    if symtab_equal(a.prev, a.cur) then
    begin
      converged := True;
      Break;
    end;
  end;
  if not converged then
  begin
    asm_error(@a, 'phase error: symbol values did not converge');
    Exit(-1);
  end;

  symtab_free(a.prev);
  a.prev := a.cur;
  symtab_init(a.cur);
  a.have_prev := 1;
  a.emit := 1;
  image_free(a.img);
  image_init(a.img);
  if run_pass(a) <> 0 then Exit(-1);

  if not symtab_equal(a.prev, a.cur) then
  begin
    asm_error(@a, 'phase error: symbols changed during emit pass');
    Exit(-1);
  end;
  Result := 0;
end;

{ ---------- public API ---------- }
procedure asm_init(var a: AsmState);
var
  i: Integer;
begin
  FillChar(a, SizeOf(a), 0);
  a.pending_section := -1;
  symtab_init(a.cur);
  symtab_init(a.prev);
  image_init(a.img);
  for i := 0 to 2 do image_init(a.sec_img[i]);
  a.diag := StdErr;
  a.diag_open := True;
end;

procedure asm_free(var a: AsmState);
var
  i: Integer;
begin
  clear_lines(a);
  symtab_free(a.cur);
  symtab_free(a.prev);
  image_free(a.img);
  for i := 0 to 2 do image_free(a.sec_img[i]);
  SetLength(a.relocs, 0);
  FillChar(a, SizeOf(a), 0);
end;

procedure reset_state(var a: AsmState);
var
  i: Integer;
begin
  clear_lines(a);
  a.errors := 0;
  a.warnings := 0;
  a.emit := 0;
  a.ended := 0;
  a.pc := 0;
  a.cur_section := O68_SEC_TEXT;
  a.pending_section := -1;
  for i := 0 to 2 do
  begin
    a.sec_pc[i] := 0;
    image_free(a.sec_img[i]);
    image_init(a.sec_img[i]);
  end;
  a.nrelocs := 0;
  image_free(a.img);
  image_init(a.img);
end;

function asm_source(var a: AsmState; const source, filename: string): Integer;
var
  p: PChar;
  lineno: Integer;
  nl: PChar;
  n, m: Integer;
  buf: array[0..1023] of Char;
  line: string;
begin
  reset_state(a);
  p := PChar(source);
  lineno := 1;
  while p^ <> #0 do
  begin
    nl := StrScan(p, #10);
    if nl <> nil then n := nl - p else n := StrLen(p);
    if n >= 1024 then n := 1023;
    Move(p^, buf[0], n);
    buf[n] := #0;
    line := StrPas(@buf[0]);
    m := Length(line);
    while (m > 0) and (line[m] = #13) do
    begin
      line := Copy(line, 1, m - 1);
      Dec(m);
    end;
    if filename <> '' then add_line(a, filename, lineno, line)
    else add_line(a, '?', lineno, line);
    Inc(lineno);
    if nl <> nil then Inc(p, n + 1) else Break;
  end;
  Result := assemble_lines(a);
end;

function asm_file(var a: AsmState; const path: string): Integer;
begin
  reset_state(a);
  a.cur_file := path;
  a.cur_line := 0;
  if read_file_into(a, path, '', 0) <> 0 then Exit(-1);
  Result := assemble_lines(a);
end;

function asm_write_bin(var a: AsmState; var f: File): Integer;
begin
  if a.object_mode <> 0 then
  begin
    WriteLn(StdErr, 'asm68k: internal: write_bin called in object mode');
    Exit(-1);
  end;
  if (a.img.size <> 0) then
    BlockWrite(f, a.img.data^, a.img.size);
  Result := 0;
end;

{ ---------- .o68 object writer ---------- }
procedure w16(var f: File; v: Word);
var
  b: array[0..1] of Byte;
begin
  b[0] := Byte(v shr 8);
  b[1] := Byte(v and $FF);
  BlockWrite(f, b[0], 2);
end;

procedure w32(var f: File; v: LongWord);
begin
  w16(f, Word(v shr 16));
  w16(f, Word(v and $FFFF));
end;

function asm_write_obj(var a: AsmState; var f: File): Integer;
var
  st: PSymTab;
  strs: array[0..65535] of Byte;
  strs_len: LongWord;
  sec_name_off: array[0..2] of LongWord;
  sec_names: array[0..2] of string;
  sym_off: array of LongWord;
  sym_name: array of string;
  nsyms: LongWord;
  i: Integer;
  idx: LongWord;
  s: PSymbol;
  n: LongWord;
  text_size, data_size, bss_size: LongWord;
  sec_tab_off, text_off, data_off: LongWord;
  sec_size: array[0..2] of LongWord;
  sec_dataoff: array[0..2] of LongWord;
  r: PReloc;
  symidx, k: LongWord;
  hdr: array[0..15] of Byte;
  b1: array[0..5] of Byte;
begin
  if a.object_mode = 0 then
  begin
    WriteLn(StdErr, 'asm68k: internal: write_obj called in flat mode');
    Exit(-1);
  end;
  st := @a.prev;

  sec_names[0] := 'text'; sec_names[1] := 'data'; sec_names[2] := 'bss';
  strs_len := 0;
  for i := 0 to 2 do
  begin
    sec_name_off[i] := strs_len;
    n := Length(sec_names[i]) + 1;
    if n > 1 then
      Move(sec_names[i][1], strs[strs_len], n - 1);
    strs[strs_len + n - 1] := 0;
    Inc(strs_len, n);
  end;

  SetLength(sym_off, st^.count + 1);
  SetLength(sym_name, st^.count + 1);
  nsyms := 0;
  for i := 0 to Integer(st^.cap) - 1 do
  begin
    s := @st^.slots[i];
    if s^.name = '' then Continue;
    sym_name[nsyms] := s^.name;
    sym_off[nsyms] := strs_len;
    n := Length(s^.name) + 1;
    if strs_len + n > 65536 then Exit(-1);
    if n > 1 then
      Move(s^.name[1], strs[strs_len], n - 1);
    strs[strs_len + n - 1] := 0;
    Inc(strs_len, n);
    Inc(nsyms);
  end;

  text_size := a.sec_img[O68_SEC_TEXT].size;
  data_size := a.sec_img[O68_SEC_DATA].size;
  bss_size  := a.sec_pc[O68_SEC_BSS];

  sec_tab_off := O68_HEADER_SIZE;
  text_off := sec_tab_off + 3 * O68_SECENTRY_SIZE;
  data_off := text_off + text_size;

  hdr[0] := Ord('O'); hdr[1] := Ord('6'); hdr[2] := Ord('8'); hdr[3] := 0;
  hdr[4] := 0; hdr[5] := O68_VERSION;
  hdr[6] := 0; hdr[7] := 3;
  hdr[8] := Byte(nsyms shr 24); hdr[9] := Byte(nsyms shr 16);
  hdr[10] := Byte(nsyms shr 8); hdr[11] := Byte(nsyms);
  hdr[12] := Byte(a.nrelocs shr 24); hdr[13] := Byte(a.nrelocs shr 16);
  hdr[14] := Byte(a.nrelocs shr 8); hdr[15] := Byte(a.nrelocs);
  BlockWrite(f, hdr[0], 16);

  sec_size[0] := text_size; sec_size[1] := data_size; sec_size[2] := bss_size;
  sec_dataoff[0] := text_off; sec_dataoff[1] := data_off; sec_dataoff[2] := 0;
  for i := 0 to 2 do
  begin
    w32(f, sec_name_off[i]);
    w32(f, sec_dataoff[i]);
    w32(f, sec_size[i]);
    w32(f, 2);
  end;

  if text_size <> 0 then BlockWrite(f, a.sec_img[O68_SEC_TEXT].data^, text_size);
  if data_size <> 0 then BlockWrite(f, a.sec_img[O68_SEC_DATA].data^, data_size);

  idx := 0;
  for i := 0 to Integer(st^.cap) - 1 do
  begin
    s := @st^.slots[i];
    if s^.name = '' then Continue;
    w32(f, sym_off[idx]);
    if s^.defined <> 0 then w32(f, LongWord(s^.value)) else w32(f, 0);
    if s^.defined <> 0 then b1[0] := Byte(s^.section) else b1[0] := O68_SEC_IMPORT;
    b1[1] := Byte(s^.flags);
    b1[2] := 0; b1[3] := 0;
    BlockWrite(f, b1[0], 4);
    Inc(idx);
  end;

  for i := 0 to a.nrelocs - 1 do
  begin
    if i > High(a.relocs) then Break;
    r := @a.relocs[i];
    symidx := $FFFF;
    for k := 0 to nsyms - 1 do
      if sym_name[k] = r^.sym then
      begin
        symidx := k;
        Break;
      end;
    if symidx = $FFFF then
    begin
      WriteLn(StdErr, 'asm68k: internal: reloc symbol ''' + r^.sym + ''' not in table');
      Exit(-1);
    end;
    w32(f, r^.offset);
    b1[0] := Byte(r^.section);
    b1[1] := Byte(r^.type_);
    b1[2] := Byte(symidx shr 8);
    b1[3] := Byte(symidx and $FF);
    BlockWrite(f, b1[0], 4);
    w32(f, LongWord(r^.addend));
  end;

  BlockWrite(f, strs[0], strs_len);
  Result := 0;
end;

function asm_symbol(a: PAsmState; const name: string): PSymbol;
var
  s: PSymbol;
begin
  s := symtab_lookup(@a^.prev, name);
  if (s = nil) or (s^.defined = 0) then
    s := symtab_lookup(@a^.cur, name);
  Result := s;
end;

end.
