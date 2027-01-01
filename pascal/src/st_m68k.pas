{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_m68k.pas — Motorola 68000 CPU core: state, exceptions, main step,
  EA decode, flags, and the full instruction decoder.
  Ported from src/m68k_core.c and src/m68k_ops.c (computed-goto dispatch
  replaced by a case statement; NEON not applicable here). }
unit st_m68k;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys;

procedure m68k_reset(c: PM68k; m: PMachine);
function  m68k_step(c: PM68k): Integer;
procedure m68k_set_ipl(c: PM68k; level: Integer);
procedure m68k_raise_exception(c: PM68k; vec: Integer);
{ raise a bus error (vector 2) for a fault at `pc` using the machine's
  latched bus_error_* state }
procedure m68k_raise_bus_error(c: PM68k; pc: LongWord);

function  m68k_read16(c: PM68k; a: LongWord): Word;
function  m68k_read32(c: PM68k; a: LongWord): LongWord;
function  m68k_read8(c: PM68k; a: LongWord): Byte;
procedure m68k_write8(c: PM68k; a: LongWord; v: Byte);
procedure m68k_write16(c: PM68k; a: LongWord; v: Word);
procedure m68k_write32(c: PM68k; a: LongWord; v: LongWord);

procedure m68k_set_flag(c: PM68k; mask: Word; on_: Boolean);
function  m68k_get_flag(c: PM68k; mask: Word): Boolean;
procedure m68k_set_nz(c: PM68k; val: LongWord; sz: Integer);
procedure m68k_set_nzxc_add(c: PM68k; s, d, r: LongWord; sz: Integer; use_x: Boolean);
procedure m68k_set_nzxc_sub(c: PM68k; s, d, r: LongWord; sz: Integer; use_x: Boolean);
function  m68k_check_cc(c: PM68k; cc: Integer): Boolean;

procedure m68k_decode_ops(c: PM68k; op: Word);

function  m68k_sign_extend(v: LongWord; sz: Integer): LongWord;

function  m68k_decode_ea_pub(c: PM68k; mode, reg, sz: Integer): Ea;
function  m68k_ea_read(c: PM68k; e: PEa; sz: Integer): LongWord;
procedure m68k_ea_write(c: PM68k; e: PEa; val: LongWord; sz: Integer);
function  m68k_fetch16(c: PM68k): Word;
function  m68k_fetch32(c: PM68k): LongWord;
procedure m68k_push32_pub(c: PM68k; v: LongWord);

implementation

{ ---------- bus wrappers with cycle counting ---------- }
procedure add_cycles(c: PM68k; n: Integer);
begin
  Inc(c^.cycles, QWord(n));
  if c^.m <> nil then
    Inc(c^.m^.cycles, QWord(n));
end;

function m68k_read8(c: PM68k; a: LongWord): Byte;
begin
  add_cycles(c, 4);
  Result := bus_read8(c^.m, a);
end;

function m68k_read16(c: PM68k; a: LongWord): Word;
begin
  add_cycles(c, 4);
  Result := bus_read16(c^.m, a and (not LongWord(1)));
end;

function m68k_read32(c: PM68k; a: LongWord): LongWord;
var
  h, l: LongWord;
begin
  add_cycles(c, 8);
  h := bus_read16(c^.m, a and (not LongWord(1)));
  l := bus_read16(c^.m, (a and (not LongWord(1))) + 2);
  Result := (h shl 16) or l;
end;

procedure m68k_write8(c: PM68k; a: LongWord; v: Byte);
begin
  add_cycles(c, 4);
  bus_write8(c^.m, a, v);
end;

procedure m68k_write16(c: PM68k; a: LongWord; v: Word);
begin
  add_cycles(c, 4);
  bus_write16(c^.m, a and (not LongWord(1)), v);
end;

procedure m68k_write32(c: PM68k; a: LongWord; v: LongWord);
begin
  add_cycles(c, 8);
  bus_write16(c^.m, a and (not LongWord(1)), Word(v shr 16));
  bus_write16(c^.m, (a and (not LongWord(1))) + 2, Word(v and $FFFF));
end;

function m68k_fetch16(c: PM68k): Word;
begin
  Result := m68k_read16(c, c^.pc);
  Inc(c^.pc, 2);
end;

function m68k_fetch32(c: PM68k): LongWord;
begin
  Result := m68k_read32(c, c^.pc);
  Inc(c^.pc, 4);
end;

{ ---------- flags ---------- }
procedure m68k_set_flag(c: PM68k; mask: Word; on_: Boolean);
begin
  if on_ then c^.sr := c^.sr or mask
  else c^.sr := c^.sr and (not mask);
end;

function m68k_get_flag(c: PM68k; mask: Word): Boolean;
begin
  Result := (c^.sr and mask) <> 0;
end;

function mask_of(sz: Integer): LongWord;
begin
  if sz = 1 then Result := $FF
  else if sz = 2 then Result := $FFFF
  else Result := $FFFFFFFF;
end;

function sign_bit(sz: Integer): LongWord;
begin
  if sz = 1 then Result := $80
  else if sz = 2 then Result := $8000
  else Result := $80000000;
end;

procedure m68k_set_nz(c: PM68k; val: LongWord; sz: Integer);
var
  m: LongWord;
begin
  m := mask_of(sz);
  val := val and m;
  m68k_set_flag(c, SR_Z, val = 0);
  m68k_set_flag(c, SR_N, (val and sign_bit(sz)) <> 0);
end;

{ add: r = s + d (+x) }
procedure m68k_set_nzxc_add(c: PM68k; s, d, r: LongWord; sz: Integer; use_x: Boolean);
var
  m, sb, res: LongWord;
  full: QWord;
begin
  m := mask_of(sz);
  sb := sign_bit(sz);
  if use_x and m68k_get_flag(c, SR_X) then
    full := QWord(s and m) + QWord(d and m) + 1
  else
    full := QWord(s and m) + QWord(d and m);
  res := LongWord(full) and m;
  m68k_set_flag(c, SR_C, full > m);
  m68k_set_flag(c, SR_X, full > m);
  m68k_set_flag(c, SR_V, ((not (s xor d)) and (s xor res) and sb) <> 0);
  m68k_set_nz(c, res, sz);
end;

{ sub: r = d - s (-x) }
procedure m68k_set_nzxc_sub(c: PM68k; s, d, r: LongWord; sz: Integer; use_x: Boolean);
var
  m, sb, res: LongWord;
  full: Int64;
begin
  m := mask_of(sz);
  sb := sign_bit(sz);
  if use_x and m68k_get_flag(c, SR_X) then
    full := Int64(d and m) - Int64(s and m) - 1
  else
    full := Int64(d and m) - Int64(s and m);
  res := LongWord(full) and m;
  m68k_set_flag(c, SR_C, full < 0);
  m68k_set_flag(c, SR_X, full < 0);
  m68k_set_flag(c, SR_V, ((s xor d) and (d xor res) and sb) <> 0);
  m68k_set_nz(c, res, sz);
end;

function m68k_sign_extend(v: LongWord; sz: Integer): LongWord;
begin
  if sz = 1 then Result := LongWord(Int32(SmallInt(v and $FF)))
  else if sz = 2 then Result := LongWord(Int32(SmallInt(v and $FFFF)))
  else Result := v;
end;

{ ---------- condition codes ---------- }
function m68k_check_cc(c: PM68k; cc: Integer): Boolean;
var
  flN, flZ, flV, flC: Boolean;
begin
  flN := m68k_get_flag(c, SR_N); flZ := m68k_get_flag(c, SR_Z);
  flV := m68k_get_flag(c, SR_V); flC := m68k_get_flag(c, SR_C);
  case cc and 15 of
    0: Result := True;
    1: Result := False;
    2: Result := (not flC) and (not flZ);
    3: Result := flC or flZ;
    4: Result := not flC;
    5: Result := flC;
    6: Result := not flZ;
    7: Result := flZ;
    8: Result := not flV;
    9: Result := flV;
    10: Result := not flN;
    11: Result := flN;
    12: Result := flN = flV;
    13: Result := flN <> flV;
    14: Result := (not flZ) and (flN = flV);
    15: Result := flZ or (flN <> flV);
  else
    Result := False;
  end;
