{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_encode.pas — golden instruction-encoding tests.
  Ported from tools/asm68k/tests/test_encode.c }
program test_encode;

{$mode objfpc}{$H+}

uses
  SysUtils, asm_types, asm68k;

var
  failures: Integer = 0;

procedure check_asm(const name, src: string; const exp: array of Byte);
var
  a: AsmState;
  i: Integer;
  same: Boolean;
begin
  asm_init(a);
  a.diag_open := False;
  if asm_source(a, src, name) <> 0 then
  begin
    WriteLn('FAIL ' + name + ': assembly failed: ' + a.errmsg);
    Inc(failures);
    asm_free(a);
    Exit;
  end;
  same := (a.img.base = 0) and (a.img.size = LongWord(Length(exp)));
  if same then
    for i := 0 to High(exp) do
      if (a.img.data + i)^ <> exp[i] then
      begin
        same := False;
        Break;
      end;
  if not same then
  begin
    WriteLn('FAIL ' + name + ': got ' + IntToStr(a.img.size) + ' bytes at $' +
      IntToHex(a.img.base, 6) + ', expected ' + IntToStr(Length(exp)) + ' at $0');
    Write('  got:');
    for i := 0 to Integer(a.img.size) - 1 do
      if i < 32 then Write(' ' + IntToHex((a.img.data + i)^, 2));
    WriteLn;
    Write('  exp:');
    for i := 0 to High(exp) do
      if i < 32 then Write(' ' + IntToHex(exp[i], 2));
    WriteLn;
    Inc(failures);
  end;
  asm_free(a);
end;

procedure Case_(const name, src: string; const exp: array of Byte);
begin
  check_asm(name, src, exp);
end;

procedure Case_Fail(const name, src: string);
var
  a: AsmState;
begin
  asm_init(a);
  a.diag_open := False;
  if asm_source(a, src, name) = 0 then
  begin
    WriteLn('FAIL ' + name + ': assembly unexpectedly succeeded');
    Inc(failures);
  end;
  asm_free(a);
end;

var
  a: AsmState;
  exp: array of Byte;
  i: Integer;
