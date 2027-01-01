{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_expr.pas — expression evaluator unit tests.  Ported from test_expr.c }
program test_expr;

{$mode objfpc}{$H+}

uses
  SysUtils, asm_types, asm_symtab, asm_expr;

var
  failures: Integer = 0;
  cur: SymTab;
  ctx: ExprCtx;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

function eval(const s: string): Int64;
var
  err: string;
begin
  Result := expr_eval(@ctx, s, err);
  if err <> '' then
  begin
    WriteLn('FAIL expr ''' + s + ''': unexpected error: ' + err);
    Inc(failures);
  end;
end;

procedure expect_err(const s: string);
var
  err: string;
begin
  expr_eval(@ctx, s, err);
  if err = '' then
  begin
    WriteLn('FAIL expr ''' + s + ''': expected an error, got none');
    Inc(failures);
  end;
end;

var
  v: Int64;
begin
  symtab_init(cur);
  FillChar(ctx, SizeOf(ctx), 0);
  ctx.cur := @cur;
  ctx.prev := nil;
  ctx.pc := $1000;

  symtab_define(@cur, 'foo', $1234);
  symtab_define(@cur, 'bar', 5);

  Check(eval('1+2*3') = 7, '1+2*3');
  Check(eval('(1+2)*3') = 9, '(1+2)*3');
  Check(eval('2*3+4*5') = 26, '2*3+4*5');
  Check(eval('$FF') = 255, '$FF');
  Check(eval('$ff') = 255, '$ff');
  Check(eval('%1010') = 10, '%1010');
  Check(eval('0x10') = 16, '0x10');
  Check(eval('42') = 42, '42');
  Check(eval('' + '''A''' + '') = 65, '''A''');
  Check(eval('*') = $1000, '*');
  Check(eval('*+2') = $1002, '*+2');
  Check(eval('foo') = $1234, 'foo');
  Check(eval('foo+1') = $1235, 'foo+1');
  Check(eval('foo+bar') = $1239, 'foo+bar');
  Check(eval('foo&0xFF') = $34, 'foo&0xFF');
  Check(eval('foo|bar') = $1235, 'foo|bar');
  Check(eval('foo^bar') = $1231, 'foo^bar');
  Check(eval('1<<4') = 16, '1<<4');
  Check(eval('256>>4') = 16, '256>>4');
  Check(eval('1+2<<3') = 24, '1+2<<3');
  Check(eval('1|2&4') = 1, '1|2&4');
  Check(eval('-5+3') = -2, '-5+3');
  Check(eval('~0') = -1, '~0');
  Check(eval('10/3') = 3, '10/3');
  Check(eval('10%3') = 1, '10%3');
  Check(eval('10+%11') = 13, '10+%11');
  Check(eval('foo*2') = $2468, 'foo*2');
  Check(eval('-(3+4)') = -7, '-(3+4)');
  Check(eval('((1+2)*(3+4))') = 21, '((1+2)*(3+4))');

  ctx.undefined := 0;
  v := eval('nosuch+1');
  Check(v = 1, 'nosuch+1=1');
  Check(ctx.undefined = 1, 'undefined flag');

  expect_err('1+');
  expect_err('(1+2');
  expect_err('$');
  expect_err('1/0');
  expect_err('foo bar');
  expect_err('');

  symtab_free(cur);
  if failures = 0 then WriteLn('test_expr: ALL PASS');
  if failures <> 0 then Halt(1);
end.