end;

{ ---------- exceptions ---------- }
{ a[7] is the live stack pointer within a step (synced from/to usp/ssp at
  step boundaries by sync_a7_in/sync_a7_out), so pushes always use a[7]. }
procedure push16(c: PM68k; v: Word);
begin
  Dec(c^.a[7], 2);
  m68k_write16(c, c^.a[7], v);
end;

procedure push32(c: PM68k; v: LongWord);
begin
  Dec(c^.a[7], 4);
  m68k_write32(c, c^.a[7], v);
end;

procedure m68k_push32_pub(c: PM68k; v: LongWord);
begin
  push32(c, v);
end;

{ 68000: exception frames are always pushed on the supervisor stack.
  If the CPU was in user mode, switch SR and a7 to the SSP first (the USP
  is preserved untouched, as on real hardware). }
procedure enter_supervisor_stack(c: PM68k);
begin
  if (c^.sr and SR_S) = 0 then
  begin
    c^.sr := c^.sr or SR_S;
    c^.a[7] := c^.ssp;
  end;
end;

procedure m68k_raise_exception(c: PM68k; vec: Integer);
var
  old_sr: Word;
  stack_pc, vaddr: LongWord;
begin
  old_sr := c^.sr;
  { 68000 stacked PC: illegal/privilege/lineA/lineF stack the address of
    the offending instruction; all other exceptions stack the next PC. }
  stack_pc := c^.pc;
  if (vec = 4) or (vec = 8) or (vec = 10) or (vec = 11) then
    stack_pc := c^.insn_pc;
  { 68000 exception frame: 32-bit PC then 16-bit SR (SR ends up at sp) }
  enter_supervisor_stack(c);
  push32(c, stack_pc);
  push16(c, old_sr);
  c^.sr := c^.sr or SR_S;
  c^.sr := c^.sr and (not SR_T);
  if (vec >= 24) and (vec <= 31) then { interrupts raise IPL to their level }
    c^.sr := (c^.sr and (not SR_IPL)) or Word((vec - 24) shl 8);
  vaddr := LongWord(vec) * 4;
  c^.pc := m68k_read32(c, vaddr);
end;

{ Bus error (vector 2): 68000 pushes an extended frame — SR, PC, instruction
  register, fault address, special status word (14 bytes total). }
procedure m68k_raise_bus_error(c: PM68k; pc: LongWord);
var
  m: PMachine;
  addr: LongWord;
  write, size: Integer;
  old_sr, status: Word;
  fc, rw, sz: Integer;
begin
  m := c^.m;
  addr := m^.bus_error_addr;
  write := m^.bus_error_write;
  size := m^.bus_error_size;
  old_sr := c^.sr;
  m^.bus_error_pending := 0;
  { status word: function code in bits 15-13 (6 = supervisor program fetch
    when the fault address is the PC itself, else 5 = supervisor data),
    R/W in bit 10 (1 = read), transfer size in bits 9-8 }
  if addr = pc then fc := 6 else fc := 5;
  if write <> 0 then rw := 0 else rw := 1;
  if size = 1 then sz := 1 else if size = 2 then sz := 2 else sz := 3;
  status := Word((fc shl 13) or (rw shl 10) or (sz shl 8));
  enter_supervisor_stack(c);
  push16(c, status);   { SP+12 }
  push32(c, addr);     { SP+8  }
  push16(c, 0);        { SP+6  instruction register (not tracked) }
  push32(c, pc);       { SP+2  }
  push16(c, old_sr);   { SP+0  }
  c^.sr := c^.sr or SR_S;
  c^.sr := c^.sr and (not SR_T);
  c^.sr := (c^.sr and (not SR_IPL)) or $0700; { bus error raises IPL to 7 }
  c^.pc := m68k_read32(c, 2 * 4);
end;

{ ---------- reset ---------- }
procedure m68k_reset(c: PM68k; m: PMachine);
begin
  FillChar(c^.d, SizeOf(c^.d), 0);
  FillChar(c^.a, SizeOf(c^.a), 0);
  c^.m := m;
  c^.ipl := 0;
  c^.stopped := 0;
  c^.halted := 0;
  c^.sr := $2700;
  c^.ssp := m68k_read32(c, 0);
  c^.usp := c^.ssp;
  c^.a[7] := c^.ssp;
  c^.pc := m68k_read32(c, 4);
  c^.cycles := 0;
end;

procedure m68k_set_ipl(c: PM68k; level: Integer);
begin
  c^.ipl := level and 7;
end;

procedure sync_a7_in(c: PM68k);
begin
  if (c^.sr and SR_S) <> 0 then c^.a[7] := c^.ssp else c^.a[7] := c^.usp;
end;

procedure sync_a7_out(c: PM68k);
begin
  if (c^.sr and SR_S) <> 0 then c^.ssp := c^.a[7] else c^.usp := c^.a[7];
end;

{ ---------- main step ---------- }
function m68k_step(c: PM68k): Integer;
var
  level, vec: Integer;
  old_sr: Word;
  op: Word;
  pc_before: LongWord;
begin
  if c^.halted <> 0 then
  begin
    add_cycles(c, 4);
    Exit(4);
  end;
  sync_a7_in(c);

  level := c^.ipl;
  if level > SrGetIpl(c^.sr) then
  begin
    if (level >= 1) and (level <= 7) then
    begin
      if Assigned(c^.iack) then vec := c^.iack(c^.m, level)
      else vec := 24 + level;
    end
    else
      vec := 24 + level;
    old_sr := c^.sr;
    c^.stopped := 0;
    enter_supervisor_stack(c);
    push32(c, c^.pc);
    push16(c, old_sr);
    c^.sr := c^.sr or SR_S;
    c^.sr := c^.sr and (not SR_T);
    c^.sr := (c^.sr and (not SR_IPL)) or Word(level shl 8);
    c^.pc := m68k_read32(c, LongWord(vec) * 4);
    if (c^.m <> nil) and (level = 4) then
      c^.m^.shifter.vbl_pending := 0;
    if c^.m <> nil then
      machine_update_ipl(c^.m);
    add_cycles(c, 44);
    sync_a7_out(c);
    Exit(44);
  end;

  if c^.stopped <> 0 then
  begin
    add_cycles(c, 4);
    if level > SrGetIpl(c^.sr) then
      c^.stopped := 0;
    Exit(4);
  end;

  pc_before := c^.pc;
  c^.insn_pc := pc_before;
  op := m68k_fetch16(c);
  if (c^.m <> nil) and (c^.m^.bus_error_pending <> 0) then
  begin
    m68k_raise_bus_error(c, pc_before);
    sync_a7_out(c);
    Exit(0);
  end;
  m68k_decode_ops(c, op);
  if (c^.m <> nil) and (c^.m^.bus_error_pending <> 0) then
  begin
    m68k_raise_bus_error(c, pc_before);
    sync_a7_out(c);
    Exit(0);
  end;
  sync_a7_out(c);
  Result := 0;
end;

{ ---------- effective address decode ---------- }
function decode_ea(c: PM68k; mode, reg, sz: Integer): Ea;
var
  e: Ea;
  inc_, dec_: LongWord;
  d: SmallInt;
  ext: Word;
  xn: Integer;
  idx: LongWord;
  a: LongWord;
