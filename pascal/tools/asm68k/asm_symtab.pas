{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm_symtab.pas — case-sensitive symbol table, open addressing, FNV-1a.
  Ported from tools/asm68k/src/symtab.c }
unit asm_symtab;

{$mode objfpc}{$H+}

interface

uses
  asm_types, o68;

procedure symtab_init(var st: SymTab);
procedure symtab_free(var st: SymTab);
function  symtab_lookup(st: PSymTab; const name: string): PSymbol;
function  symtab_intern(st: PSymTab; const name: string): PSymbol;
function  symtab_define(st: PSymTab; const name: string; v: Int64): Integer;
procedure symtab_copy(var dst: SymTab; const src: SymTab);
function  symtab_equal(const a, b: SymTab): Boolean;

implementation

function hash_name(const s: string): LongWord;
var
  i: Integer;
  h: LongWord;
begin
  h := 2166136261;
  for i := 1 to Length(s) do
  begin
    h := h xor LongWord(Byte(s[i]));
    h := h * 16777619;
  end;
  Result := h;
end;

procedure symtab_init(var st: SymTab);
begin
  SetLength(st.slots, 0);
  st.cap := 0;
  st.count := 0;
end;

procedure symtab_free(var st: SymTab);
var
  i: Integer;
begin
  for i := 0 to Integer(st.cap) - 1 do
    st.slots[i].name := '';
  SetLength(st.slots, 0);
  st.cap := 0;
  st.count := 0;
end;

procedure symtab_grow(var st: SymTab);
var
  oldcap: LongWord;
  old: array of Symbol;
  i: Integer;
  s: PSymbol;
begin
  oldcap := st.cap;
  old := Copy(st.slots);
  if oldcap = 0 then st.cap := 64 else st.cap := oldcap * 2;
  SetLength(st.slots, st.cap);
  for i := 0 to Integer(st.cap) - 1 do
    st.slots[i].name := '';
  st.count := 0;
  for i := 0 to Integer(oldcap) - 1 do
    if old[i].name <> '' then
    begin
      s := symtab_intern(@st, old[i].name);
      s^.value := old[i].value;
      s^.defined := old[i].defined;
      s^.section := old[i].section;
      s^.flags := old[i].flags;
    end;
end;

function symtab_lookup(st: PSymTab; const name: string): PSymbol;
var
  h: LongWord;
  i: Integer;
begin
  if st^.cap = 0 then Exit(nil);
  h := hash_name(name) and (st^.cap - 1);
  for i := 0 to Integer(st^.cap) - 1 do
  begin
    if st^.slots[(h + i) and (st^.cap - 1)].name = '' then Exit(nil);
    if st^.slots[(h + i) and (st^.cap - 1)].name = name then
      Exit(@st^.slots[(h + i) and (st^.cap - 1)]);
  end;
  Result := nil;
end;

function symtab_intern(st: PSymTab; const name: string): PSymbol;
var
  h: LongWord;
  i: Integer;
begin
  if (st^.cap = 0) or ((st^.count + 1) * 4 >= st^.cap * 3) then
    symtab_grow(st^);
  h := hash_name(name) and (st^.cap - 1);
  for i := 0 to Integer(st^.cap) - 1 do
  begin
    Result := @st^.slots[(h + i) and (st^.cap - 1)];
    if Result^.name = '' then
    begin
      Result^.name := name;
      Result^.value := 0;
      Result^.defined := 0;
      Result^.section := O68_SEC_IMPORT;
      Result^.flags := 0;
      Inc(st^.count);
      Exit;
    end;
    if Result^.name = name then
      Exit;
  end;
  Result := nil;
end;

function symtab_define(st: PSymTab; const name: string; v: Int64): Integer;
var
  s: PSymbol;
begin
  s := symtab_intern(st, name);
  if s^.defined <> 0 then Exit(-1);
  s^.value := v;
  s^.defined := 1;
  Result := 0;
end;

procedure symtab_copy(var dst: SymTab; const src: SymTab);
var
  i: Integer;
  s: PSymbol;
begin
  symtab_free(dst);
  symtab_init(dst);
  for i := 0 to Integer(src.cap) - 1 do
    if src.slots[i].name <> '' then
    begin
      s := symtab_intern(@dst, src.slots[i].name);
      s^.value := src.slots[i].value;
      s^.defined := src.slots[i].defined;
      s^.section := src.slots[i].section;
      s^.flags := src.slots[i].flags;
    end;
end;

function symtab_equal(const a, b: SymTab): Boolean;
var
  i: Integer;
  s, o: PSymbol;
begin
  if a.count <> b.count then Exit(False);
  for i := 0 to Integer(a.cap) - 1 do
  begin
    s := @a.slots[i];
    if s^.name = '' then Continue;
    o := symtab_lookup(@b, s^.name);
    if o = nil then Exit(False);
    if o^.defined <> s^.defined then Exit(False);
    if (s^.defined <> 0) and (o^.value <> s^.value) then Exit(False);
    if (o^.section <> s^.section) or (o^.flags <> s^.flags) then Exit(False);
  end;
  Result := True;
end;

end.
