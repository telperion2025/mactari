{ asm_encode.pas — effective-address parsing and instruction encoding.
  Ported from tools/asm68k/src/encode.c }
unit asm_encode;

{$mode objfpc}{$H+}

interface

uses
  asm_types, o68;

procedure asm_error(a: PAsmState; const msg: string);
function  ci_eq(const a, b: string): Boolean;

procedure out8(a: PAsmState; v: Byte);
procedure out16(a: PAsmState; v: Word);
procedure out32(a: PAsmState; v: LongWord);
procedure add_reloc(a: PAsmState; rtype: Integer; symp: PSymbol; raddend: Int64);
procedure emit_imm(a: PAsmState; e: PTEA; size: Integer);

function  parse_ea(a: PAsmState; const operand: string; out e: TEA): Integer;
procedure ea_emit(a: PAsmState; e: PTEA; imm_size: Integer);

function  ea_is_control(e: PTEA): Boolean;
function  ea_is_data(e: PTEA): Boolean;
function  ea_is_data_alterable(e: PTEA): Boolean;
function  ea_is_memory_alterable(e: PTEA): Boolean;

function  encode_instruction(a: PAsmState; const mn, suffix: string;
                              ops: array of string; nops: Integer): Integer;
function  asm_pattern_mnemonic(const mn: string): Boolean;

implementation

uses
  SysUtils, asm_symtab, asm_image, asm_expr;

procedure asm_error(a: PAsmState; const msg: string);
begin
  a^.errmsg := msg;
  Inc(a^.errors);
  if a^.diag_open then
    WriteLn(a^.diag, a^.cur_file + ':' + IntToStr(a^.cur_line) + ': error: ' + msg);
end;

function ci_eq(const a, b: string): Boolean;
begin
  Result := AnsiLowerCase(a) = AnsiLowerCase(b);
end;

{ ---------- output helpers ---------- }
procedure out8(a: PAsmState; v: Byte);
begin
  if a^.emit <> 0 then
  begin
    if a^.object_mode <> 0 then
      image_put8(@a^.sec_img[a^.cur_section], a^.pc, v)
    else
      image_put8(@a^.img, a^.pc, v);
  end;
  Inc(a^.pc);
end;

procedure out16(a: PAsmState; v: Word);
begin
  out8(a, Byte(v shr 8));
  out8(a, Byte(v and $FF));
end;

procedure out32(a: PAsmState; v: LongWord);
begin
  out16(a, Word(v shr 16));
  out16(a, Word(v and $FFFF));
end;

{ ---------- relocations ---------- }
procedure add_reloc(a: PAsmState; rtype: Integer; symp: PSymbol; raddend: Int64);
var
  cap: Integer;
begin
  if (a^.object_mode = 0) or (a^.emit = 0) or (symp = nil) then Exit;
  if a^.nrelocs >= a^.caprelocs then
  begin
    if a^.caprelocs = 0 then cap := 32 else cap := a^.caprelocs * 2;
    SetLength(a^.relocs, cap);
    a^.caprelocs := cap;
  end;
  with a^.relocs[a^.nrelocs] do
  begin
    section := a^.cur_section;
    offset := a^.pc;
    type_ := rtype;
    sym := symp^.name;
    addend := raddend;
  end;
  Inc(a^.nrelocs);
end;

function ev_ok(a: PAsmState; ev: PExprVal): Boolean;
begin
  if (a^.object_mode <> 0) and (ev^.has_sym <> 0) and (ev^.complex <> 0) then
  begin
    asm_error(a, 'complex symbol expression not supported in object mode');
    Exit(False);
  end;
  Result := True;
end;

function pcrel_resolved(a: PAsmState; ev: PExprVal): Boolean;
begin
  Result := (a^.object_mode = 0) or (ev^.has_sym = 0) or
            ((ev^.sym^.defined <> 0) and (ev^.sym^.section = a^.cur_section));
end;

procedure emit_imm(a: PAsmState; e: PTEA; size: Integer);
var
  ev: PExprVal;
  v: Int64;
begin
  ev := @e^.ev;
  if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) and (ev^.complex = 0) then
  begin
    if size = 4 then add_reloc(a, R_ABS32, ev^.sym, ev^.addend)
    else if size = 2 then add_reloc(a, R_ABS16, ev^.sym, ev^.addend)
    else asm_error(a, 'cannot relocate a byte immediate');
  end;
  if a^.emit <> 0 then
  begin
    v := e^.value;
    if (size = 1) and ((v < -128) or (v > 255)) then
      asm_error(a, 'byte immediate out of range (' + IntToStr(v) + ')')
    else if (size = 2) and ((v < -32768) or (v > 65535)) then
      asm_error(a, 'word immediate out of range (' + IntToStr(v) + ')')
    else if (size = 4) and ((v < -2147483648) or (v > 4294967295)) then
      asm_error(a, 'long immediate out of range (' + IntToStr(v) + ')');
  end;
  if size = 4 then out32(a, LongWord(e^.value))
  else out16(a, Word(e^.value));
end;

{ ---------- TEA category predicates ---------- }
function ea_is_control(e: PTEA): Boolean;
begin
  if (e^.mode = 2) or (e^.mode = 5) or (e^.mode = 6) then Exit(True);
  if (e^.mode = 7) and (e^.reg <= 3) then Exit(True);
  Result := False;
end;

function ea_is_data(e: PTEA): Boolean;
begin
  if e^.mode <= 6 then Exit(True);
  if (e^.mode = 7) and (e^.reg <= 4) then Exit(True);
  Result := False;
end;

function ea_is_data_alterable(e: PTEA): Boolean;
begin
  if e^.mode = 0 then Exit(True);
  if (e^.mode >= 2) and (e^.mode <= 6) then Exit(True);
  if (e^.mode = 7) and ((e^.reg = 0) or (e^.reg = 1)) then Exit(True);
  Result := False;
end;

function ea_is_memory_alterable(e: PTEA): Boolean;
begin
  if (e^.mode >= 2) and (e^.mode <= 6) then Exit(True);
  if (e^.mode = 7) and ((e^.reg = 0) or (e^.reg = 1)) then Exit(True);
  Result := False;
end;