begin
  e.mode := mode; e.reg := reg; e.is_reg := 0; e.addr := 0; e.size := sz;
  if mode <= 1 then
  begin
    e.is_reg := 1;
    Exit(e);
  end;
  case mode of
    2: begin
      e.addr := c^.a[reg];
    end;
    3: begin
      e.addr := c^.a[reg];
      if reg = 7 then
      begin
        if sz = 1 then inc_ := 2 else inc_ := LongWord(sz);
      end
      else inc_ := LongWord(sz);
      Inc(c^.a[reg], inc_);
    end;
    4: begin
      if reg = 7 then
      begin
        if sz = 1 then dec_ := 2 else dec_ := LongWord(sz);
      end
      else dec_ := LongWord(sz);
      Dec(c^.a[reg], dec_);
      e.addr := c^.a[reg];
    end;
    5: begin
      d := SmallInt(m68k_fetch16(c));
      e.addr := c^.a[reg] + LongWord(d);
      add_cycles(c, 4);
    end;
    6: begin
      ext := m68k_fetch16(c);
      xn := (ext shr 12) and 7;
      if (ext and $8000) <> 0 then idx := c^.a[xn] else idx := c^.d[xn];
      if (ext and $0800) = 0 then
        idx := LongWord(SmallInt(idx and $FFFF));
      d := SmallInt(ShortInt(Byte(ext and $FF))); { sign-extend d8 }
      e.addr := c^.a[reg] + idx + LongWord(d);
      add_cycles(c, 6);
    end;
    7: begin
      case reg of
        0: begin
          d := SmallInt(m68k_fetch16(c));
          e.addr := LongWord(Int32(d));
          add_cycles(c, 4);
        end;
        1: begin
          a := m68k_fetch32(c);
          e.addr := a;
          add_cycles(c, 8);
        end;
        2: begin
          d := SmallInt(m68k_fetch16(c));
          e.addr := c^.pc + LongWord(d) - 2;
          add_cycles(c, 4);
        end;
        3: begin
          ext := m68k_fetch16(c);
          xn := (ext shr 12) and 7;
          if (ext and $8000) <> 0 then idx := c^.a[xn] else idx := c^.d[xn];
          if (ext and $0800) = 0 then
            idx := LongWord(SmallInt(idx and $FFFF));
          d := SmallInt(ShortInt(Byte(ext and $FF))); { sign-extend d8 }
          e.addr := c^.pc - 2 + idx + LongWord(d);
          add_cycles(c, 6);
        end;
        4: begin
          e.is_reg := 2;
          if sz = 1 then e.addr := m68k_fetch16(c) and $FF
          else if sz = 2 then e.addr := m68k_fetch16(c)
          else e.addr := m68k_fetch32(c);
        end;
      end;
    end;
  end;
  Result := e;
end;

function m68k_decode_ea_pub(c: PM68k; mode, reg, sz: Integer): Ea;
begin
  Result := decode_ea(c, mode, reg, sz);
end;

function m68k_ea_read(c: PM68k; e: PEa; sz: Integer): LongWord;
begin
  if e^.is_reg = 1 then
  begin
    if e^.mode = 0 then Exit(c^.d[e^.reg] and mask_of(sz));
    Exit(c^.a[e^.reg] and mask_of(sz));
  end;
  if e^.is_reg = 2 then
    Exit(e^.addr and mask_of(sz));
  add_cycles(c, 4);
  if sz = 1 then Exit(m68k_read8(c, e^.addr));
  if sz = 2 then Exit(m68k_read16(c, e^.addr));
  Result := m68k_read32(c, e^.addr);
end;

procedure m68k_ea_write(c: PM68k; e: PEa; val: LongWord; sz: Integer);
var
  m: LongWord;
begin
  if e^.is_reg = 1 then
  begin
    if e^.mode = 0 then
    begin
      m := mask_of(sz);
      c^.d[e^.reg] := (c^.d[e^.reg] and (not m)) or (val and m);
    end
    else
    begin
      if sz = 2 then c^.a[e^.reg] := LongWord(Int32(SmallInt(val and $FFFF)))
      else c^.a[e^.reg] := val;
    end;
    Exit;
  end;
  add_cycles(c, 4);
  if sz = 1 then m68k_write8(c, e^.addr, val and $FF)
  else if sz = 2 then m68k_write16(c, e^.addr, val and $FFFF)
  else m68k_write32(c, e^.addr, val);
end;

{ ============================================================
   Instruction decoder (ported from m68k_ops.c)
   ============================================================ }

function sz_of(s: Integer): Integer;
begin
  if s = 0 then Result := 1
  else if s = 1 then Result := 2
  else Result := 4;
end;

function smask(sz: Integer): LongWord;
begin
  Result := mask_of(sz);
end;

function do_add(c: PM68k; s, d: LongWord; sz: Integer; set_x: Boolean): LongWord;
var
  m, r: LongWord;
  full: QWord;
begin
  m := smask(sz);
  if set_x then
  begin
    if m68k_get_flag(c, SR_X) then
      full := QWord(s and m) + QWord(d and m) + 1
    else
      full := QWord(s and m) + QWord(d and m);
    r := LongWord(full) and m;
    m68k_set_nzxc_add(c, s, d, r, sz, True);
    Exit(r);
  end;
  full := QWord(s and m) + QWord(d and m);
  r := LongWord(full) and m;
  m68k_set_nzxc_add(c, s, d, r, sz, False);
  Result := r;
end;

function do_sub(c: PM68k; s, d: LongWord; sz: Integer; set_x: Boolean): LongWord;
var
  m, r: LongWord;
  full: Int64;
begin
  m := smask(sz);
  if set_x and m68k_get_flag(c, SR_X) then
    full := Int64(d and m) - Int64(s and m) - 1
  else
    full := Int64(d and m) - Int64(s and m);
  r := LongWord(full) and m;
  m68k_set_nzxc_sub(c, s, d, r, sz, set_x);
  Result := r;
end;

function do_logic(c: PM68k; r: LongWord; sz: Integer): LongWord;
begin
  m68k_set_flag(c, SR_V, False);
  m68k_set_flag(c, SR_C, False);
  m68k_set_nz(c, r, sz);
  Result := r;
end;

procedure op_immediate(c: PM68k; op: Word);
var
  kind, mode, reg, bit, esz, sub, size_code, size: Integer;
  iw: Word;
  e: Ea;
  v, imm, old, r: LongWord;
begin
  { static bit ops: 0000 1000 kk mmm rrr }
  if (op and $0F00) = $0800 then
  begin
    kind := (op shr 6) and 3;
    mode := (op shr 3) and 7;
    reg := op and 7;
    iw := m68k_fetch16(c);
    bit := iw and 31;
    if mode = 0 then esz := 4 else esz := 1;
    if mode <> 0 then bit := bit and 7;
    e := m68k_decode_ea_pub(c, mode, reg, esz);
    v := m68k_ea_read(c, @e, esz);
    m68k_set_flag(c, SR_Z, ((v shr bit) and 1) = 0);
    case kind of
      1: m68k_ea_write(c, @e, v xor (LongWord(1) shl bit), esz);
      2: m68k_ea_write(c, @e, v and (not (LongWord(1) shl bit)), esz);
      3: m68k_ea_write(c, @e, v or (LongWord(1) shl bit), esz);
    end;
    Exit;
  end;
  { dynamic bit ops }
  if (op and $0100) <> 0 then
  begin
    kind := (op shr 6) and 3;
    bit := c^.d[(op shr 9) and 7] and 31;
    mode := (op shr 3) and 7;
    reg := op and 7;
    if mode = 0 then esz := 4 else esz := 1;
    if mode <> 0 then bit := bit and 7;
    e := m68k_decode_ea_pub(c, mode, reg, esz);
    v := m68k_ea_read(c, @e, esz);
    m68k_set_flag(c, SR_Z, ((v shr bit) and 1) = 0);
    case kind of
      1: m68k_ea_write(c, @e, v xor (LongWord(1) shl bit), esz);
      2: m68k_ea_write(c, @e, v and (not (LongWord(1) shl bit)), esz);
      3: m68k_ea_write(c, @e, v or (LongWord(1) shl bit), esz);
    end;
    Exit;
  end;
  sub := (op shr 9) and 7;
  size_code := (op shr 6) and 3;
  if size_code = 3 then size_code := 2;
  size := sz_of(size_code);
  mode := (op shr 3) and 7;
  reg := op and 7;
  { immediate to CCR (ea=$3C, size bits 00) or SR (size bits 11, privileged) }
  if (mode = 7) and (reg = 4) and ((sub = 0) or (sub = 1) or (sub = 5)) then
  begin
    imm := m68k_fetch16(c);
    if (op and $00C0) = $00C0 then
    begin
      if (c^.sr and SR_S) = 0 then
      begin
        m68k_raise_exception(c, 8);
        Exit;
      end;
      case sub of
        0: c^.sr := c^.sr or imm;
        1: c^.sr := c^.sr and imm;
        5: c^.sr := c^.sr xor imm;
      end;
    end
    else
    begin
      case sub of
        0: c^.sr := (c^.sr and $FF00) or ((c^.sr or imm) and $FF);
        1: c^.sr := (c^.sr and $FF00) or ((c^.sr and imm) and $FF);
        5: c^.sr := (c^.sr and $FF00) or ((c^.sr xor imm) and $FF);
      end;
    end;
    Exit;
  end;
  if size = 1 then imm := m68k_fetch16(c) and $FF
  else if size = 2 then imm := m68k_fetch16(c)
  else imm := m68k_fetch32(c);
  e := m68k_decode_ea_pub(c, mode, reg, size);
  old := m68k_ea_read(c, @e, size);
  r := old;
  case sub of
    0: r := do_logic(c, (old or imm) and smask(size), size);
    1: r := do_logic(c, (old and imm) and smask(size), size);
    2: r := do_sub(c, imm, old, size, False);
    3: r := do_add(c, imm, old, size, False);
    6: begin do_sub(c, imm, old, size, False); Exit; end;
    5: r := do_logic(c, (old xor imm) and smask(size), size);
  else
    m68k_raise_exception(c, 4);
    Exit;
  end;
  if sub <> 6 then
    m68k_ea_write(c, @e, r, size);
