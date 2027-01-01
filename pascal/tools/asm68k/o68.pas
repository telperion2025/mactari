{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ o68.pas — shared definition of the .o68 object file format.
  Ported from tools/asm68k/include/o68.h }
unit o68;

{$mode objfpc}{$H+}

interface

const
  O68_MAGIC0 = 'O';
  O68_MAGIC1 = '6';
  O68_MAGIC2 = '8';
  O68_MAGIC3 = #0;
  O68_VERSION = 1;

  O68_SEC_TEXT = 0;
  O68_SEC_DATA = 1;
  O68_SEC_BSS  = 2;
  O68_SEC_IMPORT = $FF;
  O68_SEC_ABSOLUTE = $FE;

  O68_SYM_GLOBAL = $01;

  { relocation types }
  R_ABS32   = 1;
  R_ABS16   = 2;
  R_PCREL16 = 3;
  R_PCREL8  = 4;

  O68_HEADER_SIZE   = 16;
  O68_SECENTRY_SIZE = 16;
  O68_SYMENTRY_SIZE = 12;
  O68_RELENTRY_SIZE = 12;

implementation

end.