{ ---------- operand parsing (PChar, 0-based like the C) ---------- }
procedure skip_ws(var p: PChar);
begin
  while (p^ = ' ') or (p^ = #9) do
    Inc(p);
end;

function fits_abs_w(v: Int64): Boolean;
begin
  Result := v = Int64(SmallInt(v and $FFFF));
end;

function parse_regname(const s: string; var is_addr: Boolean): Integer;
begin
  is_addr := False;
  if (Length(s) = 2) and ((s[1] = 'd') or (s[1] = 'D')) and (s[2] >= '0') and (s[2] <= '7') then
  begin
    is_addr := False;
    Exit(Ord(s[2]) - Ord('0'));
  end;
  if (Length(s) = 2) and ((s[1] = 'a') or (s[1] = 'A')) and (s[2] >= '0') and (s[2] <= '7') then
  begin
    is_addr := True;
    Exit(Ord(s[2]) - Ord('0'));
  end;
  if ci_eq(s, 'sp') then
  begin
    is_addr := True;
    Exit(7);
  end;
  Result := -1;
end;

function parse_index(a: PAsmState; const s: string; e: PTEA): Integer;
var
  buf: string;
  dot: Integer;
  r: Integer;
  is_addr: Boolean;
begin
  buf := s;
  e^.idx_long := 0;
  dot := Pos('.', buf);
  if dot > 0 then
  begin
    if ci_eq(Copy(buf, dot + 1, MaxInt), 'w') then e^.idx_long := 0
    else if ci_eq(Copy(buf, dot + 1, MaxInt), 'l') then e^.idx_long := 1
    else
    begin
      asm_error(a, 'bad index size ''.' + Copy(buf, dot + 1, MaxInt) + ''' (use .w or .l)');
      Exit(-1);
    end;
    buf := Copy(buf, 1, dot - 1);
  end;
  r := parse_regname(buf, is_addr);
  if r < 0 then
  begin
    asm_error(a, 'bad index register ''' + buf + '''');
    Exit(-1);
  end;
  e^.has_index := 1;
  e^.idx_reg := r;
  e^.idx_is_addr := Ord(is_addr);
  Result := 0;
end;

function parse_base(a: PAsmState; inside: PChar; out is_pc: Boolean; out base_reg: Integer; e: PTEA): Integer;
var
  comma, b: PChar;
  index: PChar;
  r: Integer;
  is_addr: Boolean;
  s: string;
begin
  is_pc := False;
  base_reg := 0;
  comma := StrScan(inside, ',');
  if comma <> nil then
  begin
    index := comma + 1;
    comma^ := #0;
  end
  else
    index := nil;
  b := inside;
  skip_ws(b);
  { trim trailing ws of base }
  while (b^ <> #0) do
    Inc(b);
  Dec(b);
  while (b >= inside) and ((b^ = ' ') or (b^ = #9)) do
  begin
    b^ := #0;
    Dec(b);
  end;
  if index <> nil then
  begin
    skip_ws(index);
    while (index^ <> #0) do Inc(index);
    Dec(index);
    while (index >= comma + 1) and ((index^ = ' ') or (index^ = #9)) do
    begin
      index^ := #0;
      Dec(index);
    end;
    { restore for parse_index: rebuild string }
    if parse_index(a, StrPas(comma + 1), e) <> 0 then Exit(-1);
  end;
  s := StrPas(inside);
  { trim leading already done via skip_ws on b — but s is from inside; recompute }
  b := inside;
  skip_ws(b);
  s := StrPas(b);
  if ci_eq(s, 'pc') then
  begin
    is_pc := True;
  end
  else
  begin
    r := parse_regname(s, is_addr);
    if (r < 0) or (not is_addr) then
    begin
      asm_error(a, 'bad base register ''' + s + ''' (expected a0-a7, sp or pc)');
      Exit(-1);
    end;
    base_reg := r;
  end;
  Result := 0;
end;

function parse_ea(a: PAsmState; const operand: string; out e: TEA): Integer;
var
  ctx: PExprCtx;
  buf: array[0..255] of Char;
  len: Integer;
  p: PChar;
  err: string;
  r: Integer;
  is_addr: Boolean;
  lp: PChar;
  inside: array[0..127] of Char;
  probe: array[0..127] of Char;
  ilen: Integer;
  is_pc: Boolean;
  base_reg: Integer;
  b: PChar;
  comma: PChar;
  ok: Boolean;
  ia: Boolean;
begin
  FillChar(e, SizeOf(e), 0);
  ctx := @a^.ctx;

  p := PChar(operand);
  while (p^ = ' ') or (p^ = #9) do Inc(p);
  len := StrLen(p);
  while (len > 0) and ((p[len - 1] = ' ') or (p[len - 1] = #9)) do Dec(len);
  if len = 0 then begin asm_error(a, 'empty operand'); Exit(-1); end;
  if len >= 256 then begin asm_error(a, 'operand too long'); Exit(-1); end;
  Move(p^, buf[0], len);
  buf[len] := #0;

  { immediate }
  if buf[0] = '#' then
  begin
    e.value := expr_eval_x(ctx, StrPas(@buf[1]), e.ev, err);
    if err <> '' then begin asm_error(a, 'immediate: ' + err); Exit(-1); end;
    e.mode := 7; e.reg := 4; e.is_imm := 1;
    e.undefined := ctx^.undefined;
    Exit(0);
  end;

  { register direct }
  r := parse_regname(StrPas(@buf[0]), is_addr);
  if r >= 0 then
  begin
    if is_addr then e.mode := 1 else e.mode := 0;
    e.reg := r;
    Exit(0);
  end;

  { -(An) / -(sp) }
  if (buf[0] = '-') and (buf[1] = '(') then
  begin
    if ((buf[2] = 'a') or (buf[2] = 'A')) and (buf[3] >= '0') and (buf[3] <= '7') and
       (buf[4] = ')') and (buf[5] = #0) then
    begin
      e.mode := 4; e.reg := Ord(buf[3]) - Ord('0');
      Exit(0);
    end;
    if ((buf[2] = 's') or (buf[2] = 'S')) and ((buf[3] = 'p') or (buf[3] = 'P')) and
       (buf[4] = ')') and (buf[5] = #0) then
    begin
      e.mode := 4; e.reg := 7;
      Exit(0);
    end;
    asm_error(a, 'bad operand ''' + StrPas(@buf[0]) + ''' (expected -(aN))');
    Exit(-1);
  end;

  { (An) / (An)+ / (sp) / (sp)+ }
  if (buf[0] = '(') and ((buf[1] = 'a') or (buf[1] = 'A')) and
     (buf[2] >= '0') and (buf[2] <= '7') then
  begin
    if (buf[3] = ')') and (buf[4] = #0) then
    begin
      e.mode := 2; e.reg := Ord(buf[2]) - Ord('0');
      Exit(0);
    end;
    if (buf[3] = ')') and (buf[4] = '+') and (buf[5] = #0) then
    begin
      e.mode := 3; e.reg := Ord(buf[2]) - Ord('0');
      Exit(0);
    end;
  end;
  if (buf[0] = '(') and ((buf[1] = 's') or (buf[1] = 'S')) and
     ((buf[2] = 'p') or (buf[2] = 'P')) then
  begin
    if (buf[3] = ')') and (buf[4] = #0) then begin e.mode := 2; e.reg := 7; Exit(0); end;
    if (buf[3] = ')') and (buf[4] = '+') and (buf[5] = #0) then begin e.mode := 3; e.reg := 7; Exit(0); end;
  end;

  { general form: expr(base[,index]) — find the last '(' }
  lp := StrRScan(@buf[0], '(');
  if (lp <> nil) and (buf[len - 1] = ')') then
  begin
    ilen := (buf + len - 1) - lp - 1;
    if ilen < 128 then
    begin
      Move((lp + 1)^, inside[0], ilen);
      inside[ilen] := #0;
      Move(inside[0], probe[0], ilen + 1);
      comma := StrScan(@probe[0], ',');
      if comma <> nil then comma^ := #0;
      b := @probe[0];
      skip_ws(b);
      while (b^ <> #0) do Inc(b);
      Dec(b);
      while (b >= @probe[0]) and ((b^ = ' ') or (b^ = #9)) do
      begin
        b^ := #0;
        Dec(b);
      end;
      ok := ci_eq(StrPas(@probe[0]), 'pc');
      if not ok then
      begin
        ia := False;
        ok := (parse_regname(StrPas(@probe[0]), ia) >= 0) and ia;
      end;
      if ok then
      begin
        lp^ := #0;
        buf[len - 1] := #0;
        if parse_base(a, @inside[0], is_pc, base_reg, @e) <> 0 then Exit(-1);
        if lp = @buf[0] then
        begin
          if (not is_pc) and (e.has_index = 0) then
          begin
            e.mode := 2; e.reg := Ord(base_reg);
            Exit(0);
          end;
          asm_error(a, 'missing displacement before ''(''');
          Exit(-1);
        end;
        e.value := expr_eval_x(ctx, StrPas(@buf[0]), e.ev, err);
        if err <> '' then begin asm_error(a, 'operand: ' + err); Exit(-1); end;
        e.undefined := ctx^.undefined;
        if is_pc then
        begin
          e.mode := 7;
          if e.has_index <> 0 then e.reg := 3 else e.reg := 2;
        end
        else
        begin
          if e.has_index <> 0 then begin e.mode := 6; e.reg := Ord(base_reg); end
          else begin e.mode := 5; e.reg := Ord(base_reg); end;
        end;
        Exit(0);
      end;
    end;
  end;

  { plain expression -> absolute address (auto .w/.l) }
  e.value := expr_eval_x(ctx, StrPas(@buf[0]), e.ev, err);
  if err <> '' then begin asm_error(a, 'operand ''' + StrPas(@buf[0]) + ''': ' + err); Exit(-1); end;
  e.undefined := ctx^.undefined;
  e.mode := 7;
  if (a^.object_mode <> 0) and (e.ev.has_sym <> 0) then e.reg := 1
  else if e.undefined <> 0 then e.reg := 1
  else if fits_abs_w(e.value) then e.reg := 0
  else e.reg := 1;
  Result := 0;
end;

{ ---------- TEA extension emission ---------- }
procedure ea_emit(a: PAsmState; e: PTEA; imm_size: Integer);
var
  ev: PExprVal;
  d: Int64;
  disp: Int64;
  ext: Word;
begin
  ev := @e^.ev;
  if not ev_ok(a, ev) then Exit;
  if e^.is_imm <> 0 then
  begin
    emit_imm(a, e, imm_size);
    Exit;
  end;
  case e^.mode of
    0, 1, 2, 3, 4: ;
    5: begin
      if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) and (ev^.complex = 0) then
        add_reloc(a, R_ABS16, ev^.sym, ev^.addend);
      if (a^.emit <> 0) and (e^.undefined = 0) and ((e^.value < -32768) or (e^.value > 65535)) then
        asm_error(a, 'displacement out of 16-bit range (' + IntToStr(e^.value) + ')');
      out16(a, Word(e^.value));
    end;
    6: begin
      if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) then
        asm_error(a, 'cannot relocate an 8-bit indexed displacement');
      d := e^.value;
      if (a^.emit <> 0) and (e^.undefined = 0) and ((d < -128) or (d > 127)) then
        asm_error(a, 'indexed displacement out of 8-bit range (' + IntToStr(d) + ')');
      ext := Word((Ord(e^.idx_is_addr <> 0) shl 15) or (e^.idx_reg shl 12) or
                  (e^.idx_long shl 11) or (Byte(d) and $FF));
      out16(a, ext);
    end;
    7: begin
      case e^.reg of
        0: begin
          if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) then
            asm_error(a, 'internal: symbol left in abs.w field');
          out16(a, Word(e^.value));
        end;
        1: begin
          if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) and (ev^.complex = 0) then
            add_reloc(a, R_ABS32, ev^.sym, ev^.addend);
          out32(a, LongWord(e^.value));
        end;
        2: begin
          if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) and
             (ev^.complex = 0) and (not pcrel_resolved(a, ev)) then
            add_reloc(a, R_PCREL16, ev^.sym, ev^.addend);
          disp := e^.value - Int64(a^.pc);
          if (a^.emit <> 0) and (e^.undefined = 0) and (not pcrel_resolved(a, ev)) and
             ((disp < -32768) or (disp > 32767)) then
            asm_error(a, 'pc-relative displacement out of range (' + IntToStr(disp) + ')');
          out16(a, Word(disp));
        end;
        3: begin
          if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev^.has_sym <> 0) and
             (ev^.complex = 0) and (not pcrel_resolved(a, ev)) then
            add_reloc(a, R_PCREL8, ev^.sym, ev^.addend);
          disp := e^.value - Int64(a^.pc);
          if (a^.emit <> 0) and (e^.undefined = 0) and (not pcrel_resolved(a, ev)) and
             ((disp < -128) or (disp > 127)) then
            asm_error(a, 'pc-indexed displacement out of range (' + IntToStr(disp) + ')');
          ext := Word((Ord(e^.idx_is_addr <> 0) shl 15) or (e^.idx_reg shl 12) or
                      (e^.idx_long shl 11) or (Byte(disp) and $FF));
          out16(a, ext);
        end;
      else
        asm_error(a, 'internal: bad TEA mode 7/' + IntToStr(e^.reg));
      end;
    end;
  end;
end;

{ ---------- instruction encoding ---------- }
function size_from_suffix(a: PAsmState; const suf: string; allow_none: Boolean): Integer;
begin
  if suf = '' then
  begin
    if allow_none then Exit(0);
    asm_error(a, 'missing size suffix (.b/.w/.l)');
    Exit(-1);
  end;
  if ci_eq(suf, 'b') then Exit(1);
  if ci_eq(suf, 'w') then Exit(2);
  if ci_eq(suf, 'l') then Exit(4);
  asm_error(a, 'bad size suffix ''.' + suf + ''' (use .b, .w or .l)');
  Result := -1;
end;

function size_bits(size: Integer): Integer;
begin
  if size = 1 then Result := 0
  else if size = 2 then Result := 1
  else Result := 2;
end;

const
  cc_tab: array[0..17] of record name: string[3]; cc: Integer; end = (
    (name: 't';   cc: 0),  (name: 'f';   cc: 1),  (name: 'hi';  cc: 2),
    (name: 'ls';  cc: 3),  (name: 'cc';  cc: 4),  (name: 'hs';  cc: 4),
    (name: 'cs';  cc: 5),  (name: 'lo';  cc: 5),  (name: 'ne';  cc: 6),
    (name: 'eq';  cc: 7),  (name: 'vc';  cc: 8),  (name: 'vs';  cc: 9),
    (name: 'pl';  cc: 10), (name: 'mi';  cc: 11), (name: 'ge';  cc: 12),
    (name: 'lt';  cc: 13), (name: 'gt';  cc: 14), (name: 'le';  cc: 15)
  );

function find_cc(const name: string): Integer;
var
  i: Integer;
begin
  for i := 0 to 17 do
    if ci_eq(name, cc_tab[i].name) then Exit(cc_tab[i].cc);
  Result := -1;
end;

function branch_cc(const mn: string): Integer;
begin
  if ci_eq(mn, 'bra') then Exit(0);
  if ci_eq(mn, 'bsr') then Exit(1);
  if (Length(mn) >= 2) and ((mn[1] = 'b') or (mn[1] = 'B')) then
    Result := find_cc(Copy(mn, 2, MaxInt))
  else
    Result := -1;
end;

function db_cc(const mn: string): Integer;
begin
  if ci_eq(mn, 'dbra') or ci_eq(mn, 'dbf') then Exit(1);
  if ci_eq(mn, 'dbt') then Exit(0);
  if (Length(mn) >= 3) and ((mn[1] = 'd') or (mn[1] = 'D')) and
     ((mn[2] = 'b') or (mn[2] = 'B')) then
    Result := find_cc(Copy(mn, 3, MaxInt))
  else
    Result := -1;
end;

function s_cc(const mn: string): Integer;
begin
  if ci_eq(mn, 'st') then Exit(0);
  if ci_eq(mn, 'sf') then Exit(1);
  if (Length(mn) >= 2) and ((mn[1] = 's') or (mn[1] = 'S')) then
    Result := find_cc(Copy(mn, 2, MaxInt))
  else
    Result := -1;
end;

function eval_expr_operand(a: PAsmState; const s: string; out ev: ExprVal): Integer;
var
  err: string;
  v: Int64;
begin
  v := expr_eval_x(@a^.ctx, s, ev, err);
  if err <> '' then begin asm_error(a, err); Exit(-1); end;
  ev.value := v;
  Result := 0;
end;

procedure emit_branch(a: PAsmState; cc: Integer; const target: string; short_form: Boolean; explicit_suffix: Boolean);
var
  ev: ExprVal;
  instr: LongWord;
  disp: Int64;
  resolved: Boolean;
begin
  if eval_expr_operand(a, target, ev) <> 0 then Exit;
  if not ev_ok(a, @ev) then Exit;
  instr := a^.pc;
  disp := ev.value - Int64(instr + 2);
  resolved := pcrel_resolved(a, @ev);
  if (a^.optimize <> 0) and (not explicit_suffix) then
    short_form := True;
  if short_form then
  begin
    if (a^.emit <> 0) and (a^.ctx.undefined = 0) and resolved and
       ((disp < -128) or (disp > 127) or (disp = 0)) then
      asm_error(a, 'short branch displacement ' + IntToStr(disp) + ' not encodable (use .w)');
    out8(a, Byte($60 or cc));
    if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev.has_sym <> 0) and
       (ev.complex = 0) and (not resolved) then
      add_reloc(a, R_PCREL8, ev.sym, ev.addend);
    out8(a, Byte(disp));
  end
  else
  begin
    out16(a, Word($6000 or (cc shl 8)));
    if (a^.emit <> 0) and (a^.ctx.undefined = 0) and resolved and
       ((disp < -32768) or (disp > 32767)) then
      asm_error(a, 'branch displacement out of range (' + IntToStr(disp) + ')');
    if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev.has_sym <> 0) and
       (ev.complex = 0) and (not resolved) then
      add_reloc(a, R_PCREL16, ev.sym, ev.addend);
    out16(a, Word(disp));
  end;