end;

procedure move_generic(c: PM68k; op: Word; size: Integer);
var
  dst_reg, dst_mode, src_mode, src_reg: Integer;
  src, dst: Ea;
  v: LongWord;
begin
  dst_reg := (op shr 9) and 7;
  dst_mode := (op shr 6) and 7;
  src_mode := (op shr 3) and 7;
  src_reg := op and 7;
  src := m68k_decode_ea_pub(c, src_mode, src_reg, size);
  v := m68k_ea_read(c, @src, size);
  if dst_mode = 1 then
    dst := m68k_decode_ea_pub(c, dst_mode, dst_reg, 4)
  else
    dst := m68k_decode_ea_pub(c, dst_mode, dst_reg, size);
  if (dst_mode = 1) and (size = 1) then
    size := 2;
  m68k_ea_write(c, @dst, v, size);
  { flags: MOVE sets N/Z, clears V/C; MOVEA (An destination) affects no flags }
  if dst_mode <> 1 then
  begin
    m68k_set_flag(c, SR_V, False);
    m68k_set_flag(c, SR_C, False);
    m68k_set_nz(c, v, size);
  end;
end;

procedure op_move_byte(c: PM68k; op: Word);
begin
  move_generic(c, op, 1);
end;

procedure op_move_long_word(c: PM68k; op: Word; top: Integer);
begin
  if top = 2 then move_generic(c, op, 4)
  else move_generic(c, op, 2);
end;

procedure op_or_div_addx(c: PM68k; op: Word);
var
  reg, mode, sreg, size, dir: Integer;
  e: Ea;
  src, d, s, q, r: LongWord;
  ss: SmallInt;
  dd, qq, rem: Int32;
  res: LongWord;
begin
  reg := (op shr 9) and 7;
  mode := (op shr 3) and 7;
  sreg := op and 7;
  if (op and $01C0) = $00C0 then
  begin
    { DIVU.W <ea>,Dn — opmode 011 }
    e := m68k_decode_ea_pub(c, mode, sreg, 2);
    s := m68k_ea_read(c, @e, 2) and $FFFF;
    if s = 0 then begin m68k_raise_exception(c, 5); Exit; end;
    d := c^.d[reg];
    q := d div s;
    r := d mod s;
    m68k_set_flag(c, SR_C, False);
    if q > $FFFF then
      m68k_set_flag(c, SR_V, True) { overflow: destination unchanged }
    else
    begin
      res := (r shl 16) or q;
      c^.d[reg] := res;
      m68k_set_flag(c, SR_V, False);
      m68k_set_flag(c, SR_N, (q and $8000) <> 0);
      m68k_set_flag(c, SR_Z, res = 0);
    end;
    Exit;
  end;
  if (op and $01C0) = $01C0 then
  begin
    { DIVS.W <ea>,Dn — opmode 111 }
    e := m68k_decode_ea_pub(c, mode, sreg, 2);
    ss := SmallInt(m68k_ea_read(c, @e, 2));
    if ss = 0 then begin m68k_raise_exception(c, 5); Exit; end;
    dd := Int32(c^.d[reg]); { full 32-bit signed dividend }
    m68k_set_flag(c, SR_C, False);
    if (dd = Int32($80000000)) and (ss = -1) then
    begin
      { quotient 2^31 overflows 16 bits }
      m68k_set_flag(c, SR_V, True);
      Exit;
    end;
    qq := dd div ss;
    rem := dd mod ss;
    if (qq > 32767) or (qq < -32768) then
      m68k_set_flag(c, SR_V, True) { overflow: destination unchanged }
    else
    begin
      res := (LongWord(rem and $FFFF) shl 16) or LongWord(qq and $FFFF);
      c^.d[reg] := res;
      m68k_set_flag(c, SR_V, False);
      m68k_set_flag(c, SR_N, qq < 0);
      m68k_set_flag(c, SR_Z, res = 0);
    end;
    Exit;
  end;
  if ((op and $0130) = $0100) or ((op and $0138) = $0108) then
  begin
    { SBCD }
    if mode = 0 then
    begin
      s := c^.d[sreg] and $FF;
      d := c^.d[reg] and $FF;
      r := d - s - LongWord(Ord(m68k_get_flag(c, SR_X))) ;
      m68k_set_flag(c, SR_X, Int32(r) < 0);
      m68k_set_flag(c, SR_C, Int32(r) < 0);
      c^.d[reg] := (c^.d[reg] and $FFFFFF00) or (r and $FF);
      m68k_set_nz(c, r and $FF, 1);
    end;
    Exit;
  end;
  size := sz_of((op shr 6) and 3);
  dir := (op shr 8) and 1;
  if dir = 0 then
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := m68k_ea_read(c, @e, size);
    r := do_logic(c, (c^.d[reg] or s) and smask(size), size);
    c^.d[reg] := (c^.d[reg] and (not smask(size))) or r;
  end
  else
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := c^.d[reg] and smask(size);
    d := m68k_ea_read(c, @e, size);
    r := do_logic(c, (d or s) and smask(size), size);
    m68k_ea_write(c, @e, r, size);
  end;
end;

procedure op_sub(c: PM68k; op: Word);
var
  reg, mode, sreg, size, dir: Integer;
  e: Ea;
  s, d, old, r, v: LongWord;
  m: LongWord;
begin
  reg := (op shr 9) and 7;
  mode := (op shr 3) and 7;
  sreg := op and 7;
  if (op and $00C0) = $00C0 then
  begin
    if (op and $0100) <> 0 then size := 4 else size := 2;
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    v := m68k_ea_read(c, @e, size);
    if size = 2 then v := LongWord(Int32(SmallInt(v and $FFFF)));
    Dec(c^.a[reg], v);
    Exit;
  end;
  if (op and $0130) = $0100 then
  begin
    size := sz_of((op shr 6) and 3);
    if mode = 0 then
    begin
      s := c^.d[sreg] and smask(size);
      d := c^.d[reg] and smask(size);
    end
    else
    begin
      Dec(c^.a[sreg], LongWord(size));
      Dec(c^.a[reg], LongWord(size));
      if size = 1 then
      begin
        s := m68k_read8(c, c^.a[sreg]);
        d := m68k_read8(c, c^.a[reg]);
      end
      else if size = 2 then
      begin
        s := m68k_read16(c, c^.a[sreg]);
        d := m68k_read16(c, c^.a[reg]);
      end
      else
      begin
        s := m68k_read32(c, c^.a[sreg]);
        d := m68k_read32(c, c^.a[reg]);
      end;
    end;
    r := do_sub(c, s, d, size, True);
    if mode = 0 then
    begin
      m := smask(size);
      c^.d[reg] := (c^.d[reg] and (not m)) or r;
    end
    else
    begin
      if size = 1 then m68k_write8(c, c^.a[reg], r)
      else if size = 2 then m68k_write16(c, c^.a[reg], r)
      else m68k_write32(c, c^.a[reg], r);
    end;
    Exit;
  end;
  size := sz_of((op shr 6) and 3);
  dir := (op shr 8) and 1;
  if dir = 0 then
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := m68k_ea_read(c, @e, size);
    d := c^.d[reg] and smask(size);
    r := do_sub(c, s, d, size, False);
    c^.d[reg] := (c^.d[reg] and (not smask(size))) or r;
  end
  else
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := c^.d[reg] and smask(size);
    old := m68k_ea_read(c, @e, size);
    r := do_sub(c, s, old, size, False);
    m68k_ea_write(c, @e, r, size);
  end;
