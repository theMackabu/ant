// @ant: compact_on_build
import { createRequire } from 'node:module';
import ops from 'ant:internal/shell_ops';
import { builtins, RESERVED_WORDS } from 'ant:internal/shell/builtins';
import {
  argvStrings, enabledBuiltin, invokeBuiltin, popFrame, pushTemporaryFrame, runExternal,
  setTemporaryVariable, signalNumber
} from 'ant:internal/shell/command';
import { Ctx } from 'ant:internal/shell/context';
import { ShellExit } from 'ant:internal/shell/errors';

const load = createRequire(import.meta.url);
const simpleBuiltins = new Set([':', 'true', 'false', 'exit', 'echo', 'cd', 'pwd']);
const signals = ['SIGTERM', 'SIGINT', 'SIGHUP'];
let interruptedBy = null;

async function waitForPlan(ctx, pending) {
  const terminal = process.stdin.isTTY;
  let interrupted = 0;
  let forwarded = null;
  const forward = signal => {
    if (terminal && signal !== 'SIGTERM') return;
    const name = signal.slice(3);
    const number = signalNumber(name);
    if (ctx.traps?.[name] === undefined) {
      interrupted = number;
      forwarded = signal;
    }
    ops.signal(pending, number);
  };
  for (const signal of signals) process.on(signal, forward);
  try {
    const result = await pending;
    if (interrupted) {
      interruptedBy = forwarded;
      throw new ShellExit(128 + interrupted);
    }
    if (terminal && (result.signalCode === 'SIGINT' || result.signalCode === 'SIGHUP')) {
      const name = result.signalCode.slice(3);
      if (ctx.traps?.[name] === undefined) {
        interruptedBy = result.signalCode;
        throw new ShellExit(128 + signalNumber(name));
      }
    }
    return result;
  } finally {
    for (const signal of signals) process.removeListener(signal, forward);
  }
}

const literalToken = /[ \t]+|&&|\|\||[A-Za-z0-9_@%+=:,./-]+|'[^'\r\n]*'|"[^"\\$\x60\r\n]*"/y;
const assignment = /^([A-Za-z_][A-Za-z0-9_]*)=(.*)$/;

function literalScript(line) {
  const commands = [];
  let argv = [];
  let assignments = [];
  let op = null;
  let needSeparator = false;
  for (let offset = 0; offset < line.length;) {
    literalToken.lastIndex = offset;
    const match = literalToken.exec(line);
    if (!match) return null;
    const token = match[0];
    offset += token.length;
    if (token[0] === ' ' || token[0] === '\t') {
      needSeparator = false;
      continue;
    }
    if (token === '&&' || token === '||') {
      if (!argv.length) return null;
      commands.push({ op, argv, assignments });
      op = token;
      argv = [];
      assignments = [];
      needSeparator = false;
      continue;
    }
    if (needSeparator) return null;
    needSeparator = true;
    const quoted = token[0] === "'" || token[0] === '"';
    const word = quoted ? token.slice(1, -1) : token;
    if (!argv.length) {
      if (!quoted && word.includes('=')) {
        const pair = assignment.exec(word);
        if (!pair) return null;
        assignments.push({ n: pair[1], v: pair[2] });
        continue;
      }
      if (RESERVED_WORDS.has(word) || (builtins[word] && !simpleBuiltins.has(word))) return null;
    }
    argv.push(word);
  }
  if (!argv.length) return null;
  commands.push({ op, argv, assignments });
  return commands;
}

function finish(status) {
  if (interruptedBy && process.platform !== 'win32' && status === 128 + signalNumber(interruptedBy.slice(3))) {
    try {
      process.kill(process.pid, interruptedBy);
    } catch {}
  }
  return status;
}

async function runLiteral(ctx, commands) {
  for (const { op, argv, assignments } of commands) {
    if ((op === '&&' && ctx.status !== 0) || (op === '||' && ctx.status === 0)) continue;
    const frame = assignments.length ? pushTemporaryFrame(ctx) : null;
    try {
      for (const spec of assignments) setTemporaryVariable(ctx, frame, spec);
      const builtin = enabledBuiltin(ctx, argv[0]);
      ctx.status = builtin
        ? await invokeBuiltin(ctx, builtin, argv)
        : await runExternal(ctx, argvStrings(argv), frame, null);
    } finally {
      if (frame) popFrame(ctx, frame);
    }
  }
  return ctx.status;
}

export async function runPackageScript(line, cwd, env) {
  if (line.includes('\0')) throw new TypeError('Package scripts cannot contain NUL bytes');
  const options = { cwd, env, shellStart: Date.now(), stdio: 'inherit', waitForPlan };
  const commands = ops.debugEnabled ? null : literalScript(line);
  if (commands) {
    const ctx = Ctx.top(options);
    ctx.root.waitForPlan = waitForPlan;
    let status;
    try {
      status = await runLiteral(ctx, commands);
    } catch (error) {
      if (!(error instanceof ShellExit)) throw error;
      status = error.status;
    }
    return finish(status);
  }
  const { compileSource } = load('ant:internal/shell/compiler');
  let fn;
  try {
    fn = compileSource(line, env.npm_lifecycle_event);
  } catch (error) {
    if (!(error instanceof SyntaxError)) throw error;
    console.error(error.message);
    return 2;
  }
  const { execute } = load('ant:internal/shell/runtime');
  const result = await execute(fn, [], options);
  return finish(result.exitCode);
}
