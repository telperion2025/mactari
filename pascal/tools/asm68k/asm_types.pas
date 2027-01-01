{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm_types.pas — assembler data structures.  Ported from tools/asm68k/include/asm68k.h
  and src/internal.h }
unit asm_types;

{$mode objfpc}{$H+}

interface

uses
  o68;

type
  { ---------- image: flat binary spanning [base, base+size) ---------- }
  PImage = ^Image;
  Image = record
    data: PByte;
    base: LongWord;
    size: LongWord;
    cap: LongWord;
  end;

  { ---------- symbol table (open addressing, case-sensitive) ---------- }
  PSymbol = ^Symbol;
  Symbol = record
    name: string;
    value: Int64;
    defined: Integer;   { 0/1 }
    section: Integer;
    flags: Integer;
  end;

  PSymTab = ^SymTab;
  SymTab = record
    slots: array of Symbol;
    cap: LongWord;
    count: LongWord;
  end;

  { ---------- expressions ---------- }
  PExprCtx = ^ExprCtx;
  ExprCtx = record
    cur: PSymTab;
    prev: PSymTab;
    pc: LongWord;
    emit: Integer;
    undefined: Integer;
    any_undefined: Integer;
    n_syms: Integer;
  end;

  { ---------- relocations ---------- }
  PReloc = ^Reloc;
  Reloc = record
    section: Integer;
    offset: LongWord;
    type_: Integer;
    sym: string;
    addend: Int64;
  end;

  { ---------- relocatable expression values ---------- }
  PExprVal = ^ExprVal;
  ExprVal = record
    value: Int64;
    has_sym: Integer;
    external: Integer;
    complex: Integer;
    sym: PSymbol;
    addend: Int64;
  end;

  { ---------- assembler state ---------- }
  PAsmState = ^AsmState;
  AsmState = record
    cur: SymTab;
    prev: SymTab;
    have_prev: Integer;
    img: Image;
    sec_img: array[0..2] of Image;
    object_mode: Integer;
    cur_section: Integer;
    pending_section: Integer;
    sec_pc: array[0..2] of LongWord;
    relocs: array of Reloc;
    nrelocs: Integer;
    caprelocs: Integer;
    pc: LongWord;
    emit: Integer;
    optimize: Integer;
    ended: Integer;
    errors: Integer;
    warnings: Integer;
    ctx: ExprCtx;
    diag: Text;          { diagnostics stream; unassigned silences }
    diag_open: Boolean;
    listing: Text;
    listing_open: Boolean;
    cur_file: string;
    cur_line: Integer;
    errmsg: string;

    text: array of string;
    file_: array of string;
    lineno: array of Integer;
    nlines: Integer;
    caplines: Integer;

    incdir: string;
  end;

  { ---------- effective addresses ---------- }
  PTEA = ^TEA;
  TEA = record
    mode: Integer;
    reg: Integer;
    value: Int64;
    undefined: Integer;
    is_imm: Integer;
    ev: ExprVal;
    has_index: Integer;
    idx_reg: Integer;
    idx_is_addr: Integer;
    idx_long: Integer;
  end;

implementation

end.