end;

procedure op_eor_cmp_chk(c: PM68k; op: Word);
var
  reg, mode, sreg, size: Integer;
  e: Ea;
  s, d, v: LongWord;
begin
  reg := (op shr 9) and 7;
  mode := (op shr 3) and 7;
  sreg := op and 7;
  if (op and $00C0) = $00C0 then
  begin
    if (op and $0100) <> 0 then size := 4 else size := 2;
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    v := m68k_ea_read(c, @e, size);
    if size = 2 then v := LongWord(Int32(SmallInt(v and $FFFF)));
    do_sub(c, v, c^.a[reg], 4, False);
    Exit;
  end;
  if ((op and $0100) <> 0) and (mode = 1) then
  begin
    size := sz_of((op shr 6) and 3);
    if size = 1 then s := m68k_read8(c, c^.a[sreg])
    else if size = 2 then s := m68k_read16(c, c^.a[sreg])
    else s := m68k_read32(c, c^.a[sreg]);
    if sreg = 7 then
    begin
      if size = 1 then Inc(c^.a[sreg], 2) else Inc(c^.a[sreg], LongWord(size));
    end
    else Inc(c^.a[sreg], LongWord(size));
    if size = 1 then d := m68k_read8(c, c^.a[reg])
    else if size = 2 then d := m68k_read16(c, c^.a[reg])
    else d := m68k_read32(c, c^.a[reg]);
    if reg = 7 then
    begin
      if size = 1 then Inc(c^.a[reg], 2) else Inc(c^.a[reg], LongWord(size));
    end
    else Inc(c^.a[reg], LongWord(size));
    do_sub(c, s, d, size, False);
    Exit;
  end;
  if (op and $0100) <> 0 then
  begin
    size := sz_of((op shr 6) and 3);
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := c^.d[reg] and smask(size);
    d := m68k_ea_read(c, @e, size);
    m68k_ea_write(c, @e, do_logic(c, (d xor s) and smask(size), size), size);
    Exit;
  end;
  size := sz_of((op shr 6) and 3);
  e := m68k_decode_ea_pub(c, mode, sreg, size);
  s := m68k_ea_read(c, @e, size);
  do_sub(c, s, c^.d[reg] and smask(size), size, False);
end;

procedure op_and_mul_eor(c: PM68k; op: Word);
var
  reg, mode, sreg, size, dir, opmode: Integer;
  e: Ea;
  s, d, old, r, a, b, x, lo, hi, carry, t: LongWord;
  res: Byte;
begin
  reg := (op shr 9) and 7;
  mode := (op shr 3) and 7;
  sreg := op and 7;
  opmode := (op shr 6) and 7;
  if (opmode = 3) or (opmode = 7) then
  begin
    { MULU (011) / MULS (111) }
    if mode = 1 then begin m68k_raise_exception(c, 4); Exit; end; { An direct illegal }
    e := m68k_decode_ea_pub(c, mode, sreg, 2);
    s := m68k_ea_read(c, @e, 2);
    if opmode = 7 then
      c^.d[reg] := LongWord(Int32(SmallInt(s and $FFFF)) * Int32(SmallInt(c^.d[reg] and $FFFF)))
    else
      c^.d[reg] := (s and $FFFF) * (c^.d[reg] and $FFFF);
    m68k_set_flag(c, SR_V, False);
    m68k_set_flag(c, SR_C, False);
    m68k_set_nz(c, c^.d[reg], 4);
    Exit;
  end;
  if (opmode = 4) and (mode <= 1) then
  begin
    { ABCD (opmode 100, mode 000=Dn / 001=-(An)) }
    if m68k_get_flag(c, SR_X) then x := 1 else x := 0;
    if mode = 0 then
    begin
      a := c^.d[sreg] and $FF;
      b := c^.d[reg] and $FF;
    end
    else
    begin
      Dec(c^.a[sreg]);
      Dec(c^.a[reg]);
      a := m68k_read8(c, c^.a[sreg]);
      b := m68k_read8(c, c^.a[reg]);
    end;
    lo := (b and $F) + (a and $F) + x;
    carry := 0;
    if lo > 9 then lo := lo + 6;
    hi := (b shr 4) + (a shr 4) + Ord(lo > $F);
    if hi > 9 then begin hi := hi + 6; carry := 1; end;
    res := Byte(((hi and $F) shl 4) or (lo and $F));
    m68k_set_flag(c, SR_X, carry <> 0);
    m68k_set_flag(c, SR_C, carry <> 0);
    if mode = 0 then
      c^.d[reg] := (c^.d[reg] and $FFFFFF00) or res
    else
      m68k_write8(c, c^.a[reg], res);
    m68k_set_flag(c, SR_Z, (res = 0) and m68k_get_flag(c, SR_Z));
    Exit;
  end;
  if (opmode = 5) and (mode = 0) then
  begin
    { EXG Dn,Dm }
    t := c^.d[reg]; c^.d[reg] := c^.d[sreg]; c^.d[sreg] := t;
    Exit;
  end;
  if (opmode = 5) and (mode = 1) then
  begin
    { EXG An,Am }
    t := c^.a[reg]; c^.a[reg] := c^.a[sreg]; c^.a[sreg] := t;
    Exit;
  end;
  if (opmode = 6) and (mode = 1) then
  begin
    { EXG Dn,An }
    t := c^.d[reg]; c^.d[reg] := c^.a[sreg]; c^.a[sreg] := t;
    Exit;
  end;
  if (mode = 1) or ((opmode = 6) and (mode = 0)) then
  begin
    { An direct / 0xC180: illegal }
    m68k_raise_exception(c, 4);
    Exit;
  end;
  { AND: opmode 000/001/010 = <ea>->Dn, 100/101/110 = Dn-><ea> }
  size := sz_of(opmode and 3);
  dir := opmode shr 2;
  if dir = 0 then
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := m68k_ea_read(c, @e, size);
    r := do_logic(c, (c^.d[reg] and s) and smask(size), size);
    c^.d[reg] := (c^.d[reg] and (not smask(size))) or r;
  end
  else
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := c^.d[reg] and smask(size);
    old := m68k_ea_read(c, @e, size);
    r := do_logic(c, (old and s) and smask(size), size);
    m68k_ea_write(c, @e, r, size);
  end;
end;

procedure op_add(c: PM68k; op: Word);
var
  reg, mode, sreg, size, dir: Integer;
  e: Ea;
  s, d, old, r, v: LongWord;
  m: LongWord;