end;

{ ---- individual instruction groups ---- }

function enc_move(a: PAsmState; const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  src_usp, dst_usp, src_sr, src_ccr, dst_sr, dst_ccr: Boolean;
  r, ea: TEA;
  src, dst: TEA;
  base: Word;
  top: array[1..4] of Word;
begin
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if nops <> 2 then begin asm_error(a, 'move expects 2 operands'); Exit(-1); end;

  src_usp := ci_eq(ops[0], 'usp'); dst_usp := ci_eq(ops[1], 'usp');
  if src_usp or dst_usp then
  begin
    if size <> 4 then begin asm_error(a, 'move usp requires .l'); Exit(-1); end;
    if src_usp then
    begin
      if parse_ea(a, ops[1], r) <> 0 then Exit(-1);
      if r.mode <> 1 then begin asm_error(a, 'move from usp: destination must be an address register'); Exit(-1); end;
      out16(a, Word($4E68 or r.reg));
    end
    else
    begin
      if parse_ea(a, ops[0], r) <> 0 then Exit(-1);
      if r.mode <> 1 then begin asm_error(a, 'move to usp: source must be an address register'); Exit(-1); end;
      out16(a, Word($4E60 or r.reg));
    end;
    Exit(0);
  end;

  src_sr := ci_eq(ops[0], 'sr'); src_ccr := ci_eq(ops[0], 'ccr');
  dst_sr := ci_eq(ops[1], 'sr'); dst_ccr := ci_eq(ops[1], 'ccr');
  if src_sr or src_ccr or dst_sr or dst_ccr then
  begin
    if size <> 2 then begin asm_error(a, 'move to/from sr/ccr requires .w'); Exit(-1); end;
    if src_ccr then begin asm_error(a, 'move from ccr requires a 68010+'); Exit(-1); end;
    if src_sr and (dst_sr or dst_ccr) then begin asm_error(a, 'bad move sr,sr'); Exit(-1); end;
    if src_sr then
    begin
      if parse_ea(a, ops[1], ea) <> 0 then Exit(-1);
      if not ea_is_data_alterable(@ea) then begin asm_error(a, 'move from sr: bad destination'); Exit(-1); end;
      out16(a, Word($40C0 or (ea.mode shl 3) or ea.reg));
      ea_emit(a, @ea, 2);
    end
    else
    begin
      if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
      if (not ea_is_data(@ea)) or (ea.mode = 1) then
      begin
        if dst_sr then asm_error(a, 'move to sr: bad source')
        else asm_error(a, 'move to ccr: bad source');
        Exit(-1);
      end;
      if dst_sr then base := $46C0 else base := $44C0;
      out16(a, Word(base or (ea.mode shl 3) or ea.reg));
      ea_emit(a, @ea, 2);
    end;
    Exit(0);
  end;

  if parse_ea(a, ops[0], src) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dst) <> 0 then Exit(-1);

  if (src.mode = 1) and (size = 1) then
  begin
    asm_error(a, 'move.b from address register is not valid');
    Exit(-1);
  end;
  if (dst.is_imm <> 0) or ((dst.mode = 7) and ((dst.reg = 2) or (dst.reg = 3))) then
  begin
    asm_error(a, 'move: invalid destination addressing mode');
    Exit(-1);
  end;
  if (dst.mode = 1) and (size = 1) then
  begin
    asm_error(a, 'move.b to address register is not valid (use move.w/l)');
    Exit(-1);
  end;
  if (src.mode = 7) and (src.reg = 4) and (dst.mode = 7) and (dst.reg = 4) then
  begin
    asm_error(a, 'move #imm,#imm is not valid');
    Exit(-1);
  end;

  top[1] := $1000; top[2] := $3000; top[3] := 0; top[4] := $2000;
  out16(a, Word(top[size] or (dst.reg shl 9) or (dst.mode shl 6) or
                (src.mode shl 3) or src.reg));
  ea_emit(a, @src, size);
  ea_emit(a, @dst, size);
  Result := 0;
