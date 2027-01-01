{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ ld68k_main.pas — linker for .o68 object files.  Ported from tools/ld68k/src/main.c
  usage: ld68k [-o out] [--prg] [-T addr] [-D addr] [-B addr] file.o68 ...
  Build: fpc -O2 -Fu../asm68k ld68k_main.pas }
program ld68k_main;

{$mode objfpc}{$H+}

uses
  SysUtils, o68, asm_types, asm_image;

type
  LSym = record
    name: string;
    value: LongWord;
    section: Byte;
    flags: Byte;
    defined: Integer;
    module_: Integer;
  end;

  LRel = record
    offset: LongWord;
    section: Byte;
    type_: Byte;
    symidx: Word;
    addend: LongWord;
  end;

  Obj = record
    path: string;
    data: PByte;
    size: Int64;
    sec_dataoff: array[0..2] of LongWord;
    sec_size: array[0..2] of LongWord;
    syms: array of LSym;
    nsyms: LongWord;
    rels: array of LRel;
    nrels: LongWord;
    base: array[0..2] of LongWord;
  end;

  Global = record
    name: string;
    module_: Integer;
    symidx: LongWord;
  end;

var
  errors: Integer = 0;
  globals: array of Global;

procedure err(const msg: string);
begin
  WriteLn(StdErr, 'ld68k: error: ' + msg);
  Inc(errors);
end;

function r16(p: PByte): Word;
begin
  Result := Word((p^ shl 8) or (p + 1)^);
end;

function r32(p: PByte): LongWord;
begin
  Result := (LongWord(r16(p)) shl 16) or r16(p + 2);
end;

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

function read_file(const path: string; out size: Int64): PByte;
var
  f: File;
  n: Integer;
  buf: PByte;