begin
  reg := (op shr 9) and 7;
  mode := (op shr 3) and 7;
  sreg := op and 7;
  if (op and $00C0) = $00C0 then
  begin
    if (op and $0100) <> 0 then size := 4 else size := 2;
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    v := m68k_ea_read(c, @e, size);
    if size = 2 then v := LongWord(Int32(SmallInt(v and $FFFF)));
    Inc(c^.a[reg], v);
    Exit;
  end;
  if (op and $0130) = $0100 then
  begin
    size := sz_of((op shr 6) and 3);
    if mode = 0 then
    begin
      s := c^.d[sreg] and smask(size);
      d := c^.d[reg] and smask(size);
    end
    else
    begin
      Dec(c^.a[sreg], LongWord(size));
      Dec(c^.a[reg], LongWord(size));
      if size = 1 then
      begin
        s := m68k_read8(c, c^.a[sreg]);
        d := m68k_read8(c, c^.a[reg]);
      end
      else if size = 2 then
      begin
        s := m68k_read16(c, c^.a[sreg]);
        d := m68k_read16(c, c^.a[reg]);
      end
      else
      begin
        s := m68k_read32(c, c^.a[sreg]);
        d := m68k_read32(c, c^.a[reg]);
      end;
    end;
    r := do_add(c, s, d, size, True);
    if mode = 0 then
    begin
      m := smask(size);
      c^.d[reg] := (c^.d[reg] and (not m)) or r;
    end
    else
    begin
      if size = 1 then m68k_write8(c, c^.a[reg], r)
      else if size = 2 then m68k_write16(c, c^.a[reg], r)
      else m68k_write32(c, c^.a[reg], r);
    end;
    Exit;
  end;
  size := sz_of((op shr 6) and 3);
  dir := (op shr 8) and 1;
  if dir = 0 then
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := m68k_ea_read(c, @e, size);
    d := c^.d[reg] and smask(size);
    r := do_add(c, s, d, size, False);
    c^.d[reg] := (c^.d[reg] and (not smask(size))) or r;
  end
  else
  begin
    e := m68k_decode_ea_pub(c, mode, sreg, size);
    s := c^.d[reg] and smask(size);
    old := m68k_ea_read(c, @e, size);
    r := do_add(c, s, old, size, False);
    m68k_ea_write(c, @e, r, size);
  end;
end;

procedure op_shift(c: PM68k; op: Word);
var
  reg, size_code, size, type_, dr, ir, count, i, real_type, new_c, x: Integer;
  mode, sreg: Integer;
  e: Ea;
  v, r, m, sb: LongWord;
  b: Integer;
begin
  reg := op and 7;
  size_code := (op shr 6) and 3;
  size := sz_of(size_code);
  type_ := (op shr 3) and 3;
  dr := (op shr 8) and 1;
  ir := (op shr 5) and 1;

  if (op and $00C0) = $00C0 then
  begin
    { memory shift: one bit only }
    mode := (op shr 3) and 7;
    sreg := op and 7;
    e := m68k_decode_ea_pub(c, mode, sreg, 2);
    v := m68k_ea_read(c, @e, 2);
    real_type := (op shr 9) and 3;
    m := $FFFF;
    if dr <> 0 then
    begin
      if real_type = 0 then
      begin
        m68k_set_flag(c, SR_C, (v and $8000) <> 0);
        m68k_set_flag(c, SR_X, (v and $8000) <> 0);
        r := (v shl 1) and m;
        m68k_set_flag(c, SR_V, ((v xor r) and $8000) <> 0);
      end
      else if real_type = 1 then
      begin
        m68k_set_flag(c, SR_C, (v and $8000) <> 0);
        m68k_set_flag(c, SR_X, (v and $8000) <> 0);
        r := (v shl 1) and m;
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 2 then
      begin
        if m68k_get_flag(c, SR_X) then x := 1 else x := 0;
        m68k_set_flag(c, SR_C, (v and $8000) <> 0);
        m68k_set_flag(c, SR_X, (v and $8000) <> 0);
        r := ((v shl 1) or LongWord(x)) and m;
      end
      else
      begin
        b := (v shr 15) and 1;
        m68k_set_flag(c, SR_C, b = 1);
        r := ((v shl 1) or LongWord(b)) and m;
      end;
    end
    else
    begin
      if real_type = 0 then
      begin
        m68k_set_flag(c, SR_C, (v and 1) <> 0);
        m68k_set_flag(c, SR_X, (v and 1) <> 0);
        r := (v shr 1) or (v and $8000);
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 1 then
      begin
        m68k_set_flag(c, SR_C, (v and 1) <> 0);
        m68k_set_flag(c, SR_X, (v and 1) <> 0);
        r := v shr 1;
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 2 then
      begin
        if m68k_get_flag(c, SR_X) then x := 1 else x := 0;
        m68k_set_flag(c, SR_C, (v and 1) <> 0);
        m68k_set_flag(c, SR_X, (v and 1) <> 0);
        if x <> 0 then r := (v shr 1) or $8000 else r := v shr 1;
      end
      else
      begin
        b := v and 1;
        m68k_set_flag(c, SR_C, b = 1);
        if b <> 0 then r := (v shr 1) or $8000 else r := v shr 1;
      end;
    end;
    m68k_set_nz(c, r, 2);
    m68k_ea_write(c, @e, r, 2);
    Exit;
  end;

  { register shift/rotate }
  if ir <> 0 then count := c^.d[(op shr 9) and 7] and 63
  else
  begin
    count := (op shr 9) and 7;
    if count = 0 then count := 8;
  end;
  v := c^.d[reg] and smask(size);
  r := v;
  real_type := type_;
  m := smask(size);
  if size = 1 then sb := $80 else if size = 2 then sb := $8000 else sb := $80000000;
  for i := 0 to count - 1 do
  begin
    new_c := 0;
    if m68k_get_flag(c, SR_X) then x := 1 else x := 0;
    if dr <> 0 then
    begin
      if real_type = 0 then
      begin
        new_c := Ord((r and sb) <> 0);
        r := (r shl 1) and m;
        m68k_set_flag(c, SR_V, m68k_get_flag(c, SR_V) or (new_c <> Ord((r and sb) <> 0)));
      end
      else if real_type = 1 then
      begin
        new_c := Ord((r and sb) <> 0);
        r := (r shl 1) and m;
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 2 then
      begin
        new_c := Ord((r and sb) <> 0);
        r := ((r shl 1) or LongWord(x)) and m;
        m68k_set_flag(c, SR_X, new_c = 1);
      end
      else
      begin
        new_c := Ord((r and sb) <> 0);
        r := ((r shl 1) or LongWord(new_c)) and m;
      end;
    end
    else
    begin
      if real_type = 0 then
      begin
        new_c := r and 1;
        r := (r shr 1) or (r and sb);
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 1 then
      begin
        new_c := r and 1;
        r := r shr 1;
        m68k_set_flag(c, SR_V, False);
      end
      else if real_type = 2 then
      begin
        new_c := r and 1;
        if x <> 0 then r := (r shr 1) or sb else r := r shr 1;
        m68k_set_flag(c, SR_X, new_c = 1);
      end
      else
      begin
        new_c := r and 1;
        if new_c <> 0 then r := (r shr 1) or sb else r := r shr 1;
      end;
    end;
    m68k_set_flag(c, SR_C, new_c = 1);
    if real_type <> 3 then
      { AS/LS/ROX set X to the last bit shifted out; RO leaves X alone }
      m68k_set_flag(c, SR_X, new_c = 1);
  end;
  if count = 0 then
    m68k_set_flag(c, SR_V, False)
  else if real_type <> 2 then
    m68k_set_flag(c, SR_V, False);
  m68k_set_nz(c, r, size);
  c^.d[reg] := (c^.d[reg] and (not m)) or r;
end;

function is_supervisor(c: PM68k): Boolean;
begin
  Result := (c^.sr and SR_S) <> 0;
end;

procedure ea_unary(c: PM68k; op: Word; kind: Integer);
var
  size, mode, reg: Integer;
  e: Ea;
  old, r: LongWord;
begin
  size := sz_of((op shr 6) and 3);
  mode := (op shr 3) and 7;
  reg := op and 7;
  e := m68k_decode_ea_pub(c, mode, reg, size);
  old := m68k_ea_read(c, @e, size);
  case kind of
    0: r := do_sub(c, old, 0, size, True);
    1: begin
      r := 0;
      m68k_set_flag(c, SR_V, False);
      m68k_set_flag(c, SR_C, False);
      m68k_set_nz(c, 0, size);
    end;
    2: r := do_sub(c, old, 0, size, False);
    3: r := do_logic(c, (not old) and smask(size), size);
  else
    r := old;
  end;
  m68k_ea_write(c, @e, r, size);
end;

procedure op_misc(c: PM68k; op: Word);
var
  mode, reg, m7, r7, dn, size, areg, cc, i, j, x, dir, kind, b: Integer;
  e: Ea;
  s, sv, dv, r: LongWord;
  d: SmallInt;
  sp, target, nsr, npc, ccr: LongWord;
  v: Word;
  mask: Word;
  addr: LongWord;
  v32: LongWord;
