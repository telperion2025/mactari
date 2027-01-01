{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_object.pas — object mode (-c): sections, xdef/xref, relocations, .o68 writer.
  Ported from tools/asm68k/tests/test_object.c }
program test_object;

{$mode objfpc}{$H+}

uses
  SysUtils, asm_types, o68, asm68k;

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
  a: AsmState;
  rc: Integer;
  s: PSymbol;
  f: File;
  hdr: array[0..15] of Byte;
  n: Integer;
  nsyms, nrels: LongWord;
begin
  { basic object }
  asm_init(a);
  a.diag_open := False;
  a.object_mode := 1;
  rc := asm_source(a,
    '        section text' + #10 +
    '        xdef _start' + #10 +
    '        xref helper' + #10 +
    '_start: move.l #msg,d0' + #10 +
    '        jsr helper' + #10 +
    '        bra.s _start' + #10 +
    '        section data' + #10 +
    'msg:    dc.b "hi",0' + #10, 't');
  Check(rc = 0, 'obj rc');
  if rc <> 0 then
  begin
    WriteLn('  error: ' + a.errmsg);
    asm_free(a);
    Halt(1);
  end;

  s := asm_symbol(@a, '_start');
  Check((s <> nil) and (s^.defined <> 0) and (s^.section = O68_SEC_TEXT) and (s^.value = 0), '_start');
  Check((s <> nil) and ((s^.flags and O68_SYM_GLOBAL) <> 0), '_start global');
  s := asm_symbol(@a, 'msg');
  Check((s <> nil) and (s^.defined <> 0) and (s^.section = O68_SEC_DATA) and (s^.value = 0), 'msg');
  Check((s <> nil) and ((s^.flags and O68_SYM_GLOBAL) = 0), 'msg local');
  s := asm_symbol(@a, 'helper');
  Check((s <> nil) and (s^.defined = 0) and (s^.section = O68_SEC_IMPORT), 'helper import');

  Check(a.nrelocs = 2, 'nrelocs=2');
  if a.nrelocs = 2 then
  begin
    Check(a.relocs[0].section = O68_SEC_TEXT, 'r0 section');
    Check(a.relocs[0].offset = 2, 'r0 offset');
    Check(a.relocs[0].type_ = R_ABS32, 'r0 type');
    Check(a.relocs[0].sym = 'msg', 'r0 sym');
    Check(a.relocs[1].offset = 8, 'r1 offset');
    Check(a.relocs[1].type_ = R_ABS32, 'r1 type');
    Check(a.relocs[1].sym = 'helper', 'r1 sym');
  end;

  Check(a.sec_img[O68_SEC_TEXT].size = 14, 'text size');
  Check((a.sec_img[O68_SEC_TEXT].data^ = $20) and ((a.sec_img[O68_SEC_TEXT].data + 1)^ = $3C), 'move.l');
  Check(((a.sec_img[O68_SEC_TEXT].data + 6)^ = $4E) and ((a.sec_img[O68_SEC_TEXT].data + 7)^ = $B9), 'jsr');
  Check(((a.sec_img[O68_SEC_TEXT].data + 12)^ = $60) and ((a.sec_img[O68_SEC_TEXT].data + 13)^ = $F2), 'bra.s');
  Check(a.sec_img[O68_SEC_DATA].size = 3, 'data size');
  Check((a.sec_img[O68_SEC_DATA].data^ = Ord('h')), 'data[0]');

  Assign(f, '/tmp/test_object_pascal.o68');
  Rewrite(f, 1);
  Check(asm_write_obj(a, f) = 0, 'write_obj');
  Close(f);
  Assign(f, '/tmp/test_object_pascal.o68');
  Reset(f, 1);
  BlockRead(f, hdr[0], 16, n);
  Close(f);
  Check(n = 16, 'hdr read');
  Check((hdr[0] = Ord('O')) and (hdr[1] = Ord('6')) and (hdr[2] = Ord('8')) and (hdr[3] = 0), 'magic');
  Check(((hdr[4] shl 8) or hdr[5]) = 1, 'version');
  Check(((hdr[6] shl 8) or hdr[7]) = 3, 'sections');
  nsyms := (LongWord(hdr[8]) shl 24) or (LongWord(hdr[9]) shl 16) or (LongWord(hdr[10]) shl 8) or hdr[11];
  nrels := (LongWord(hdr[12]) shl 24) or (LongWord(hdr[13]) shl 16) or (LongWord(hdr[14]) shl 8) or hdr[15];
  Check(nsyms = 3, 'nsyms=3');
  Check(nrels = 2, 'nrels=2');
  DeleteFile('/tmp/test_object_pascal.o68');
  asm_free(a);

  { cross-section pc-relative -> PCREL16 }
  asm_init(a);
  a.diag_open := False;
  a.object_mode := 1;
  rc := asm_source(a,
    '        section text' + #10 +
    'start:  move.l msg(pc),d0' + #10 +
    '        bra.s start' + #10 +
    '        section data' + #10 +
    'msg:    dc.l 0' + #10, 't');
  Check(rc = 0, 'pcrel rc');
  Check(a.nrelocs = 1, 'pcrel nrelocs');
  if a.nrelocs = 1 then
  begin
    Check(a.relocs[0].type_ = R_PCREL16, 'pcrel type');
    Check(a.relocs[0].offset = 2, 'pcrel offset');
    Check(a.relocs[0].sym = 'msg', 'pcrel sym');
  end;
  Check(a.sec_img[O68_SEC_TEXT].size = 6, 'pcrel text size');
  asm_free(a);

  { bss reserves space but emits nothing }
  asm_init(a);
  a.diag_open := False;
  a.object_mode := 1;
  rc := asm_source(a,
    '        section text' + #10 +
    '        nop' + #10 +
    '        section bss' + #10 +
    'buf:    ds.w 10' + #10 +
    '        ds.b 4' + #10, 't');
  Check(rc = 0, 'bss rc');
  Check(a.sec_img[O68_SEC_TEXT].size = 2, 'bss text size');
  Check(a.sec_img[O68_SEC_BSS].size = 0, 'bss img size');
  Check(a.sec_pc[O68_SEC_BSS] = 24, 'bss pc');
  asm_free(a);

  { complex symbol expression is an error in object mode }
  asm_init(a);
  a.diag_open := False;
  a.object_mode := 1;
  rc := asm_source(a,
    '        section text' + #10 +
    '        section data' + #10 +
    'm1:     dc.l 0' + #10 +
    'm2:     dc.l 0' + #10 +
    '        section text' + #10 +
    '        move.l #m1+m2,d0' + #10, 't');
  Check(rc <> 0, 'complex err');
  asm_free(a);

  { section in flat mode is an error }
  asm_init(a);
  a.diag_open := False;
  rc := asm_source(a, 'section data' + #10 + 'dc.l 0' + #10, 't');
  Check(rc <> 0, 'section flat err');
  asm_free(a);

  { flat mode still absolute }
  asm_init(a);
  a.diag_open := False;
  rc := asm_source(a, 'org $1000' + #10 + 'start: nop' + #10, 't');
  Check(rc = 0, 'flat rc');
  Check((a.img.base = $1000) and (a.img.size = 2), 'flat img');
  s := asm_symbol(@a, 'start');
  Check((s <> nil) and (s^.value = $1000) and (s^.section = O68_SEC_ABSOLUTE), 'flat sym');
  asm_free(a);

  if failures = 0 then WriteLn('test_object: ALL PASS');
  if failures <> 0 then Halt(1);
end.