begin
  Case_('moveq',      'moveq #100,d1' + #10, [$72, $64]);
  Case_('moveq neg',  'moveq #-1,d0' + #10, [$70, $FF]);
  Case_('move.l imm', 'move.l #$AA55AA55,d0' + #10, [$20, $3C, $AA, $55, $AA, $55]);
  Case_('lea abs.l',  'lea $10000,a0' + #10, [$41, $F9, $00, $01, $00, $00]);
  Case_('move (a0)+', 'move.l d0,(a0)+' + #10, [$20, $C0]);
  Case_('move.w imm abs.l', 'move.w #$0F00,$FF8242' + #10,
       [$33, $FC, $0F, $00, $00, $FF, $82, $42]);
  Case_('move.b imm abs.l', 'move.b #$01,$FF8201' + #10,
       [$13, $FC, $00, $01, $00, $FF, $82, $01]);
  Case_('move.w imm dn', 'move.w #1000,d1' + #10, [$32, $3C, $03, $E8]);
  Case_('move.w dn abs.w', 'move.w d0,$1234' + #10, [$31, $C0, $12, $34]);
  Case_('move.l abs.w dn', 'move.l $1234,d0' + #10, [$20, $38, $12, $34]);
  Case_('move.l imm abs.w', 'move.l #$12345678,$2000' + #10,
       [$21, $FC, $12, $34, $56, $78, $20, $00]);
  Case_('move.d16(an)', 'move.l 8(a1),d2' + #10, [$24, $29, $00, $08]);
  Case_('move indexed', 'move.l 4(a0,d1.w),d0' + #10, [$20, $30, $10, $04]);
  Case_('move indexed a', 'move.w 2(a2,a3.l),d4' + #10, [$38, $32, $B8, $02]);
  Case_('move from sr', 'move.w sr,d0' + #10, [$40, $C0]);
  Case_('move to sr',   'move.w #$2000,sr' + #10, [$46, $FC, $20, $00]);
  Case_('move to ccr',  'move.w #$12,ccr' + #10, [$44, $FC, $00, $12]);
  Case_('movea.w',      'move.w d0,a1' + #10, [$32, $40]);
  Case_('movea.l',      'move.l #$1234,a2' + #10, [$24, $7C, $00, $00, $12, $34]);

  Case_('move pc-rel',
       '        move.l  target(pc),d0' + #10 +
       '        nop' + #10 +
       'target: rts' + #10,
       [$20, $3A, $00, $04, $4E, $71, $4E, $75]);
  Case_('lea pc-rel',
       '        lea     target(pc),a0' + #10 +
       'target: nop' + #10,
       [$41, $FA, $00, $02, $4E, $71]);

  Case_('bra.s *',   'bra.s *' + #10, [$60, $FE]);
  Case_('bne.s *',   'bne.s *' + #10, [$66, $FE]);
  Case_('beq.w *',   'beq.w *' + #10, [$67, $00, $FF, $FE]);
  Case_('bra.s fwd',
       '        bra.s   skip' + #10 +
       '        nop' + #10 +
       'skip:   rts' + #10,
       [$60, $02, $4E, $71, $4E, $75]);
  Case_('bra.w fwd',
       '        bra     skip' + #10 +
       '        nop' + #10 +
       'skip:   rts' + #10,
       [$60, $00, $00, $04, $4E, $71, $4E, $75]);
  Case_('bsr.s *',   'bsr.s *' + #10, [$61, $FE]);
  Case_('dbra',
       'loop:   nop' + #10 +
       '        dbra    d1,loop' + #10,
       [$4E, $71, $51, $C9, $FF, $FC]);
  Case_('dbne',
       'loop:   nop' + #10 +
       '        dbne    d3,loop' + #10,
       [$4E, $71, $56, $CB, $FF, $FC]);

  Case_('addq.l abs.w', 'addq.l #1,$3000' + #10, [$52, $B8, $30, $00]);
  Case_('addq.l abs.l', 'addq.l #1,$FF8240' + #10, [$52, $B9, $00, $FF, $82, $40]);
  Case_('subq.w #8',    'subq.w #8,d0' + #10, [$51, $40]);
  Case_('addq.b (a0)',  'addq.b #3,(a0)' + #10, [$56, $10]);
  Case_('subq.l -(a7)', 'subq.l #2,-(a7)' + #10, [$55, $A7]);

  Case_('addi.l',  'addi.l #1,d0' + #10, [$06, $80, $00, $00, $00, $01]);
  Case_('cmpi.w',  'cmpi.w #$1234,d3' + #10, [$0C, $43, $12, $34]);
  Case_('ori.b',   'ori.b #$FF,d0' + #10, [$00, $00, $00, $FF]);
  Case_('andi.w abs.l', 'andi.w #$0F00,$FF8240' + #10,
       [$02, $79, $0F, $00, $00, $FF, $82, $40]);
  Case_('eori.l',  'eori.l #$FF,d2' + #10, [$0A, $82, $00, $00, $00, $FF]);
  Case_('subi.w',  'subi.w #4,(a1)' + #10, [$04, $51, $00, $04]);

  Case_('cmp.w',  'cmp.w d0,d1' + #10, [$B2, $40]);
  Case_('add.l',  'add.l d0,d1' + #10, [$D2, $80]);
  Case_('sub.w',  'sub.w d0,d1' + #10, [$92, $40]);
  Case_('and.l',  'and.l d0,d1' + #10, [$C2, $80]);
  Case_('or.w',   'or.w d0,d1' + #10, [$82, $40]);
  Case_('eor.l',  'eor.l d0,d1' + #10, [$B1, $81]);
  Case_('add mem',  'add.w (a0),d2' + #10, [$D4, $50]);
  Case_('sub mem2', 'sub.l d3,(a1)' + #10, [$97, $91]);
  Case_('adda.w', 'adda.w d0,a1' + #10, [$D2, $C0]);
  Case_('adda.l', 'adda.l d0,a1' + #10, [$D3, $C0]);
  Case_('suba.l', 'suba.l #4,a0' + #10, [$91, $FC, $00, $00, $00, $04]);
  Case_('cmpa.w', 'cmpa.w (a0),a2' + #10, [$B4, $D0]);

  Case_('clr.l',  'clr.l d0' + #10, [$42, $80]);
  Case_('not.w',  'not.w d1' + #10, [$46, $41]);
  Case_('neg.l',  'neg.l d2' + #10, [$44, $82]);
  Case_('negx.b', 'negx.b d3' + #10, [$40, $03]);
  Case_('tst.b',  'tst.b d3' + #10, [$4A, $03]);
  Case_('tst.w a', 'tst.w a0' + #10, [$4A, $48]);
  Case_('swap',   'swap d0' + #10, [$48, $40]);
  Case_('ext.w',  'ext.w d0' + #10, [$48, $80]);
  Case_('ext.l',  'ext.l d1' + #10, [$48, $C1]);
  Case_('jmp abs.w', 'jmp $1234' + #10, [$4E, $F8, $12, $34]);
  Case_('jmp (a0)',  'jmp (a0)' + #10, [$4E, $D0]);
  Case_('jsr (a0)',  'jsr (a0)' + #10, [$4E, $90]);
  Case_('jsr abs.l', 'jsr $FF8240' + #10, [$4E, $B9, $00, $FF, $82, $40]);
  Case_('trap',   'trap #5' + #10, [$4E, $45]);
  Case_('stop',   'stop #$2000' + #10, [$4E, $72, $20, $00]);
  Case_('system', 'rte' + #10 + 'rts' + #10 + 'nop' + #10 + 'reset' + #10 + 'rtr' + #10 + 'trapv' + #10 + 'illegal' + #10,
       [$4E, $73, $4E, $75, $4E, $71, $4E, $70, $4E, $77, $4E, $76, $4A, $FC]);

  Case_('sne',   'sne d0' + #10, [$56, $C0]);
  Case_('seq',   'seq (a0)' + #10, [$57, $D0]);
  Case_('st',    'st d7' + #10, [$50, $C7]);
  Case_('scc',   'scc $1234' + #10, [$54, $F8, $12, $34]);

  Case_('asl.w d1,d0',  'asl.w d1,d0' + #10, [$E3, $60]);
  Case_('asl #3,d2',    'asl #3,d2' + #10, [$E7, $42]);
  Case_('lsr.l #4,d2',  'lsr.l #4,d2' + #10, [$E8, $8A]);
  Case_('asr.b #8,d0',  'asr.b #8,d0' + #10, [$E0, $00]);
  Case_('rol.w d0,d1',  'rol.w d0,d1' + #10, [$E1, $79]);
  Case_('asl (a1)',     'asl (a1)' + #10, [$E1, $D1]);
  Case_('roxr (a0)',    'roxr (a0)' + #10, [$E4, $D0]);

  Case_('movem.l all -(sp)', 'movem.l d0-d7/a0-a7,-(sp)' + #10, [$48, $E7, $FF, $FF]);
  Case_('movem.l d0 -(sp)',  'movem.l d0,-(sp)' + #10, [$48, $E7, $80, $00]);
  Case_('movem.l (sp)+ all', 'movem.l (sp)+,d0-d7/a0-a7' + #10, [$4C, $DF, $FF, $FF]);
  Case_('movem.w d0-d1,(a0)', 'movem.w d0-d1,(a0)' + #10, [$48, $90, $00, $03]);
  Case_('movem.l d0-d2/a0,(a0)', 'movem.l d0-d2/a0,(a0)' + #10, [$48, $D0, $01, $07]);
  Case_('movem.l d0-d2/a0,-(sp)', 'movem.l d0-d2/a0,-(sp)' + #10, [$48, $E7, $E0, $80]);

  Case_('btst d0,d1',   'btst d0,d1' + #10, [$01, $01]);
  Case_('bchg d2,d3',   'bchg d2,d3' + #10, [$05, $43]);
  Case_('bclr d1,(a1)', 'bclr d1,(a1)' + #10, [$03, $91]);
  Case_('bset #5,(a0)', 'bset #5,(a0)' + #10, [$08, $D0, $00, $05]);
  Case_('btst #3,d0',   'btst #3,d0' + #10, [$08, $00, $00, $03]);
  Case_('btst #7,(a0)+', 'btst #7,(a0)+' + #10, [$08, $18, $00, $07]);

  Case_('abcd d0,d1',      'abcd d0,d1' + #10, [$C3, $00]);
  Case_('abcd -(a0),-(a1)', 'abcd -(a0),-(a1)' + #10, [$C3, $08]);
  Case_('sbcd d2,d3',      'sbcd d2,d3' + #10, [$87, $02]);
  Case_('nbcd d0',         'nbcd d0' + #10, [$48, $00]);
  Case_('addx.w d0,d1',    'addx.w d0,d1' + #10, [$D3, $40]);
  Case_('subx.l -(a0),-(a1)', 'subx.l -(a0),-(a1)' + #10, [$93, $88]);
  Case_('cmpm.b (a0)+,(a1)+', 'cmpm.b (a0)+,(a1)+' + #10, [$B3, $08]);
  Case_('cmpm.l (a2)+,(a3)+', 'cmpm.l (a2)+,(a3)+' + #10, [$B7, $8A]);
  Case_('chk d0,d1',       'chk d0,d1' + #10, [$43, $80]);
  Case_('chk.w d2,d0',     'chk.w d2,d0' + #10, [$41, $82]);
  Case_Fail('chk.l rejected (68020+)', 'chk.l d2,d0' + #10);
  Case_('mulu d0,d1',      'mulu d0,d1' + #10, [$C2, $C0]);
  Case_('muls (a0),d3',    'muls (a0),d3' + #10, [$C7, $D0]);
  Case_('divu d1,d2',      'divu d1,d2' + #10, [$84, $C1]);
  Case_('divs (a0),d0',    'divs (a0),d0' + #10, [$81, $D0]);

  Case_('exg d0,d1',  'exg d0,d1' + #10, [$C1, $41]);
  Case_('exg a0,a1',  'exg a0,a1' + #10, [$C1, $49]);
  Case_('exg d0,a1',  'exg d0,a1' + #10, [$C1, $89]);
  Case_('link a6,#-8', 'link a6,#-8' + #10, [$4E, $56, $FF, $F8]);
  Case_('unlk a6',    'unlk a6' + #10, [$4E, $5E]);
  Case_('pea (a0)',   'pea (a0)' + #10, [$48, $50]);
  Case_('tas d0',     'tas d0' + #10, [$4A, $C0]);
  Case_('move.l usp,a0', 'move.l usp,a0' + #10, [$4E, $68]);
  Case_('move.l a0,usp', 'move.l a0,usp' + #10, [$4E, $60]);
  Case_('ori #7,ccr', 'ori #7,ccr' + #10, [$00, $3C, $00, $07]);
  Case_('andi #255,sr', 'andi #255,sr' + #10, [$02, $7C, $00, $FF]);
  Case_('eori #1,ccr', 'eori #1,ccr' + #10, [$0A, $3C, $00, $01]);

  Case_('dcb.b 4,$FF', 'dcb.b 4,$FF' + #10, [$FF, $FF, $FF, $FF]);
  Case_('dcb.w 2,$1234', 'dcb.w 2,$1234' + #10, [$12, $34, $12, $34]);
  Case_('align 4', 'dc.w 1' + #10 + 'align 4' + #10 + 'dc.w 2' + #10, [$00, $01, $00, $00, $00, $02]);
  Case_('cnop 0,4', 'dc.w 1' + #10 + 'cnop 0,4' + #10, [$00, $01, $4E, $71]);

  { -O branch relaxation }
  asm_init(a);
  a.diag_open := False;
  a.optimize := 1;
  if asm_source(a, 'nop' + #10 + 'bra next' + #10 + 'nop' + #10 + 'next: nop' + #10, 'relax') <> 0 then
  begin
    WriteLn('FAIL relax: ' + a.errmsg);
    Inc(failures);
  end
  else
  begin
    SetLength(exp, 8);
    exp[0] := $4E; exp[1] := $71; exp[2] := $60; exp[3] := $02;
    exp[4] := $4E; exp[5] := $71; exp[6] := $4E; exp[7] := $71;
    if (a.img.size <> 8) then
    begin
      WriteLn('FAIL relax: got ' + IntToStr(a.img.size) + ' bytes');
      Inc(failures);
    end
    else
      for i := 0 to 7 do
        if (a.img.data + i)^ <> exp[i] then
        begin
          WriteLn('FAIL relax: byte ' + IntToStr(i));
          Inc(failures);
          Break;
        end;
  end;
  asm_free(a);

  if failures = 0 then WriteLn('test_encode: ALL PASS');
  if failures <> 0 then Halt(1);
end.
