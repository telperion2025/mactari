{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm_expr.pas — expression evaluation (recursive descent, PChar level).
  Ported from tools/asm68k/src/expr.c }
unit asm_expr;

{$mode objfpc}{$H+}

interface

uses
  SysUtils, asm_types, asm_symtab;

function expr_eval(ctx: PExprCtx; const s: string; out err: string): Int64;
function expr_eval_x(ctx: PExprCtx; const s: string; out ev: ExprVal; out err: string): Int64;
function is_pure_literal(const s: string): Boolean;

implementation

type
  TParser = record
    ctx: PExprCtx;
    p: PChar;
    err: string;
  end;

procedure skip_ws(var p: TParser);
begin
  while (p.p^ = ' ') or (p.p^ = #9) do
    Inc(p.p);
end;

function parse_bor(var p: TParser): Int64; forward;

function lookup_sym(var p: TParser; start: PChar; len: Integer): Int64;
var
  buf: string;
  s: PSymbol;
begin
  if (len <= 0) or (len >= 128) then
  begin
    p.err := 'identifier too long';
    Exit(0);
  end;
  SetString(buf, start, len);
  Inc(p.ctx^.n_syms);
  s := nil;
  if p.ctx^.cur <> nil then
    s := symtab_lookup(p.ctx^.cur, buf);
  if ((s = nil) or (s^.defined = 0)) and (p.ctx^.prev <> nil) then
    s := symtab_lookup(p.ctx^.prev, buf);
  if (s = nil) or (s^.defined = 0) then
  begin
    p.ctx^.undefined := 1;
    Exit(0);
  end;
  Result := s^.value;
end;

function isxdigit(c: Char): Boolean;
begin
  Result := ((c >= '0') and (c <= '9')) or ((c >= 'a') and (c <= 'f')) or
            ((c >= 'A') and (c <= 'F'));
end;

function isdigit_(c: Char): Boolean;
begin
  Result := (c >= '0') and (c <= '9');
end;

function isalpha_(c: Char): Boolean;
begin
  Result := ((c >= 'a') and (c <= 'z')) or ((c >= 'A') and (c <= 'Z'));
end;

function isalnum_(c: Char): Boolean;
begin
  Result := isalpha_(c) or isdigit_(c);
end;

function hexval(d: Char): Int64;
begin
  if isdigit_(d) then Result := Ord(d) - Ord('0')
  else if (d >= 'A') and (d <= 'F') then Result := Ord(d) - Ord('A') + 10
  else Result := Ord(d) - Ord('a') + 10;
end;

function parse_primary(var p: TParser): Int64;
var
  c: Char;
  v: Int64;
  n: Integer;
  start: PChar;
begin
  skip_ws(p);
  c := p.p^;
  if c = '(' then
  begin
    Inc(p.p);
    v := parse_bor(p);
    skip_ws(p);
    if p.p^ <> ')' then
    begin
      if p.err = '' then p.err := 'expected '')''';
      Exit(0);
    end;
    Inc(p.p);
    Exit(v);
  end;
  if c = '$' then
  begin
    Inc(p.p);
    v := 0; n := 0;
    while isxdigit(p.p^) do
    begin
      v := v * 16 + hexval(p.p^);
      Inc(p.p);
      Inc(n);
    end;
    if n = 0 then begin p.err := 'bad hexadecimal literal'; Exit(0); end;
    Exit(v);
  end;
  if c = '%' then
  begin
    Inc(p.p);
    v := 0; n := 0;
    while (p.p^ = '0') or (p.p^ = '1') do
    begin
      v := v * 2 + (Ord(p.p^) - Ord('0'));
      Inc(p.p);
      Inc(n);
    end;
    if n = 0 then begin p.err := 'bad binary literal'; Exit(0); end;
    Exit(v);
  end;
  if (c = '0') and ((p.p[1] = 'x') or (p.p[1] = 'X')) then
  begin
    Inc(p.p, 2);
    v := 0; n := 0;
    while isxdigit(p.p^) do
    begin
      v := v * 16 + hexval(p.p^);
      Inc(p.p);
      Inc(n);
    end;
    if n = 0 then begin p.err := 'bad hexadecimal literal'; Exit(0); end;
    Exit(v);
  end;
  if isdigit_(c) then
  begin
    v := 0;
    while isdigit_(p.p^) do
    begin
      v := v * 10 + (Ord(p.p^) - Ord('0'));
      Inc(p.p);
    end;
    Exit(v);
  end;
  if c = '''' then
  begin
    Inc(p.p);
    if p.p^ = #0 then begin p.err := 'bad character constant'; Exit(0); end;
    v := Byte(p.p^);
    Inc(p.p);
    if p.p^ <> '''' then begin p.err := 'bad character constant'; Exit(0); end;
    Inc(p.p);
    Exit(v);
  end;
  if c = '*' then
  begin
    Inc(p.p);
    Exit(Int64(p.ctx^.pc));
  end;
  if isalpha_(c) or (c = '_') or (c = '.') then
  begin
    start := p.p;
    while isalnum_(p.p^) or (p.p^ = '_') or (p.p^ = '.') do
      Inc(p.p);
    Exit(lookup_sym(p, start, p.p - start));
  end;
  if p.err = '' then
    p.err := 'expected a number, symbol, ''*'' or ''(''';
  Result := 0;
end;

function parse_unary(var p: TParser): Int64;
begin
  skip_ws(p);
  if p.p^ = '-' then begin Inc(p.p); Exit(-parse_unary(p)); end;
  if p.p^ = '+' then begin Inc(p.p); Exit(parse_unary(p)); end;
  if p.p^ = '~' then begin Inc(p.p); Exit(not parse_unary(p)); end;
  Result := parse_primary(p);
end;

function parse_mult(var p: TParser): Int64;
var
  v, r: Int64;
  op: Char;
begin
  v := parse_unary(p);
  while True do
  begin
    skip_ws(p);
    op := p.p^;
    if (op <> '*') and (op <> '/') and (op <> '%') then Exit(v);
    Inc(p.p);
    r := parse_unary(p);
    if p.err <> '' then Exit(0);
    if op = '*' then v := v * r
    else
    begin
      if r = 0 then begin p.err := 'division by zero'; Exit(0); end;
      if op = '/' then v := v div r else v := v mod r;
    end;
  end;
end;

function parse_add(var p: TParser): Int64;
var
  v, r: Int64;
  op: Char;
begin
  v := parse_mult(p);
  while True do
  begin
    skip_ws(p);
    op := p.p^;
    if (op <> '+') and (op <> '-') then Exit(v);
    Inc(p.p);
    r := parse_mult(p);
    if p.err <> '' then Exit(0);
    if op = '+' then v := v + r else v := v - r;
  end;
end;

function parse_shift(var p: TParser): Int64;
var
  v, r: Int64;
begin
  v := parse_add(p);
  while True do
  begin
    skip_ws(p);
    if (p.p[0] = '<') and (p.p[1] = '<') then
    begin
      Inc(p.p, 2);
      r := parse_add(p);
      if p.err <> '' then Exit(0);
      v := v shl r;
    end
    else if (p.p[0] = '>') and (p.p[1] = '>') then
    begin
      Inc(p.p, 2);
      r := parse_add(p);
      if p.err <> '' then Exit(0);
      v := v shr r;
    end
    else
      Exit(v);
  end;
end;

function parse_band(var p: TParser): Int64;
var
  v, r: Int64;
begin
  v := parse_shift(p);
  while True do
  begin
    skip_ws(p);
    if p.p^ <> '&' then Exit(v);
    Inc(p.p);
    r := parse_shift(p);
    if p.err <> '' then Exit(0);
    v := v and r;
  end;
end;

function parse_bxor(var p: TParser): Int64;
var
  v, r: Int64;
begin
  v := parse_band(p);
  while True do
  begin
    skip_ws(p);
    if p.p^ <> '^' then Exit(v);
    Inc(p.p);
    r := parse_band(p);
    if p.err <> '' then Exit(0);
    v := v xor r;
  end;
end;

function parse_bor(var p: TParser): Int64;
var
  v, r: Int64;
begin
  v := parse_bxor(p);
  while True do
  begin
    skip_ws(p);
    if p.p^ <> '|' then Exit(v);
    Inc(p.p);
    r := parse_bxor(p);
    if p.err <> '' then Exit(0);
    v := v or r;
  end;
end;

function expr_eval(ctx: PExprCtx; const s: string; out err: string): Int64;
var
  p: TParser;
begin
  p.ctx := ctx;
  p.p := PChar(s);
  p.err := '';
  ctx^.undefined := 0;
  ctx^.n_syms := 0;
  Result := parse_bor(p);
  skip_ws(p);
  if (p.err = '') and (p.p^ <> #0) then
    p.err := 'trailing characters in expression';
  err := p.err;
  if ctx^.undefined <> 0 then
    ctx^.any_undefined := 1;
  if p.err <> '' then Result := 0;
end;

{ ---------- relocatable expression evaluation ---------- }

function is_pure_literal(const s: string): Boolean;
var
  i: Integer;
  c: Char;
begin
  if s = '' then Exit(False);
  c := s[1];
  if not ((c = '$') or (c = '%') or (c = '''') or isdigit_(c)) then Exit(False);
  for i := 1 to Length(s) do
  begin
    c := s[i];
    if not (isalnum_(c) or (c = '''')) then Exit(False);
  end;
  Result := True;
end;

procedure xskip(var p: PChar);
begin
  while (p^ = ' ') or (p^ = #9) do
    Inc(p);
end;

function expr_eval_x(ctx: PExprCtx; const s: string; out ev: ExprVal; out err: string): Int64;
var
  p, istart, q: PChar;
  name: string;
  n: Integer;
  add: Int64;
  fast: Boolean;
  s2: Integer;
  e2: string;
  v: Int64;
  sym: PSymbol;
  e: string;
begin
  FillChar(ev, SizeOf(ev), 0);
  p := PChar(s);
  xskip(p);

  { fast path: IDENT ([+-] LITERAL)? }
  if isalpha_(p^) or (p^ = '_') or (p^ = '.') then
  begin
    istart := p;
    while isalnum_(p^) or (p^ = '_') or (p^ = '.') do
      Inc(p);
    n := p - istart;
    add := 0;
    fast := (n > 0) and (n < 128);
    if fast then
    begin
      SetString(name, istart, n);
      q := p;
      xskip(q);
      if (q^ = '+') or (q^ = '-') then
      begin
        if q^ = '-' then s2 := -1 else s2 := 1;
        Inc(q);
        xskip(q);
        if is_pure_literal(StrPas(q)) then
        begin
          v := expr_eval(ctx, StrPas(q), e2);
          if e2 = '' then
          begin
            add := s2 * v;
            Inc(q, StrLen(q));
            xskip(q);
          end
          else
            fast := False;
        end
        else
          fast := False;
      end;
      if fast and (q^ = #0) then
      begin
        sym := symtab_lookup(ctx^.cur, name);
        if ((sym = nil) or (sym^.defined = 0)) and (ctx^.prev <> nil) then
          sym := symtab_lookup(ctx^.prev, name);
        if sym = nil then
          sym := symtab_intern(ctx^.cur, name);
        ev.has_sym := 1;
        ev.sym := sym;
        ev.external := Ord(sym^.defined = 0);
        ev.addend := add;
        if sym^.defined <> 0 then ev.value := sym^.value + add
        else ev.value := add;
        err := '';
        Exit(ev.value);
      end;
    end;
  end;

  { general path }
  v := expr_eval(ctx, s, e);
  ev.value := v;
  if ctx^.n_syms > 0 then
  begin
    ev.has_sym := 1;
    ev.complex := 1;
    ev.external := ctx^.undefined;
  end;
  err := e;
  if e <> '' then Result := 0 else Result := v;
end;

end.
