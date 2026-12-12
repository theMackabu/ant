import ops from 'ant:internal/shell_ops';
import { compileSource } from 'ant:internal/shell/compiler';
import { ShellExit } from 'ant:internal/shell/errors';
import { execute, signalNumber } from 'ant:internal/shell/runtime';

const signals = ['SIGTERM', 'SIGINT', 'SIGHUP'];

async function waitForPlan(ctx, pending) {
  const terminal = process.stdin.isTTY;
  let interrupted = 0;
  const forward = signal => {
    if (terminal && signal !== 'SIGTERM') return;
    const name = signal.slice(3);
    const number = signalNumber(name);
    if (ctx.traps?.[name] === undefined) interrupted = number;
    ops.signal(pending, number);
  };
  for (const signal of signals) process.on(signal, forward);
  try {
    const result = await pending;
    if (interrupted) throw new ShellExit(128 + interrupted);
    if (terminal && (result.signalCode === 'SIGINT' || result.signalCode === 'SIGHUP')) {
      const name = result.signalCode.slice(3);
      if (ctx.traps?.[name] === undefined) throw new ShellExit(128 + signalNumber(name));
    }
    return result;
  } finally {
    for (const signal of signals) process.removeListener(signal, forward);
  }
}

export async function runPackageScript(line, cwd, env) {
  if (line.includes('\0')) throw new TypeError('Package scripts cannot contain NUL bytes');
  const shellStart = Date.now();
  let fn;
  try {
    fn = compileSource(line, env.npm_lifecycle_event);
  } catch (error) {
    if (!(error instanceof SyntaxError)) throw error;
    console.error(error.message);
    return 2;
  }
  const result = await execute(fn, [], { cwd, env, shellStart, stdio: 'inherit', waitForPlan });
  return result.exitCode;
}