end;

function enc_moveq(a: PAsmState; const ops: array of string; nops: Integer): Integer;
var
  imm, dn: TEA;
begin
  if nops <> 2 then begin asm_error(a, 'moveq expects #imm,Dn'); Exit(-1); end;
  if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dn) <> 0 then Exit(-1);
  if imm.is_imm = 0 then begin asm_error(a, 'moveq source must be immediate'); Exit(-1); end;
  if dn.mode <> 0 then begin asm_error(a, 'moveq destination must be a data register'); Exit(-1); end;
  if (a^.emit <> 0) and (imm.undefined = 0) and ((imm.value < -128) or (imm.value > 255)) then
    asm_error(a, 'moveq immediate out of range (' + IntToStr(imm.value) + ')');
  out16(a, Word($7000 or (dn.reg shl 9) or (Byte(imm.value) and $FF)));
  Result := 0;
end;

function enc_lea(a: PAsmState; const ops: array of string; nops: Integer): Integer;
var
  src, dst: TEA;
begin
  if nops <> 2 then begin asm_error(a, 'lea expects <ea>,An'); Exit(-1); end;
  if parse_ea(a, ops[0], src) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dst) <> 0 then Exit(-1);
  if not ea_is_control(@src) then begin asm_error(a, 'lea: source must be a control addressing mode'); Exit(-1); end;
  if dst.mode <> 1 then begin asm_error(a, 'lea: destination must be an address register'); Exit(-1); end;
  out16(a, Word($41C0 or (dst.reg shl 9) or (src.mode shl 3) or src.reg));
  ea_emit(a, @src, 4);
  Result := 0;
end;

function enc_jmp_jsr(a: PAsmState; is_jsr: Integer; const ops: array of string; nops: Integer): Integer;
var
  ea: TEA;
begin
  if nops <> 1 then
  begin
    if is_jsr <> 0 then asm_error(a, 'jsr expects one operand')
    else asm_error(a, 'jmp expects one operand');
    Exit(-1);
  end;
  if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
  if not ea_is_control(@ea) then
  begin
    if is_jsr <> 0 then asm_error(a, 'jsr: bad addressing mode')
    else asm_error(a, 'jmp: bad addressing mode');
    Exit(-1);
  end;
  if is_jsr <> 0 then out16(a, Word($4E80 or (ea.mode shl 3) or ea.reg))
  else out16(a, Word($4EC0 or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, 4);
  Result := 0;
end;

function enc_addq_subq(a: PAsmState; is_sub: Integer; const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  imm, ea: TEA;
  data: Integer;
begin
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if nops <> 2 then
  begin
    if is_sub <> 0 then asm_error(a, 'subq expects #data,<ea>')
    else asm_error(a, 'addq expects #data,<ea>');
    Exit(-1);
  end;
  if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], ea) <> 0 then Exit(-1);
  if imm.is_imm = 0 then begin asm_error(a, 'addq/subq source must be immediate'); Exit(-1); end;
  if (a^.emit <> 0) and (imm.undefined = 0) and ((imm.value < 1) or (imm.value > 8)) then
    asm_error(a, 'quick value must be in 1..8 (got ' + IntToStr(imm.value) + ')');
  if (ea.is_imm <> 0) or ((ea.mode = 7) and ((ea.reg = 2) or (ea.reg = 3))) then
  begin
    asm_error(a, 'addq/subq: invalid destination addressing mode');
    Exit(-1);
  end;
  if (ea.mode = 1) and (size = 1) then
  begin
    asm_error(a, 'addq/subq.b to an address register is not valid');
    Exit(-1);
  end;
  data := Integer(imm.value) and 7;
  out16(a, Word($5000 or (data shl 9) or (Ord(is_sub <> 0) shl 8) or
                (size_bits(size) shl 6) or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, size);
  Result := 0;
end;

function enc_immediate(a: PAsmState; base: Word; const name: string; const suf: string;
                       const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  is_sr: Boolean;
  imm, ea: TEA;
begin
  if (nops = 2) and ((base = $0000) or (base = $0200) or (base = $0A00)) and
     (ci_eq(ops[1], 'ccr') or ci_eq(ops[1], 'sr')) then
  begin
    is_sr := ci_eq(ops[1], 'sr');
    if (suf <> '') and (not ci_eq(suf, 'w')) then
    begin
      asm_error(a, name + ' to ' + ops[1] + ' requires .w');
      Exit(-1);
    end;
    if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
    if imm.is_imm = 0 then begin asm_error(a, name + ' source must be immediate'); Exit(-1); end;
    out16(a, Word(base or (Ord(is_sr) shl 6) or $003C));
    emit_imm(a, @imm, 2);
    Exit(0);
  end;
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if nops <> 2 then begin asm_error(a, name + ' expects #imm,<ea>'); Exit(-1); end;
  if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], ea) <> 0 then Exit(-1);
  if imm.is_imm = 0 then begin asm_error(a, name + ' source must be immediate'); Exit(-1); end;
  if not ea_is_data_alterable(@ea) then
  begin
    asm_error(a, name + ': destination must be data-alterable');
    Exit(-1);
  end;
  out16(a, Word(base or (size_bits(size) shl 6) or (ea.mode shl 3) or ea.reg));
  emit_imm(a, @imm, size);
  ea_emit(a, @ea, size);
  Result := 0;
