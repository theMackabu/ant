// @ant: compact_on_build
import { argString, define } from 'ant:internal/shell/builtins/shared';
import { ShellError } from 'ant:internal/shell/errors';
import { testUnary, testBinary } from 'ant:internal/shell/runtime';

const UNARY = new Set(['-a', '-b', '-c', '-d', '-e', '-f', '-g', '-h', '-k', '-p', '-r', '-s', '-t', '-u', '-w', '-x', '-G', '-L', '-N', '-O', '-S', '-z', '-n', '-o', '-v', '-R']);
const BINARY = new Set(['=', '==', '!=', '<', '>', '-eq', '-ne', '-lt', '-le', '-gt', '-ge', '-nt', '-ot', '-ef']);

function testEval(ctx, args) {
  const unary = (op, operand) => testUnary(ctx, op, operand);
  const binary = (left, op, right) => testBinary(ctx, op, left, right, false);
  const n = args.length;
  if (n === 0) return false;
  if (n === 1) return args[0] !== '';
  if (n === 2) {
    if (args[0] === '!') return args[1] === '';
    if (UNARY.has(args[0])) return unary(args[0], args[1]);
    throw new ShellError(`${args[0]}: unary operator expected`, 2);
  }
  if (n === 3) {
    if (BINARY.has(args[1])) return binary(args[0], args[1], args[2]);
    if (args[1] === '-a') return args[0] !== '' && args[2] !== '';
    if (args[1] === '-o') return args[0] !== '' || args[2] !== '';
    if (args[0] === '!') return !testEval(ctx, args.slice(1));
    if (args[0] === '(' && args[2] === ')') return args[1] !== '';
    throw new ShellError(`${args[1]}: binary operator expected`, 2);
  }
  if (n === 4) {
    if (args[0] === '!') return !testEval(ctx, args.slice(1));
    if (args[0] === '(' && args[3] === ')') return testEval(ctx, args.slice(1, 3));
  }
  let i = 0;
  const orExpr = () => {
    let v = andExpr();
    while (args[i] === '-o') {
      i++;
      const r = andExpr();
      v = v || r;
    }
    return v;
  };
  const andExpr = () => {
    let v = notExpr();
    while (args[i] === '-a') {
      i++;
      const r = notExpr();
      v = v && r;
    }
    return v;
  };
  const notExpr = () => {
    if (args[i] === '!') {
      i++;
      return !notExpr();
    }
    return primary();
  };
  const primary = () => {
    if (i >= n) throw new ShellError('argument expected', 2);
    if (args[i] === '(') {
      i++;
      const v = orExpr();
      if (args[i] !== ')') throw new ShellError("`)' expected", 2);
      i++;
      return v;
    }
    if (i + 2 < n + 1 && BINARY.has(args[i + 1]) && i + 2 < n) {
      const v = binary(args[i], args[i + 1], args[i + 2]);
      i += 3;
      return v;
    }
    if (UNARY.has(args[i]) && i + 1 < n) {
      const v = unary(args[i], args[i + 1]);
      i += 2;
      return v;
    }
    return args[i++] !== '';
  };
  const v = orExpr();
  if (i < n) throw new ShellError(`${args[i]}: too many arguments`, 2);
  return v;
}

function runTest(ctx, args, io, name) {
  try {
    return testEval(ctx, args) ? 0 : 1;
  } catch (error) {
    if (!(error instanceof ShellError)) throw error;
    io.error(name, error.message);
    return 2;
  }
}

define('test', (ctx, argv, io) => runTest(ctx, argv.slice(1).map(argString), io, 'test'), { stdin: true });
define('[', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  if (args[args.length - 1] !== ']') {
    io.error('[', "missing `]'");
    return 2;
  }
  return runTest(ctx, args.slice(0, -1), io, '[');
}, { stdin: true });
