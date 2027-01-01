{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_asm.pas — directives, symbols, fixpoint convergence, error handling.
  Ported from tools/asm68k/tests/test_asm.c }
program test_asm;

{$mode objfpc}{$H+}

uses
  SysUtils, asm_types, o68, asm68k;

var
  failures: Integer = 0;
  a: AsmState;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

procedure setup;
begin
  asm_init(a);
  a.diag_open := False;
end;

function assemble(const src: string): Integer;
begin
  Result := asm_source(a, src, 'test');
end;

procedure ok(const name, src: string);
begin
  setup;
  if assemble(src) <> 0 then
  begin
    WriteLn('FAIL ' + name + ': unexpected assembly error: ' + a.errmsg);
    Inc(failures);
  end;
  asm_free(a);
end;

procedure bad(const name, src: string);
begin
  setup;
  if assemble(src) = 0 then
  begin
    WriteLn('FAIL ' + name + ': expected an error, assembly succeeded');
    Inc(failures);
  end;
  asm_free(a);
end;

var
  s: PSymbol;
begin
  setup;
  Check(assemble('        org     $100' + #10 +
                 '        dc.w    $1234' + #10) = 0, 'org/dc');
  Check(a.img.base = $100, 'base');
  Check(a.img.size = 2, 'size');
  Check((a.img.data^ = $12) and ((a.img.data + 1)^ = $34), 'bytes');
  asm_free(a);

  setup;
  Check(assemble('dc.b "Hi",0' + #10 +
                 'dc.w $BEEF' + #10 +
                 'dc.l $12345678' + #10 +
                 'dc  $42' + #10) = 0, 'dc variants');
  Check(a.img.size = 3 + 2 + 4 + 2, 'dc size');
  Check((a.img.data^ = Ord('H')) and ((a.img.data + 1)^ = Ord('i')) and ((a.img.data + 2)^ = 0), 'dc.b str');
  Check(((a.img.data + 3)^ = $BE) and ((a.img.data + 4)^ = $EF), 'dc.w');
  Check(((a.img.data + 5)^ = $12) and ((a.img.data + 8)^ = $78), 'dc.l');
  Check(((a.img.data + 9)^ = $00) and ((a.img.data + 10)^ = $42), 'dc default');
  asm_free(a);

  setup;
  Check(assemble('dc.b 1' + #10 +
                 'even' + #10 +
                 'ds.w 3' + #10 +
                 'dc.b 2' + #10) = 0, 'ds/even');
  Check(a.img.size = 2 + 6 + 1, 'ds size');
  Check((a.img.data^ = 1) and ((a.img.data + 1)^ = 0), 'even pad');
  Check((a.img.data + 8)^ = 2, 'dc.b after ds');
  asm_free(a);

  setup;
  Check(assemble('count   equ 5' + #10 +
                 'x       = 3' + #10 +
                 '        moveq   #count,d0' + #10 +
                 '        moveq   #x,d1' + #10 +
                 '        moveq   #later,d2' + #10 +
                 'later   equ 7' + #10) = 0, 'equ');
  Check(a.img.size = 6, 'equ size');
  Check((a.img.data^ = $70) and ((a.img.data + 1)^ = $05), 'equ 1');
  Check(((a.img.data + 2)^ = $72) and ((a.img.data + 3)^ = $03), 'equ 2');
  Check(((a.img.data + 4)^ = $74) and ((a.img.data + 5)^ = $07), 'equ 3');
  asm_free(a);

  setup;
  Check(assemble('start:  nop' + #10 +
                 'middle' + #10 +
                 '        nop' + #10 +
                 '.loop:  bra.s .loop' + #10) = 0, 'labels');
  s := asm_symbol(@a, 'start');
  Check((s <> nil) and (s^.defined <> 0) and (s^.value = 0), 'start');
  s := asm_symbol(@a, 'middle');
  Check((s <> nil) and (s^.defined <> 0) and (s^.value = 2), 'middle');
  s := asm_symbol(@a, '.loop');
  Check((s <> nil) and (s^.defined <> 0) and (s^.value = 4), '.loop');
  Check(a.img.size = 6, 'labels size');
  Check((a.img.data + 4)^ = $60, 'bra op');
  Check((a.img.data + 5)^ = $FE, 'bra disp');
  asm_free(a);

  setup;
  Check(assemble('        org $100' + #10 +
                 '        dc.w *' + #10 +
                 '        dc.w *+2' + #10) = 0, 'star');
  Check((a.img.data^ = $01) and ((a.img.data + 1)^ = $00), 'star1');
  Check(((a.img.data + 2)^ = $01) and ((a.img.data + 3)^ = $04), 'star2');
  asm_free(a);

  setup;
  Check(assemble('        move.l  #0,target' + #10 +
                 '        ds.w    10' + #10 +
                 'target: nop' + #10) = 0, 'fixpoint');
  s := asm_symbol(@a, 'target');
  Check((s <> nil) and (s^.defined <> 0) and (s^.value = 28), 'target=28');
  Check(a.img.size = 30, 'fixpoint size');
  Check((a.img.data^ = $21) and ((a.img.data + 1)^ = $FC), 'move.l imm abs.w');
  Check(((a.img.data + 6)^ = $00) and ((a.img.data + 7)^ = $1C), 'abs.w=28');
  Check(((a.img.data + 28)^ = $4E) and ((a.img.data + 29)^ = $71), 'nop at 28');
  asm_free(a);

  setup;
  Check(assemble('        org $0' + #10 +
                 '        dc.l $8000' + #10 +
                 '        dc.l start' + #10 +
                 '        org $70' + #10 +
                 '        dc.l handler' + #10 +
                 '        org $1000' + #10 +
                 'start:  nop' + #10 +
                 '        org $2000' + #10 +
                 'handler: rte' + #10) = 0, 'vectors');
  Check(a.img.base = 0, 'vec base');
  Check(a.img.size = $2002, 'vec size');
  Check((a.img.data^ = 0) and ((a.img.data + 3)^ = 0), 'ssp');
  Check(((a.img.data + 4)^ = 0) and ((a.img.data + 7)^ = 0), 'pc hi');
  Check((a.img.data + 6)^ = $10, 'pc lo');
  Check((a.img.data + $70)^ = 0, 'vec70');
  Check((a.img.data + $72)^ = $20, 'handler');
  Check((a.img.data + $1000)^ = $4E, 'nop');
  Check((a.img.data + $2000)^ = $4E, 'rte');
  Check((a.img.data + $100)^ = 0, 'gap');
  asm_free(a);

  ok('case', '        MOVEQ   #1,D0' + #10 +
             '        Move.W  D0,A1' + #10 +
             '        BRA.S   *' + #10);

  bad('moveq range',     'moveq #300,d0' + #10);
  bad('move.b from an',  'move.b a0,d0' + #10);
  bad('move.b to an',    'move.b d0,a0' + #10);
  bad('undefined',       'move.l #0,nowhere' + #10);
  bad('dup label',       'foo: nop' + #10 + 'foo: rts' + #10);
  bad('unknown mnem',    'frobnicate d0' + #10);
  bad('bad suffix',      'move.q d0,d1' + #10);
  bad('missing suffix',  'move d0,d1' + #10);
  bad('addq #0',         'addq.l #0,d0' + #10);
  bad('addq #9',         'addq.l #9,d0' + #10);
  bad('branch range',    '        bra.s   far' + #10 +
                         '        ds.w    200' + #10 +
                         'far:    nop' + #10);
  bad('short branch 0',  '        bra.s   next' + #10 +
                         'next:   nop' + #10);
  bad('bad ea dst',      'move.l d0,1(pc)' + #10);
  bad('lea bad mode',    'lea d0,a0' + #10);
  bad('jmp immediate',   'jmp #4' + #10);
  bad('dc undefined',    'dc.w missing' + #10);
  bad('org undefined',   'org somewhere' + #10);
  bad('trap range',      'trap #16' + #10);
  bad('operand count',   'nop d0' + #10);
  bad('move imm imm',    'move.l #1,#2' + #10);
  bad('eor dir',         'eor.l (a0),d0' + #10);
  bad('cmp dir',         'cmp.l d0,(a0)' + #10);

  setup;
  Check(assemble('        nop' + #10 +
                 '        end' + #10 +
                 '        this is garbage' + #10) = 0, 'end');
  Check(a.img.size = 2, 'end size');
  asm_free(a);

  if failures = 0 then WriteLn('test_asm: ALL PASS');
  if failures <> 0 then Halt(1);
end.