end;

function enc_binary(a: PAsmState; base: Word; const name: string; dir_allowed: Integer;
                    const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size, dir, dn: Integer;
  first, second, ea: TEA;
  pea: PTEA;
begin
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if nops <> 2 then begin asm_error(a, name + ' expects two operands'); Exit(-1); end;
  if parse_ea(a, ops[0], first) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], second) <> 0 then Exit(-1);
  if (second.mode = 0) and ((dir_allowed and 1) <> 0) then
  begin
    dir := 0; dn := second.reg; pea := @first;
    if not ea_is_data(pea) then
    begin
      asm_error(a, name + ' <ea>,Dn: bad source addressing mode');
      Exit(-1);
    end;
  end
  else if (first.mode = 0) and ((dir_allowed and 2) <> 0) then
  begin
    dir := 1; dn := first.reg; pea := @second;
    if not ea_is_data_alterable(pea) then
    begin
      asm_error(a, name + ' Dn,<ea>: destination must be data-alterable');
      Exit(-1);
    end;
  end
  else
  begin
    asm_error(a, name + ': expected <ea>,Dn or Dn,<ea>');
    Exit(-1);
  end;
  ea := pea^;
  out16(a, Word(base or (dn shl 9) or (dir shl 8) or (size_bits(size) shl 6) or
                (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, size);
  Result := 0;
end;

function enc_opa(a: PAsmState; base: Word; const name, suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  src, dst: TEA;
begin
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if size = 1 then begin asm_error(a, name + ' requires .w or .l'); Exit(-1); end;
  if nops <> 2 then begin asm_error(a, name + ' expects <ea>,An'); Exit(-1); end;
  if parse_ea(a, ops[0], src) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dst) <> 0 then Exit(-1);
  if not ea_is_data(@src) then begin asm_error(a, name + ': bad source addressing mode'); Exit(-1); end;
  if dst.mode <> 1 then begin asm_error(a, name + ': destination must be an address register'); Exit(-1); end;
  if size = 4 then
    out16(a, Word(base or $01C0 or (dst.reg shl 9) or (src.mode shl 3) or src.reg))
  else
    out16(a, Word(base or $00C0 or (dst.reg shl 9) or (src.mode shl 3) or src.reg));
  ea_emit(a, @src, size);
  Result := 0;
end;

function enc_unary(a: PAsmState; base: Word; const name, suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  ea: TEA;
  ok: Boolean;
begin
  size := size_from_suffix(a, suf, False);
  if size < 0 then Exit(-1);
  if nops <> 1 then begin asm_error(a, name + ' expects one operand'); Exit(-1); end;
  if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
  ok := ea_is_data_alterable(@ea);
  if (not ok) and (name = 'tst') and (ea.mode = 1) and (size <> 1) then ok := True;
  if not ok then begin asm_error(a, name + ': bad addressing mode'); Exit(-1); end;
  out16(a, Word(base or (size_bits(size) shl 6) or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, size);
  Result := 0;
end;

function enc_dbcc(a: PAsmState; cc: Integer; const ops: array of string; nops: Integer): Integer;
var
  dn: TEA;
  ev: ExprVal;
  resolved: Boolean;
  disp: Int64;
begin
  if nops <> 2 then begin asm_error(a, 'dbcc expects Dn,label'); Exit(-1); end;
  if parse_ea(a, ops[0], dn) <> 0 then Exit(-1);
  if dn.mode <> 0 then begin asm_error(a, 'dbcc: first operand must be a data register'); Exit(-1); end;
  if eval_expr_operand(a, ops[1], ev) <> 0 then Exit(-1);
  if not ev_ok(a, @ev) then Exit(-1);
  resolved := pcrel_resolved(a, @ev);
  out16(a, Word($50C8 or (cc shl 8) or dn.reg));
  disp := ev.value - Int64(a^.pc);
  if (a^.emit <> 0) and (a^.ctx.undefined = 0) and resolved and ((disp < -32768) or (disp > 32767)) then
    asm_error(a, 'dbcc displacement out of range (' + IntToStr(disp) + ')');
  if (a^.object_mode <> 0) and (a^.emit <> 0) and (ev.has_sym <> 0) and
     (ev.complex = 0) and (not resolved) then
    add_reloc(a, R_PCREL16, ev.sym, ev.addend);
  out16(a, Word(disp));
  Result := 0;
end;

function enc_scc(a: PAsmState; cc: Integer; const ops: array of string; nops: Integer): Integer;
var
  ea: TEA;
begin
  if nops <> 1 then begin asm_error(a, 'scc expects one operand'); Exit(-1); end;
  if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
  if not ea_is_data_alterable(@ea) then begin asm_error(a, 'scc: bad addressing mode'); Exit(-1); end;
  out16(a, Word($50C0 or (cc shl 8) or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, 1);
  Result := 0;
end;

function enc_simple(a: PAsmState; op: Word; const name: string; nops: Integer): Integer;
begin
  if nops <> 0 then begin asm_error(a, name + ' takes no operands'); Exit(-1); end;
  out16(a, op);
  Result := 0;
end;

function enc_shift(a: PAsmState; type_, dr: Integer; const name, suf: string;
                   const ops: array of string; nops: Integer): Integer;
var
  size, ir, cval: Integer;
  ea, cnt, dn: TEA;
begin
  if nops = 1 then
  begin
    if (suf <> '') and (not ci_eq(suf, 'w')) then
    begin
      asm_error(a, name + ': memory form is always word-sized');
      Exit(-1);
    end;
    if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
    if (not ea_is_memory_alterable(@ea)) or (ea.is_imm <> 0) or
       ((ea.mode = 7) and ((ea.reg = 2) or (ea.reg = 3))) then
    begin
      asm_error(a, name + ': bad memory addressing mode');
      Exit(-1);
    end;
    out16(a, Word($E000 or (type_ shl 9) or (dr shl 8) or $00C0 or
                  (ea.mode shl 3) or ea.reg));
    ea_emit(a, @ea, 2);
    Exit(0);
  end;
  if nops <> 2 then
  begin
    asm_error(a, name + ' expects Dn,Dn / #n,Dn / <mem>');
    Exit(-1);
  end;
  size := size_from_suffix(a, suf, True);
  if size < 0 then Exit(-1);
  if size = 0 then size := 2;
  if parse_ea(a, ops[0], cnt) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dn) <> 0 then Exit(-1);
  if dn.mode <> 0 then begin asm_error(a, name + ': destination must be a data register'); Exit(-1); end;
  ir := 0; cval := 0;
  if cnt.is_imm <> 0 then
  begin
    if (a^.emit <> 0) and (cnt.undefined = 0) and ((cnt.value < 1) or (cnt.value > 8)) then
      asm_error(a, name + ': immediate count must be 1..8 (' + IntToStr(cnt.value) + ')');
    cval := Integer(cnt.value) and 7;
  end
  else if cnt.mode = 0 then
  begin
    ir := 1; cval := cnt.reg;
  end
  else
  begin
    asm_error(a, name + ': count must be #n or Dn');
    Exit(-1);
  end;
  out16(a, Word($E000 or (cval shl 9) or (dr shl 8) or (size_bits(size) shl 6) or
                (ir shl 5) or (type_ shl 3) or dn.reg));
  Result := 0;
end;

function parse_reglist(a: PAsmState; const s: string; out mask: Word): Integer;
var
  buf, item: string;
  p: Integer;
  dash: Integer;
  is_addr, is_addr2: Boolean;
  r1, r2, r, k: Integer;
begin
  mask := 0;
  buf := s;
  p := 1;
  while True do
  begin
    while (p <= Length(buf)) and ((buf[p] = ' ') or (buf[p] = #9)) do Inc(p);
    if p > Length(buf) then Break;
    item := '';
    k := 0;
    while (p <= Length(buf)) and (buf[p] <> '/') and (k < 31) do
    begin
      item := item + buf[p];
      Inc(p); Inc(k);
    end;
    if (p <= Length(buf)) and (buf[p] = '/') then Inc(p);
    dash := Pos('-', item);
    is_addr := False;
    r1 := parse_regname(item, is_addr);
    if (r1 < 0) and (dash > 0) then
    begin
      r1 := parse_regname(Copy(item, 1, dash - 1), is_addr);
      is_addr2 := False;
      r2 := parse_regname(Copy(item, dash + 1, MaxInt), is_addr2);
      if (r1 < 0) or (r2 < 0) or (is_addr <> is_addr2) or (r2 < r1) then
      begin
        asm_error(a, 'movem: bad register range ''' + item + '''');
        Exit(-1);
      end;
      for r := r1 to r2 do
        mask := mask or Word(1 shl (r + Ord(is_addr) * 8));
    end
    else
    begin
      if r1 < 0 then
      begin
        asm_error(a, 'movem: bad register ''' + item + '''');
        Exit(-1);
      end;
      mask := mask or Word(1 shl (r1 + Ord(is_addr) * 8));
    end;
  end;
  if mask = 0 then
  begin
    asm_error(a, 'movem: empty register list');
    Exit(-1);
  end;
  Result := 0;
end;

function is_reglist(const s: string): Boolean;
begin
  Result := (Length(s) >= 2) and
            ((s[1] = 'd') or (s[1] = 'D') or (s[1] = 'a') or (s[1] = 'A')) and
            (s[2] >= '0') and (s[2] <= '7');
end;

function enc_movem(a: PAsmState; const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size, dr, i: Integer;
  list_s, ea_s: string;
  mask, rm: Word;
  ea: TEA;
begin
  if nops <> 2 then begin asm_error(a, 'movem expects reglist,<ea> or <ea>,reglist'); Exit(-1); end;
  size := size_from_suffix(a, suf, True);
  if size < 0 then Exit(-1);
  if size = 0 then size := 4;
  if size = 1 then begin asm_error(a, 'movem requires .w or .l'); Exit(-1); end;
  if is_reglist(ops[0]) then begin dr := 0; list_s := ops[0]; ea_s := ops[1]; end
  else if is_reglist(ops[1]) then begin dr := 1; list_s := ops[1]; ea_s := ops[0]; end
  else begin asm_error(a, 'movem: one operand must be a register list'); Exit(-1); end;
  { mask convention: bit 0 = D0 .. bit 7 = D7, bit 8 = A0 .. bit 15 = A7;
    predecrement (register-to-memory only) uses the bit-reversed mask }
  if parse_reglist(a, list_s, mask) <> 0 then Exit(-1);
  if parse_ea(a, ea_s, ea) <> 0 then Exit(-1);
  if (ea.is_imm <> 0) or ((ea.mode = 7) and ((ea.reg = 2) or (ea.reg = 3))) or
     (ea.mode = 0) or (ea.mode = 1) then
  begin
    asm_error(a, 'movem: bad addressing mode');
    Exit(-1);
  end;
  if (dr = 1) and (ea.mode = 4) then
  begin
    asm_error(a, 'movem: predecrement only valid register-to-memory');
    Exit(-1);
  end;
  if (dr = 0) and (ea.mode = 4) then
  begin
    rm := 0;
    for i := 0 to 15 do
      if (mask and Word(1 shl i)) <> 0 then rm := rm or Word(1 shl (15 - i));
    mask := rm;
  end;
  out16(a, Word($4880 or (dr shl 10) or (Ord(size = 4) shl 6) or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, size);
  out16(a, mask);
  Result := 0;
end;

function enc_bitop(a: PAsmState; kind: Integer; const name: string; const ops: array of string; nops: Integer): Integer;
var
  bit, ea: TEA;
begin
  if nops <> 2 then begin asm_error(a, name + ' expects bit,<ea>'); Exit(-1); end;
  if parse_ea(a, ops[0], bit) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], ea) <> 0 then Exit(-1);
  if (ea.is_imm <> 0) or (ea.mode = 1) or ((ea.mode = 7) and ((ea.reg = 2) or (ea.reg = 3))) then
  begin
    asm_error(a, name + ': bad destination addressing mode');
    Exit(-1);
  end;
  if bit.is_imm <> 0 then
  begin
    if (a^.emit <> 0) and (bit.undefined = 0) and ((bit.value < 0) or (bit.value > 31)) then
      asm_error(a, name + ': bit number out of range (' + IntToStr(bit.value) + ')');
    out16(a, Word($0800 or (kind shl 6) or (ea.mode shl 3) or ea.reg));
    emit_imm(a, @bit, 2);
    ea_emit(a, @ea, 1);
    Exit(0);
  end;
  if bit.mode <> 0 then begin asm_error(a, name + ': bit number must be #n or Dn'); Exit(-1); end;
  if (kind <> 0) and (not ea_is_data_alterable(@ea)) then
  begin
    asm_error(a, name + ': destination must be data-alterable');
    Exit(-1);
  end;
  if (kind = 0) and (not ea_is_data(@ea)) then
  begin
    asm_error(a, 'btst: destination must be a data mode');
    Exit(-1);
  end;
  out16(a, Word($0100 or (kind shl 6) or (bit.reg shl 9) or (ea.mode shl 3) or ea.reg));
  ea_emit(a, @ea, 1);
  Result := 0;
end;

function enc_pair(a: PAsmState; base: Word; const name: string; with_size: Boolean;
                  const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  x, y: TEA;
begin
  size := 1;
  if with_size then
  begin
    size := size_from_suffix(a, suf, True);
    if size < 0 then Exit(-1);
    if size = 0 then size := 2;
  end;
  if nops <> 2 then begin asm_error(a, name + ' expects two operands'); Exit(-1); end;
  if parse_ea(a, ops[0], x) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], y) <> 0 then Exit(-1);
  if (x.mode = 0) and (y.mode = 0) then
  begin
    out16(a, Word(base or (y.reg shl 9) or
                  (Ord(with_size) * size_bits(size) shl 6) or x.reg));
    Exit(0);
  end;
  if (x.mode = 4) and (y.mode = 4) then
  begin
    out16(a, Word((base or $08) or (y.reg shl 9) or
                  (Ord(with_size) * size_bits(size) shl 6) or x.reg));
    Exit(0);
  end;
  asm_error(a, name + ': operands must be Dn,Dn or -(An),-(An)');
  Result := -1;
end;

function enc_cmpm(a: PAsmState; const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  x, y: TEA;
begin
  size := size_from_suffix(a, suf, True);
  if size < 0 then Exit(-1);
  if size = 0 then size := 2;
  if nops <> 2 then begin asm_error(a, 'cmpm expects (Ay)+,(Ax)+'); Exit(-1); end;
  if parse_ea(a, ops[0], x) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], y) <> 0 then Exit(-1);
  if (x.mode <> 3) or (y.mode <> 3) then
  begin
    asm_error(a, 'cmpm: both operands must be (An)+');
    Exit(-1);
  end;
  out16(a, Word($B108 or (y.reg shl 9) or (size_bits(size) shl 6) or x.reg));
  Result := 0;
end;

function enc_chk(a: PAsmState; const suf: string; const ops: array of string; nops: Integer): Integer;
var
  size: Integer;
  src, dn: TEA;
begin
  size := size_from_suffix(a, suf, True);
  if size < 0 then Exit(-1);
  if size = 0 then size := 2;
  if size = 1 then begin asm_error(a, 'chk requires .w or .l'); Exit(-1); end;
  if nops <> 2 then begin asm_error(a, 'chk expects <ea>,Dn'); Exit(-1); end;
  if parse_ea(a, ops[0], src) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dn) <> 0 then Exit(-1);
  if (not ea_is_data(@src)) or (src.is_imm <> 0) then begin asm_error(a, 'chk: bad source addressing mode'); Exit(-1); end;
  if dn.mode <> 0 then begin asm_error(a, 'chk: destination must be a data register'); Exit(-1); end;
  if (size = 4) and (not ((src.mode = 0) or ((src.mode = 7) and (src.reg = 0)))) then
    asm_error(a, 'chk.l: source must be Dn or abs.w');
  out16(a, Word($4180 or (dn.reg shl 9) or (Ord(size = 4) shl 6) or (src.mode shl 3) or src.reg));
  ea_emit(a, @src, size);
  Result := 0;
end;

function enc_muldiv(a: PAsmState; base: Word; const name: string; const ops: array of string; nops: Integer): Integer;
var
  src, dn: TEA;
begin
  if nops <> 2 then begin asm_error(a, name + ' expects <ea>,Dn'); Exit(-1); end;
  if parse_ea(a, ops[0], src) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], dn) <> 0 then Exit(-1);
  if (not ea_is_data(@src)) or (src.is_imm <> 0) then begin asm_error(a, name + ': bad source addressing mode'); Exit(-1); end;
  if dn.mode <> 0 then begin asm_error(a, name + ': destination must be a data register'); Exit(-1); end;
  out16(a, Word(base or (dn.reg shl 9) or (src.mode shl 3) or src.reg));
  ea_emit(a, @src, 2);
  Result := 0;
end;

function enc_exg(a: PAsmState; const ops: array of string; nops: Integer): Integer;
var
  x, y: TEA;
  kind: Integer;
begin
  if nops <> 2 then begin asm_error(a, 'exg expects two registers'); Exit(-1); end;
  if parse_ea(a, ops[0], x) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], y) <> 0 then Exit(-1);
  if (x.mode > 1) or (y.mode > 1) then begin asm_error(a, 'exg: operands must be registers'); Exit(-1); end;
  if (x.mode = 0) and (y.mode = 0) then kind := $08
  else if (x.mode = 1) and (y.mode = 1) then kind := $09
  else kind := $11;
  out16(a, Word($C100 or (x.reg shl 9) or (kind shl 3) or y.reg));
  Result := 0;
end;

function enc_link(a: PAsmState; const ops: array of string; nops: Integer): Integer;
var
  an, disp: TEA;
begin
  if nops <> 2 then begin asm_error(a, 'link expects An,#disp'); Exit(-1); end;
  if parse_ea(a, ops[0], an) <> 0 then Exit(-1);
  if parse_ea(a, ops[1], disp) <> 0 then Exit(-1);
  if an.mode <> 1 then begin asm_error(a, 'link: first operand must be an address register'); Exit(-1); end;
  if disp.is_imm = 0 then begin asm_error(a, 'link: displacement must be immediate'); Exit(-1); end;
  out16(a, Word($4E50 or an.reg));
  emit_imm(a, @disp, 2);
  Result := 0;
end;

{ ---------- dispatcher ---------- }
function asm_pattern_mnemonic(const mn: string): Boolean;
begin
  Result := (branch_cc(mn) >= 0) or (db_cc(mn) >= 0) or (s_cc(mn) >= 0);
end;

function encode_instruction(a: PAsmState; const mn, suffix: string;
                            ops: array of string; nops: Integer): Integer;
var
  cc, size: Integer;
  short_form, explicit: Boolean;
  imm: TEA;
  dn: TEA;
  ea: TEA;
  an: TEA;
begin
  if ci_eq(mn, 'nop')     then Exit(enc_simple(a, $4E71, 'nop', nops));
  if ci_eq(mn, 'reset')   then Exit(enc_simple(a, $4E70, 'reset', nops));
  if ci_eq(mn, 'rte')     then Exit(enc_simple(a, $4E73, 'rte', nops));
  if ci_eq(mn, 'rts')     then Exit(enc_simple(a, $4E75, 'rts', nops));
  if ci_eq(mn, 'rtr')     then Exit(enc_simple(a, $4E77, 'rtr', nops));
  if ci_eq(mn, 'trapv')   then Exit(enc_simple(a, $4E76, 'trapv', nops));
  if ci_eq(mn, 'illegal') then Exit(enc_simple(a, $4AFC, 'illegal', nops));

  if ci_eq(mn, 'move')  then Exit(enc_move(a, suffix, ops, nops));
  if ci_eq(mn, 'moveq') then Exit(enc_moveq(a, ops, nops));
  if ci_eq(mn, 'lea')   then Exit(enc_lea(a, ops, nops));
  if ci_eq(mn, 'jmp')   then Exit(enc_jmp_jsr(a, 0, ops, nops));
  if ci_eq(mn, 'jsr')   then Exit(enc_jmp_jsr(a, 1, ops, nops));
  if ci_eq(mn, 'addq')  then Exit(enc_addq_subq(a, 0, suffix, ops, nops));
  if ci_eq(mn, 'subq')  then Exit(enc_addq_subq(a, 1, suffix, ops, nops));

  if ci_eq(mn, 'ori')  then Exit(enc_immediate(a, $0000, 'ori', suffix, ops, nops));
  if ci_eq(mn, 'andi') then Exit(enc_immediate(a, $0200, 'andi', suffix, ops, nops));
  if ci_eq(mn, 'subi') then Exit(enc_immediate(a, $0400, 'subi', suffix, ops, nops));
  if ci_eq(mn, 'addi') then Exit(enc_immediate(a, $0600, 'addi', suffix, ops, nops));
  if ci_eq(mn, 'eori') then Exit(enc_immediate(a, $0A00, 'eori', suffix, ops, nops));
  if ci_eq(mn, 'cmpi') then Exit(enc_immediate(a, $0C00, 'cmpi', suffix, ops, nops));

  if ci_eq(mn, 'add')  then Exit(enc_binary(a, $D000, 'add', 3, suffix, ops, nops));
  if ci_eq(mn, 'sub')  then Exit(enc_binary(a, $9000, 'sub', 3, suffix, ops, nops));
  if ci_eq(mn, 'and')  then Exit(enc_binary(a, $C000, 'and', 3, suffix, ops, nops));
  if ci_eq(mn, 'or')   then Exit(enc_binary(a, $8000, 'or', 3, suffix, ops, nops));
  if ci_eq(mn, 'cmp')  then Exit(enc_binary(a, $B000, 'cmp', 1, suffix, ops, nops));
  if ci_eq(mn, 'eor')  then Exit(enc_binary(a, $B000, 'eor', 2, suffix, ops, nops));
  if ci_eq(mn, 'adda') then Exit(enc_opa(a, $D000, 'adda', suffix, ops, nops));
  if ci_eq(mn, 'suba') then Exit(enc_opa(a, $9000, 'suba', suffix, ops, nops));
  if ci_eq(mn, 'cmpa') then Exit(enc_opa(a, $B000, 'cmpa', suffix, ops, nops));

  if ci_eq(mn, 'negx') then Exit(enc_unary(a, $4000, 'negx', suffix, ops, nops));
  if ci_eq(mn, 'clr')  then Exit(enc_unary(a, $4200, 'clr', suffix, ops, nops));
  if ci_eq(mn, 'neg')  then Exit(enc_unary(a, $4400, 'neg', suffix, ops, nops));
  if ci_eq(mn, 'not')  then Exit(enc_unary(a, $4600, 'not', suffix, ops, nops));
  if ci_eq(mn, 'tst')  then Exit(enc_unary(a, $4A00, 'tst', suffix, ops, nops));

  if ci_eq(mn, 'stop') then
  begin
    if nops <> 1 then begin asm_error(a, 'stop expects #imm'); Exit(-1); end;
    if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
    if imm.is_imm = 0 then begin asm_error(a, 'stop source must be immediate'); Exit(-1); end;
    out16(a, $4E72);
    emit_imm(a, @imm, 2);
    Exit(0);
  end;
  if ci_eq(mn, 'trap') then
  begin
    if nops <> 1 then begin asm_error(a, 'trap expects #n'); Exit(-1); end;
    if parse_ea(a, ops[0], imm) <> 0 then Exit(-1);
    if imm.is_imm = 0 then begin asm_error(a, 'trap source must be immediate'); Exit(-1); end;
    if (a^.emit <> 0) and (imm.undefined = 0) and ((imm.value < 0) or (imm.value > 15)) then
      asm_error(a, 'trap vector must be in 0..15');
    out16(a, Word($4E40 or (Integer(imm.value) and 15)));
    Exit(0);
  end;
  if ci_eq(mn, 'swap') then
  begin
    if nops <> 1 then begin asm_error(a, 'swap expects Dn'); Exit(-1); end;
    if parse_ea(a, ops[0], dn) <> 0 then Exit(-1);
    if dn.mode <> 0 then begin asm_error(a, 'swap expects a data register'); Exit(-1); end;
    out16(a, Word($4840 or dn.reg));
    Exit(0);
  end;
  if ci_eq(mn, 'ext') then
  begin
    size := size_from_suffix(a, suffix, False);
    if size < 0 then Exit(-1);
    if size = 1 then begin asm_error(a, 'ext requires .w or .l'); Exit(-1); end;
    if nops <> 1 then begin asm_error(a, 'ext expects Dn'); Exit(-1); end;
    if parse_ea(a, ops[0], dn) <> 0 then Exit(-1);
    if dn.mode <> 0 then begin asm_error(a, 'ext expects a data register'); Exit(-1); end;
    if size = 2 then out16(a, Word($4880 or dn.reg))
    else out16(a, Word($48C0 or dn.reg));
    Exit(0);
  end;

  if ci_eq(mn, 'asl')  then Exit(enc_shift(a, 0, 1, 'asl', suffix, ops, nops));
  if ci_eq(mn, 'asr')  then Exit(enc_shift(a, 0, 0, 'asr', suffix, ops, nops));
  if ci_eq(mn, 'lsl')  then Exit(enc_shift(a, 1, 1, 'lsl', suffix, ops, nops));
  if ci_eq(mn, 'lsr')  then Exit(enc_shift(a, 1, 0, 'lsr', suffix, ops, nops));
  if ci_eq(mn, 'roxl') then Exit(enc_shift(a, 2, 1, 'roxl', suffix, ops, nops));
  if ci_eq(mn, 'roxr') then Exit(enc_shift(a, 2, 0, 'roxr', suffix, ops, nops));
  if ci_eq(mn, 'rol')  then Exit(enc_shift(a, 3, 1, 'rol', suffix, ops, nops));
  if ci_eq(mn, 'ror')  then Exit(enc_shift(a, 3, 0, 'ror', suffix, ops, nops));

  if ci_eq(mn, 'movem') then Exit(enc_movem(a, suffix, ops, nops));

  if ci_eq(mn, 'btst') then Exit(enc_bitop(a, 0, 'btst', ops, nops));
  if ci_eq(mn, 'bchg') then Exit(enc_bitop(a, 1, 'bchg', ops, nops));
  if ci_eq(mn, 'bclr') then Exit(enc_bitop(a, 2, 'bclr', ops, nops));
  if ci_eq(mn, 'bset') then Exit(enc_bitop(a, 3, 'bset', ops, nops));

  if ci_eq(mn, 'abcd') then Exit(enc_pair(a, $C100, 'abcd', False, '', ops, nops));
  if ci_eq(mn, 'sbcd') then Exit(enc_pair(a, $8100, 'sbcd', False, '', ops, nops));
  if ci_eq(mn, 'addx') then Exit(enc_pair(a, $D100, 'addx', True, suffix, ops, nops));
  if ci_eq(mn, 'subx') then Exit(enc_pair(a, $9100, 'subx', True, suffix, ops, nops));

  if ci_eq(mn, 'nbcd') then
  begin
    if nops <> 1 then begin asm_error(a, 'nbcd expects one operand'); Exit(-1); end;
    if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
    if not ea_is_data_alterable(@ea) then begin asm_error(a, 'nbcd: bad addressing mode'); Exit(-1); end;
    out16(a, Word($4800 or (ea.mode shl 3) or ea.reg));
    ea_emit(a, @ea, 1);
    Exit(0);
  end;
  if ci_eq(mn, 'cmpm') then Exit(enc_cmpm(a, suffix, ops, nops));
  if ci_eq(mn, 'chk')  then Exit(enc_chk(a, suffix, ops, nops));

  if ci_eq(mn, 'mulu') then Exit(enc_muldiv(a, $C0C0, 'mulu', ops, nops));
  if ci_eq(mn, 'muls') then Exit(enc_muldiv(a, $C1C0, 'muls', ops, nops));
  if ci_eq(mn, 'divu') then Exit(enc_muldiv(a, $80C0, 'divu', ops, nops));
  if ci_eq(mn, 'divs') then Exit(enc_muldiv(a, $81C0, 'divs', ops, nops));

  if ci_eq(mn, 'exg')  then Exit(enc_exg(a, ops, nops));
  if ci_eq(mn, 'link') then Exit(enc_link(a, ops, nops));
  if ci_eq(mn, 'unlk') then
  begin
    if nops <> 1 then begin asm_error(a, 'unlk expects An'); Exit(-1); end;
    if parse_ea(a, ops[0], an) <> 0 then Exit(-1);
    if an.mode <> 1 then begin asm_error(a, 'unlk: operand must be an address register'); Exit(-1); end;
    out16(a, Word($4E58 or an.reg));
    Exit(0);
  end;
  if ci_eq(mn, 'pea') then
  begin
    if nops <> 1 then begin asm_error(a, 'pea expects <ea>'); Exit(-1); end;
    if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
    if not ea_is_control(@ea) then begin asm_error(a, 'pea: source must be a control addressing mode'); Exit(-1); end;
    out16(a, Word($4840 or (ea.mode shl 3) or ea.reg));
    ea_emit(a, @ea, 4);
    Exit(0);
  end;
  if ci_eq(mn, 'tas') then
  begin
    if nops <> 1 then begin asm_error(a, 'tas expects <ea>'); Exit(-1); end;
    if parse_ea(a, ops[0], ea) <> 0 then Exit(-1);
    if not ea_is_data_alterable(@ea) then begin asm_error(a, 'tas: bad addressing mode'); Exit(-1); end;
    out16(a, Word($4AC0 or (ea.mode shl 3) or ea.reg));
    ea_emit(a, @ea, 1);
    Exit(0);
  end;

  cc := branch_cc(mn);
  if cc >= 0 then
  begin
    if nops <> 1 then begin asm_error(a, mn + ' expects a target'); Exit(-1); end;
    short_form := False; explicit := False;
    if suffix <> '' then
    begin
      explicit := True;
      if ci_eq(suffix, 's') then short_form := True
      else if ci_eq(suffix, 'w') then short_form := False
      else begin asm_error(a, 'bad branch suffix ''.' + suffix + ''' (use .s or .w)'); Exit(-1); end;
    end;
    emit_branch(a, cc, ops[0], short_form, explicit);
    Exit(0);
  end;
  cc := db_cc(mn);
  if cc >= 0 then Exit(enc_dbcc(a, cc, ops, nops));
  cc := s_cc(mn);
  if cc >= 0 then Exit(enc_scc(a, cc, ops, nops));

  asm_error(a, 'unknown mnemonic ''' + mn + '''');
  Result := -1;
end;

end.