begin
  Result := nil;
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    err('cannot open ''' + path + '''');
    Exit;
  end;
  size := FileSize(f);
  GetMem(buf, size);
  BlockRead(f, buf^, size, n);
  Close(f);
  if n <> size then
  begin
    err('cannot read ''' + path + '''');
    FreeMem(buf);
    Exit(nil);
  end;
  Result := buf;
end;

function load_obj(var o: Obj; const path: string): Integer;
var
  version: Word;
  nsec: Word;
  nsyms, nrels: LongWord;
  st, sp, rp, strtab: PByte;
  syms_off, rels_off, strs_off: Int64;
  i: Integer;
  e: PByte;
  noff: LongWord;
begin
  FillChar(o, SizeOf(o), 0);
  o.path := path;
  o.data := read_file(path, o.size);
  if o.data = nil then Exit(-1);
  if (o.size < O68_HEADER_SIZE) or
     (o.data^ <> Ord('O')) or ((o.data + 1)^ <> Ord('6')) or
     ((o.data + 2)^ <> Ord('8')) or ((o.data + 3)^ <> 0) then
  begin
    err('''' + path + ''': not an O68 object');
    Exit(-1);
  end;
  version := r16(o.data + 4);
  nsec := r16(o.data + 6);
  nsyms := r32(o.data + 8);
  nrels := r32(o.data + 12);
  if (version <> O68_VERSION) or (nsec <> 3) then
  begin
    err('''' + path + ''': bad version/sections');
    Exit(-1);
  end;
  if O68_HEADER_SIZE + nsec * O68_SECENTRY_SIZE > o.size then
  begin
    err('''' + path + ''': truncated section table');
    Exit(-1);
  end;
  st := o.data + O68_HEADER_SIZE;
  for i := 0 to 2 do
  begin
    o.sec_dataoff[i] := r32(st + i * O68_SECENTRY_SIZE + 4);
    o.sec_size[i] := r32(st + i * O68_SECENTRY_SIZE + 8);
  end;
  syms_off := O68_HEADER_SIZE + 3 * O68_SECENTRY_SIZE + o.sec_size[0] + o.sec_size[1];
  rels_off := syms_off + nsyms * O68_SYMENTRY_SIZE;
  strs_off := rels_off + nrels * O68_RELENTRY_SIZE;
  if strs_off > o.size then
  begin
    err('''' + path + ''': truncated file');
    Exit(-1);
  end;
  strtab := o.data + strs_off;

  SetLength(o.syms, nsyms);
  o.nsyms := nsyms;
  sp := o.data + syms_off;
  for i := 0 to Integer(nsyms) - 1 do
  begin
    e := sp + i * O68_SYMENTRY_SIZE;
    noff := r32(e);
    o.syms[i].name := StrPas(PChar(strtab + noff));
    o.syms[i].value := r32(e + 4);
    o.syms[i].section := (e + 8)^;
    o.syms[i].flags := (e + 9)^;
    o.syms[i].defined := Ord(o.syms[i].section <> O68_SEC_IMPORT);
  end;
  SetLength(o.rels, nrels);
  o.nrels := nrels;
  rp := o.data + rels_off;
  for i := 0 to Integer(nrels) - 1 do
  begin
    e := rp + i * O68_RELENTRY_SIZE;
    o.rels[i].offset := r32(e);
    o.rels[i].section := (e + 4)^;
    o.rels[i].type_ := (e + 5)^;
    o.rels[i].symidx := r16(e + 6);
    o.rels[i].addend := r32(e + 8);
  end;
  Result := 0;
end;

procedure add_global(const name: string; module_: Integer; symidx: LongWord);
var
  i: Integer;
begin
  for i := 0 to High(globals) do
    if globals[i].name = name then
    begin
      err('duplicate global symbol ''' + name + '''');
      Exit;
    end;
  SetLength(globals, Length(globals) + 1);
  globals[High(globals)].name := name;
  globals[High(globals)].module_ := module_;
  globals[High(globals)].symidx := symidx;
end;

function find_global(const name: string): Integer;
var
  i: Integer;
begin
  for i := 0 to High(globals) do
    if globals[i].name = name then Exit(i);
  Result := -1;
end;

function parse_num(const s: string): LongWord;
begin
  if (Length(s) >= 1) and (s[1] = '$') then Result := LongWord(StrToInt64Def(s, 0))
  else if (Length(s) >= 2) and (s[1] = '0') and ((s[2] = 'x') or (s[2] = 'X')) then
    Result := LongWord(StrToInt64Def('$' + Copy(s, 3, MaxInt), 0))
  else
    Result := LongWord(StrToInt64Def(s, 0));
end;

var
  out_: string;
  prg: Boolean;
  t_base, d_base, b_base: LongWord;
  have_t, have_d, have_b: Boolean;
  inputs: array of string;
  i, m, ninputs: Integer;
  arg: string;
  objs: array of Obj;
  tcur, dcur, bcur: LongWord;
  k: LongWord;
  total_text, total_data, total_bss: LongWord;
  img_base, img_end, e: LongWord;
  img: Image;
  sec, sz, dst: LongWord;
  r: Integer;
  rel: ^LRel;
  psym: ^LSym;
  symval, sv, field: LongWord;
  g: Integer;
  gs: ^LSym;
  d: Int64;
  f: File;
  b: Byte;
  chain: array of LongWord;
  nchain: Integer;
  tmp32: LongWord;
  j: Integer;
begin
  out_ := '';
  prg := False;
  t_base := 0; d_base := 0; b_base := 0;
  have_t := False; have_d := False; have_b := False;
  SetLength(inputs, 0);

  i := 1;
  while i <= ParamCount do
  begin
    arg := ParamStr(i);
    if (arg = '-o') and (i + 1 <= ParamCount) then begin Inc(i); out_ := ParamStr(i); end
    else if arg = '--prg' then prg := True
    else if (arg = '-T') and (i + 1 <= ParamCount) then begin Inc(i); t_base := parse_num(ParamStr(i)); have_t := True; end
    else if (arg = '-D') and (i + 1 <= ParamCount) then begin Inc(i); d_base := parse_num(ParamStr(i)); have_d := True; end
    else if (arg = '-B') and (i + 1 <= ParamCount) then begin Inc(i); b_base := parse_num(ParamStr(i)); have_b := True; end
    else if (Length(arg) > 0) and (arg[1] = '-') then
    begin
      WriteLn(StdErr, 'ld68k: unknown option ''' + arg + '''');
      Halt(1);
    end
    else
    begin
      SetLength(inputs, Length(inputs) + 1);
      inputs[High(inputs)] := arg;
    end;
    Inc(i);
  end;
  ninputs := Length(inputs);
  if ninputs = 0 then
  begin
    WriteLn(StdErr, 'usage: ld68k [-o out] [--prg] [-T addr] [-D addr] [-B addr] file.o68 ...');
    Halt(1);
  end;
  if out_ = '' then
  begin
    if prg then out_ := 'a.out.prg' else out_ := 'a.out.bin';
  end;

  SetLength(objs, ninputs);
  for i := 0 to ninputs - 1 do
    if load_obj(objs[i], inputs[i]) <> 0 then Halt(1);

  tcur := 0;
  if have_t then tcur := t_base;
  for i := 0 to ninputs - 1 do
  begin
    objs[i].base[O68_SEC_TEXT] := tcur;
    Inc(tcur, objs[i].sec_size[O68_SEC_TEXT]);
    if (tcur and 1) <> 0 then Inc(tcur);
  end;
  if have_d then dcur := d_base else dcur := tcur;
  for i := 0 to ninputs - 1 do
  begin
    objs[i].base[O68_SEC_DATA] := dcur;
    Inc(dcur, objs[i].sec_size[O68_SEC_DATA]);
    if (dcur and 1) <> 0 then Inc(dcur);
  end;
  if have_b then bcur := b_base else bcur := dcur;
  for i := 0 to ninputs - 1 do
  begin
    objs[i].base[O68_SEC_BSS] := bcur;
    Inc(bcur, objs[i].sec_size[O68_SEC_BSS]);
    if (bcur and 1) <> 0 then Inc(bcur);
  end;

  for i := 0 to ninputs - 1 do
    for k := 0 to Integer(objs[i].nsyms) - 1 do
    begin
      objs[i].syms[k].module_ := i;
      if (objs[i].syms[k].defined <> 0) and ((objs[i].syms[k].flags and O68_SYM_GLOBAL) <> 0) then
        add_global(objs[i].syms[k].name, i, k);
    end;

  total_text := 0; total_data := 0; total_bss := 0;
  for i := 0 to ninputs - 1 do
  begin
    Inc(total_text, objs[i].sec_size[O68_SEC_TEXT]);
    Inc(total_data, objs[i].sec_size[O68_SEC_DATA]);
    Inc(total_bss, objs[i].sec_size[O68_SEC_BSS]);
  end;

  img_base := objs[0].base[O68_SEC_TEXT];
  img_end := 0;
  for i := 0 to ninputs - 1 do
  begin
    e := objs[i].base[O68_SEC_DATA] + objs[i].sec_size[O68_SEC_DATA];
    if e > img_end then img_end := e;
  end;
  image_init(img);
  if img_end > img_base then
  begin
    image_put8(@img, img_base, 0);
    image_put8(@img, img_end - 1, 0);
  end;

  for i := 0 to ninputs - 1 do
    for sec := 0 to 1 do
    begin
      sz := objs[i].sec_size[sec];
      if sz = 0 then Continue;
      dst := objs[i].base[sec];
      for k := 0 to Integer(sz) - 1 do
        image_put8(@img, dst + k, (objs[i].data + objs[i].sec_dataoff[sec] + k)^);
    end;

  for m := 0 to ninputs - 1 do
    for r := 0 to Integer(objs[m].nrels) - 1 do
    begin
      rel := @objs[m].rels[r];
      if rel^.symidx >= objs[m].nsyms then
      begin
        err('bad reloc sym index in ''' + objs[m].path + '''');
        Continue;
      end;
      psym := @objs[m].syms[rel^.symidx];
      if psym^.defined <> 0 then
        symval := objs[m].base[psym^.section] + psym^.value
      else
      begin
        g := find_global(psym^.name);
        if g < 0 then
        begin
          err('undefined symbol ''' + psym^.name + ''' (referenced from ''' + objs[m].path + ''')');
          Continue;
        end;
        gs := @objs[globals[g].module_].syms[globals[g].symidx];
        symval := objs[globals[g].module_].base[gs^.section] + gs^.value;
      end;
      sv := symval + rel^.addend;
      field := objs[m].base[rel^.section] + rel^.offset;
      case rel^.type_ of
        R_ABS32:
          image_put32(@img, field, sv);
        R_ABS16:
        begin
          image_put16(@img, field, Word(sv));
          if (sv > $FFFF) and (sv < $FFFF8000) then
            err('ABS16 relocation out of range: ''' + psym^.name + '''+' + IntToStr(rel^.addend) +
                ' = $' + IntToHex(sv, 0));
        end;
        R_PCREL16:
        begin
          d := Int64(sv) - Int64(field);
          if (d < -32768) or (d > 32767) then
            err('PCREL16 out of range at $' + IntToHex(field, 6) + ': ' + IntToStr(d));
          image_put16(@img, field, Word(d));
        end;
        R_PCREL8:
        begin
          d := Int64(sv) - Int64(field);
          if (d < -128) or (d > 127) then
            err('PCREL8 out of range at $' + IntToHex(field, 6) + ': ' + IntToStr(d));
          image_put8(@img, field, Byte(d));
        end;
      else
        err('bad reloc type ' + IntToStr(rel^.type_));
      end;
    end;
  if errors <> 0 then Halt(1);

  Assign(f, out_);
  {$I-} Rewrite(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'ld68k: cannot open output ' + out_);
    Halt(1);
  end;
  if prg then
  begin
    { TOS .PRG: header + text + data + relocation chain }
    SetLength(chain, 0);
    for m := 0 to ninputs - 1 do
      for r := 0 to objs[m].nrels - 1 do
        if objs[m].rels[r].type_ = R_ABS32 then
        begin
          SetLength(chain, Length(chain) + 1);
          chain[High(chain)] := objs[m].base[objs[m].rels[r].section] +
                                 objs[m].rels[r].offset - img_base;
        end;
    nchain := Length(chain);
    { sort ascending }
    for i := 0 to nchain - 1 do
      for j := i + 1 to nchain - 1 do
        if chain[j] < chain[i] then
        begin
          tmp32 := chain[i]; chain[i] := chain[j]; chain[j] := tmp32;
        end;
    for i := 0 to nchain - 1 do
      if i + 1 < nchain then image_put32(@img, img_base + chain[i], chain[i + 1])
      else image_put32(@img, img_base + chain[i], 0);
    w16(f, $601A);
    w32(f, total_text);
    w32(f, total_data);
    w32(f, total_bss);
    w32(f, 0);
    w32(f, 0);
    w16(f, Ord(nchain <> 0));
    w32(f, 0);
    for e := img_base to img_base + total_text + total_data - 1 do
    begin
      if (img.size <> 0) and (e >= img.base) and (e < img.base + img.size) then
        b := (img.data + (e - img.base))^
      else
        b := 0;
      BlockWrite(f, b, 1);
    end;
    if nchain <> 0 then w32(f, chain[0]);
    WriteLn(StdErr, 'ld68k: ' + IntToStr(ninputs) + ' object(s) -> ' + out_ +
      ' (PRG: text=' + IntToStr(total_text) + ' data=' + IntToStr(total_data) +
      ' bss=' + IntToStr(total_bss) + ', ' + IntToStr(nchain) + ' relocs)');
  end
  else
  begin
    if img.size <> 0 then
      BlockWrite(f, img.data^, img.size);
    WriteLn(StdErr, 'ld68k: ' + IntToStr(ninputs) + ' object(s) -> ' + out_ +
      ' (flat: ' + IntToStr(img.size) + ' bytes at $' + IntToHex(img.base, 6) +
      ', text=' + IntToStr(total_text) + ' data=' + IntToStr(total_data) +
      ' bss=' + IntToStr(total_bss) + ')');
  end;
  Close(f);
end.