begin
  mode := (op shr 3) and 7;
  reg := op and 7;

  { JMP / JSR }
  if (op and $FFC0) = $4EC0 then
  begin
    e := m68k_decode_ea_pub(c, mode, reg, 4);
    if e.is_reg <> 0 then c^.pc := c^.a[reg] else c^.pc := e.addr;
    Exit;
  end;
  if (op and $FFC0) = $4E80 then
  begin
    e := m68k_decode_ea_pub(c, mode, reg, 4);
    if e.is_reg <> 0 then target := c^.a[reg] else target := e.addr;
    Dec(c^.a[7], 4); { a[7] is the live SP within a step }
    m68k_write32(c, c^.a[7], c^.pc);
    c^.pc := target;
    Exit;
  end;
  { CHK.W <ea>,Dn : 0100 ddd 110 mmm rrr (bits 8-6 = 110, base $4180 —
    verified against Musashi; $4100-base is 68020+ CHK.L, not 68000) }
  m7 := (op shr 3) and 7;
  r7 := op and 7;
  if (op and $F1C0) = $4180 then
  begin
    dn := (op shr 9) and 7;
    e := m68k_decode_ea_pub(c, m7, r7, 2);
    s := m68k_ea_read(c, @e, 2);
    sv := LongWord(Int32(SmallInt(s and $FFFF)));
    dv := LongWord(Int32(SmallInt(c^.d[dn] and $FFFF)));
    if (Int32(dv) < 0) or (Int32(dv) > Int32(sv)) then
    begin
      m68k_raise_exception(c, 6);
      Exit;
    end;
    m68k_set_flag(c, SR_N, Int32(dv) < 0);
    m68k_set_flag(c, SR_Z, dv = 0);
    m68k_set_flag(c, SR_V, False);
    m68k_set_flag(c, SR_C, False);
    Exit;
  end;
  { LEA }
  if (op and $01C0) = $01C0 then
  begin
    areg := (op shr 9) and 7;
    e := m68k_decode_ea_pub(c, mode, reg, 4);
    if e.is_reg <> 0 then c^.a[areg] := c^.a[reg] else c^.a[areg] := e.addr;
    Exit;
  end;
  { TRAP #n }
  if (op and $FFF0) = $4E40 then
  begin
    m68k_raise_exception(c, 32 + (op and 15));
    Exit;
  end;
  case op and $FFF8 of
    $4E50: begin { LINK An,#d (not privileged on 68000) }
      d := SmallInt(m68k_fetch16(c));
      sp := c^.a[7]; { LINK: current sp (synced at step start) }
      m68k_write32(c, sp - 4, c^.a[reg]);
      c^.a[reg] := sp - 4;
      c^.a[7] := sp - 4 + LongWord(d);
      Exit;
    end;
    $4E58: begin { UNLK An (not privileged on 68000) }
      c^.a[7] := c^.a[reg];
      c^.a[reg] := m68k_read32(c, c^.a[7]);
      Inc(c^.a[7], 4);
      Exit;
    end;
    $4E60: begin { MOVE USP }
      if not is_supervisor(c) then begin m68k_raise_exception(c, 8); Exit; end;
      c^.usp := c^.a[reg];
      Exit;
    end;
    $4E68: begin
      if not is_supervisor(c) then begin m68k_raise_exception(c, 8); Exit; end;
      c^.a[reg] := c^.usp;
      Exit;
    end;
  end;
  case op of
    $4E70: begin if not is_supervisor(c) then m68k_raise_exception(c, 8); Exit; end;
    $4E71: Exit; { NOP }
    $4E72: begin { STOP }
      if not is_supervisor(c) then begin m68k_raise_exception(c, 8); Exit; end;
      v := m68k_fetch16(c);
      c^.sr := v;
      c^.stopped := 1;
      Exit;
    end;
    $4E73: begin { RTE }
      if not is_supervisor(c) then begin m68k_raise_exception(c, 8); Exit; end;
      sp := c^.a[7];
      nsr := m68k_read16(c, sp); Inc(sp, 2);
      npc := m68k_read32(c, sp); Inc(sp, 4);
      c^.ssp := sp; { SSP advances past the frame }
      c^.sr := Word(nsr);
      c^.pc := npc;
      { Returning to user mode: a7 comes from the preserved USP.
        Set it here so sync_a7_out does not clobber usp with the SSP. }
      if (Word(nsr) and SR_S) <> 0 then c^.a[7] := sp else c^.a[7] := c^.usp;
      Exit;
    end;
    $4E75: begin { RTS }
      c^.pc := m68k_read32(c, c^.a[7]);
      Inc(c^.a[7], 4);
      Exit;
    end;
    $4E76: begin { TRAPV }
      if m68k_get_flag(c, SR_V) then m68k_raise_exception(c, 7);
      Exit;
    end;
    $4E77: begin { RTR }
      ccr := m68k_read16(c, c^.a[7]);
      Inc(c^.a[7], 2);
      c^.pc := m68k_read32(c, c^.a[7]);
      Inc(c^.a[7], 4);
      c^.sr := (c^.sr and $FF00) or Word(ccr and $FF);
      Exit;
    end;
  end;
  { MOVE from SR / to CCR / to SR }
  if (op and $FFC0) = $40C0 then
  begin
    e := m68k_decode_ea_pub(c, mode, reg, 2);
    m68k_ea_write(c, @e, c^.sr, 2);
    Exit;
  end;
  if (op and $FFC0) = $44C0 then
  begin
    { MOVE to CCR: touches only the user byte, not privileged on 68000 }
    e := m68k_decode_ea_pub(c, mode, reg, 2);
    v32 := m68k_ea_read(c, @e, 2);
    c^.sr := (c^.sr and $FF00) or Word(v32 and $FF);
    Exit;
  end;
  if (op and $FFC0) = $46C0 then
  begin
    if not is_supervisor(c) then begin m68k_raise_exception(c, 8); Exit; end;
    e := m68k_decode_ea_pub(c, mode, reg, 2);
    c^.sr := m68k_ea_read(c, @e, 2);
    Exit;
  end;
  if (op and $FFC0) = $42C0 then
  begin
    m68k_raise_exception(c, 4);
    Exit;
  end;
  { NBCD }
  if (op and $FFC0) = $4800 then
  begin
    e := m68k_decode_ea_pub(c, mode, reg, 1);
    s := m68k_ea_read(c, @e, 1);
    if m68k_get_flag(c, SR_X) then x := 1 else x := 0;
    r := $99 - s - x;
    m68k_set_flag(c, SR_X, r > $FF);
    m68k_set_flag(c, SR_C, r > $FF);
    m68k_ea_write(c, @e, r and $FF, 1);
    m68k_set_nz(c, r and $FF, 1);
    Exit;
  end;
  { SWAP }
  if (op and $FFF8) = $4840 then
  begin
    v32 := c^.d[reg];
    c^.d[reg] := (v32 shl 16) or (v32 shr 16);
    m68k_set_flag(c, SR_V, False);
    m68k_set_flag(c, SR_C, False);
    m68k_set_nz(c, c^.d[reg], 4);
    Exit;
  end;
  { PEA }
  if ((op and $FFC0) = $4840) and ((op and $38) <> 0) then
  begin
    e := m68k_decode_ea_pub(c, mode, reg, 4);
    Dec(c^.a[7], 4);
    if e.is_reg <> 0 then m68k_write32(c, c^.a[7], c^.a[reg])
    else m68k_write32(c, c^.a[7], e.addr);
    Exit;
  end;
  { EXT / MOVEM }
  if ((op and $FFF8) = $4880) or ((op and $FFF8) = $48C0) then
  begin
    if ((op shr 3) and 7) = 0 then
    begin
      if (op and $0040) <> 0 then
        c^.d[reg] := LongWord(Int32(SmallInt(c^.d[reg] and $FFFF)))
      else
        c^.d[reg] := LongWord(Int32(ShortInt(Byte(c^.d[reg] and $FF))));
      m68k_set_flag(c, SR_V, False);
      m68k_set_flag(c, SR_C, False);
      m68k_set_nz(c, c^.d[reg], 4);
      Exit;
    end;
  end;
  if (op and $4B80) = $4880 then
  begin
    if mode <> 0 then
    begin
      { MOVEM }
      dir := (op shr 10) and 1;
      if (op and $40) <> 0 then size := 4 else size := 2;
      mask := m68k_fetch16(c);
      if (dir = 0) and (mode = 4) then
      begin
        for i := 0 to 15 do
        begin
          if (mask and Word(1 shl i)) = 0 then Continue;
          Dec(c^.a[reg], LongWord(size));
          j := 15 - i;
          if j < 8 then v32 := c^.d[j] else v32 := c^.a[j - 8];
          if size = 2 then m68k_write16(c, c^.a[reg], Word(v32))
          else m68k_write32(c, c^.a[reg], v32);
        end;
        Exit;
      end;
      addr := c^.a[reg];
      if (mode <> 3) and (mode <> 4) then
      begin
        e := m68k_decode_ea_pub(c, mode, reg, size);
        addr := e.addr;
      end;
      { Mask word: predecrement reverses the bit order (bit 15 = D0 ..
        bit 0 = A7); all other modes use bit 0 = D0 .. bit 7 = D7,
        bit 8 = A0 .. bit 15 = A7. }
      if dir = 0 then
      begin
        { reg -> mem: D0 (bit 0) at the lowest address }
        for j := 0 to 15 do
        begin
          if (mask and Word(1 shl j)) = 0 then Continue;
          if j < 8 then v32 := c^.d[j] else v32 := c^.a[j - 8];
          if size = 2 then m68k_write16(c, addr, Word(v32))
          else m68k_write32(c, addr, v32);
          Inc(addr, LongWord(size));
        end;
        if mode = 3 then c^.a[reg] := addr;
      end
      else
      begin
        { mem -> reg: D0 (bit 0) from the lowest address }
        for j := 0 to 15 do
        begin
          if (mask and Word(1 shl j)) = 0 then Continue;
          if size = 2 then
          begin
            v32 := m68k_read16(c, addr);
            v32 := LongWord(Int32(SmallInt(v32 and $FFFF)));
          end
          else
            v32 := m68k_read32(c, addr);
          Inc(addr, LongWord(size));
          if j < 8 then c^.d[j] := v32 else c^.a[j - 8] := v32;
        end;
        if mode = 3 then c^.a[reg] := addr;
      end;
      Exit;
    end;
  end;
  { ILLEGAL }
  if op = $4AFC then
  begin
    m68k_raise_exception(c, 4);
    Exit;
  end;
  { TST / TAS }
  if (op and $FF00) = $4A00 then
  begin
    if (op and $00C0) = $00C0 then
    begin
      e := m68k_decode_ea_pub(c, mode, reg, 1);
      v32 := m68k_ea_read(c, @e, 1);
      m68k_set_flag(c, SR_V, False);
      m68k_set_flag(c, SR_C, False);
      m68k_set_nz(c, v32, 1);
      m68k_ea_write(c, @e, v32 or $80, 1);
      Exit;
    end;
    size := sz_of((op shr 6) and 3);
    e := m68k_decode_ea_pub(c, mode, reg, size);
    v32 := m68k_ea_read(c, @e, size);
    m68k_set_flag(c, SR_V, False);
    m68k_set_flag(c, SR_C, False);
    m68k_set_nz(c, v32, size);
    Exit;
  end;
  { NEGX/CLR/NEG/NOT }
  if ((op and $FE00) = $4000) or ((op and $FE00) = $4200) or
     ((op and $FE00) = $4400) or ((op and $FE00) = $4600) then
  begin
    kind := (op shr 9) and 3;
    ea_unary(c, op, kind);
    Exit;
  end;
  m68k_raise_exception(c, 4);
end;

procedure op_moveq(c: PM68k; op: Word);
var
  reg: Integer;
  v: ShortInt;
begin
  if (op and $0100) <> 0 then
  begin
    m68k_raise_exception(c, 4);
    Exit;
  end;
  reg := (op shr 9) and 7;
  v := ShortInt(Byte(op and $FF));
  c^.d[reg] := LongWord(Int32(v));
  m68k_set_flag(c, SR_V, False);
  m68k_set_flag(c, SR_C, False);
  m68k_set_nz(c, c^.d[reg], 4);
end;

procedure op_addq_subq_scc_dbcc(c: PM68k; op: Word);
var
  mode, reg, size, data, cc, val: Integer;
  e: Ea;
  old, r, v: LongWord;
  d: SmallInt;
  is_sub: Boolean;
begin
  mode := (op shr 3) and 7;
  reg := op and 7;
  size := sz_of((op shr 6) and 3);
  if ((op shr 6) and 3) = 3 then size := 4;
  data := (op shr 9) and 7;
  if data = 0 then data := 8;
  if (op and $00C0) = $00C0 then
  begin
    cc := (op shr 8) and 15;
    if mode = 1 then
    begin
      d := SmallInt(m68k_fetch16(c));
      if not m68k_check_cc(c, cc) then
      begin
        v := (c^.d[reg] and $FFFF) - 1;
        c^.d[reg] := (c^.d[reg] and $FFFF0000) or (v and $FFFF);
        if SmallInt(v and $FFFF) <> -1 then
          c^.pc := c^.pc - 2 + LongWord(d);
      end;
      Exit;
    end;
    if m68k_check_cc(c, cc) then val := 1 else val := 0;
    e := m68k_decode_ea_pub(c, mode, reg, 1);
    if val <> 0 then m68k_ea_write(c, @e, $FF, 1)
    else m68k_ea_write(c, @e, $00, 1);
    Exit;
  end;
  is_sub := (op and $0100) <> 0;
  if mode = 1 then
  begin
    v := c^.a[reg];
    if is_sub then Dec(c^.a[reg], LongWord(data))
    else Inc(c^.a[reg], LongWord(data));
    Exit;
  end;
  e := m68k_decode_ea_pub(c, mode, reg, size);
  old := m68k_ea_read(c, @e, size);
  if is_sub then r := do_sub(c, LongWord(data), old, size, False)
  else r := do_add(c, LongWord(data), old, size, False);
  m68k_ea_write(c, @e, r, size);
end;

procedure op_branch(c: PM68k; op: Word);
var
  cc: Integer;
  d8: SmallInt;
  d16: SmallInt;
  ret: LongWord;
begin
  cc := (op shr 8) and 15;
  d8 := ShortInt(Byte(op and $FF));
  if cc = 1 then
  begin
    if d8 = 0 then
    begin
      d16 := SmallInt(m68k_fetch16(c));
      ret := c^.pc;
      Dec(c^.a[7], 4);
      m68k_write32(c, c^.a[7], ret);
      c^.pc := c^.pc - 2 + LongWord(d16);
    end
    else
    begin
      ret := c^.pc;
      Dec(c^.a[7], 4);
      m68k_write32(c, c^.a[7], ret);
      c^.pc := c^.pc + LongWord(d8);
    end;
    Exit;
  end;
  if d8 = 0 then
  begin
    d16 := SmallInt(m68k_fetch16(c));
    if m68k_check_cc(c, cc) then
      c^.pc := c^.pc - 2 + LongWord(d16);
  end
  else
  begin
    if m68k_check_cc(c, cc) then
      c^.pc := c^.pc + LongWord(d8);
  end;
end;

{ ============================================================
   Main decoder
   ============================================================ }
procedure m68k_decode_ops(c: PM68k; op: Word);
var
  top: Integer;
begin
  top := op shr 12;
  case top of
    $0: op_immediate(c, op);
    $1: op_move_byte(c, op);
    $2: op_move_long_word(c, op, 2);
    $3: op_move_long_word(c, op, 3);
    $4: op_misc(c, op);
    $5: op_addq_subq_scc_dbcc(c, op);
    $6: op_branch(c, op);
    $7: op_moveq(c, op);
    $8: op_or_div_addx(c, op);
    $9: op_sub(c, op);
    $A: m68k_raise_exception(c, 10);
    $B: op_eor_cmp_chk(c, op);
    $C: op_and_mul_eor(c, op);
    $D: op_add(c, op);
    $E: op_shift(c, op);
    $F: m68k_raise_exception(c, 11);
  end;
end;

end.
