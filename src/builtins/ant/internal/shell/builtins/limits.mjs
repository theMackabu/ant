// @ant: compact_on_build
import ops from 'ant:internal/shell_ops';
import { argString, define, defineSpecial } from 'ant:internal/shell/builtins/shared';

define('umask', (ctx, argv, io) => {
  const arg = argv[1] !== undefined ? argString(argv[1]) : null;
  if (arg === null || arg === '-S' || arg === '-p') {
    const mask = ctx.umask;
    if (arg === '-S') {
      const perms = shift => {
        const bits = ~(mask >> shift) & 7;
        return (bits & 4 ? 'r' : '') + (bits & 2 ? 'w' : '') + (bits & 1 ? 'x' : '');
      };
      io.out(`u=${perms(6)},g=${perms(3)},o=${perms(0)}\n`);
    } else io.out((arg === '-p' ? 'umask ' : '') + mask.toString(8).padStart(4, '0') + '\n');
    return 0;
  }
  if (!/^[0-7]+$/.test(arg)) {
    io.error('umask', `${arg}: octal number out of range`);
    return 1;
  }
  ctx.umask = parseInt(arg, 8) & 0o777;
  return 0;
});

defineSpecial('times', (ctx, argv, io) => {
  io.out('0m0.000s 0m0.000s\n0m0.000s 0m0.000s\n');
  return 0;
});

const ULIMITS = (process.platform === 'linux'
  ? [
      ['R', 10, 'real-time non-blocking time', 'microseconds', 1],
      ['c', 0, 'core file size', 'blocks', 512],
      ['d', 1, 'data seg size', 'kbytes', 1024],
      ['e', 11, 'scheduling priority', '', 1],
      ['f', 2, 'file size', 'blocks', 512],
      ['i', 12, 'pending signals', '', 1],
      ['l', 8, 'max locked memory', 'kbytes', 1024],
      ['m', 9, 'max memory size', 'kbytes', 1024],
      ['n', 3, 'open files', '', 1],
      ['p', -1, 'pipe size', '512 bytes', 1],
      ['q', 13, 'POSIX message queues', 'bytes', 1],
      ['r', 14, 'real-time priority', '', 1],
      ['s', 4, 'stack size', 'kbytes', 1024],
      ['t', 5, 'cpu time', 'seconds', 1],
      ['u', 6, 'max user processes', '', 1],
      ['v', 7, 'virtual memory', 'kbytes', 1024],
      ['x', 15, 'file locks', '', 1]
    ]
  : [
      ['c', 0, 'core file size', 'blocks', 512],
      ['d', 1, 'data seg size', 'kbytes', 1024],
      ['f', 2, 'file size', 'blocks', 512],
      ['l', 8, 'max locked memory', 'kbytes', 1024],
      ['m', 9, 'max memory size', 'kbytes', 1024],
      ['n', 3, 'open files', '', 1],
      ['p', -1, 'pipe size', '512 bytes', 1],
      ['s', 4, 'stack size', 'kbytes', 1024],
      ['t', 5, 'cpu time', 'seconds', 1],
      ['u', 6, 'max user processes', '', 1],
      ['v', 7, 'virtual memory', 'kbytes', 1024]
    ]);

function currentLimit(ctx, index) {
  if (index < 0) return [process.platform === 'linux' ? 8 : 1, process.platform === 'linux' ? 8 : 1];
  if (ctx.limits && ctx.limits.has(index)) return ctx.limits.get(index);
  return ops.rlimit(index) || null;
}

define('ulimit', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  let hard = false;
  let soft = false;
  let all = false;
  const selected = [];
  let value = null;
  for (const arg of args) {
    if (/^-[A-Za-z]+$/.test(arg)) {
      for (const flag of arg.slice(1)) {
        if (flag === 'H') hard = true;
        else if (flag === 'S') soft = true;
        else if (flag === 'a') all = true;
        else {
          const entry = ULIMITS.find(u => u[0] === flag);
          if (!entry) {
            io.error('ulimit', `-${flag}: invalid option`);
            return 2;
          }
          selected.push(entry);
        }
      }
    } else value = arg;
  }
  const show = (n, scale) => (n < 0 ? 'unlimited' : String(Math.floor(n / scale)));
  if (all) {
    for (const [flag, index, label, unit, scale] of ULIMITS) {
      const limit = currentLimit(ctx, index);
      if (!limit) continue;
      const paren = `(${unit ? unit + ', ' : ''}-${flag})`;
      io.out(`${label.padEnd(20)}${paren.padStart(20)} ${show(hard ? limit[1] : limit[0], scale)}\n`);
    }
    return 0;
  }
  const list = selected.length ? selected : [ULIMITS.find(u => u[0] === 'f')];
  for (const [flag, index, , , scale] of list) {
    const limit = currentLimit(ctx, index);
    if (!limit) {
      io.error('ulimit', `-${flag}: cannot get limit`);
      return 1;
    }
    if (value === null) {
      io.out(show(hard ? limit[1] : limit[0], scale) + '\n');
      continue;
    }
    if (index < 0) {
      io.error('ulimit', `-${flag}: cannot modify limit: Invalid argument`);
      return 1;
    }
    let n;
    if (value === 'unlimited') n = -1;
    else if (value === 'hard') n = limit[1];
    else if (value === 'soft') n = limit[0];
    else if (/^[0-9]+$/.test(value)) n = Number(value) * scale;
    else {
      io.error('ulimit', `${value}: invalid number`);
      return 1;
    }
    const setHard = hard || !soft;
    const setSoft = soft || !hard;
    const [, currentHard] = limit;
    const exceeds = (a, b) => b >= 0 && (a < 0 || a > b);
    if (setHard && exceeds(n, currentHard)) {
      io.error('ulimit', `${ULIMITS.find(u => u[0] === flag)[2]}: cannot modify limit: Operation not permitted`);
      return 1;
    }
    const nextHard = setHard ? n : currentHard;
    const nextSoft = setSoft ? n : exceeds(limit[0], nextHard) ? nextHard : limit[0];
    if (exceeds(nextSoft, nextHard)) {
      io.error('ulimit', `${ULIMITS.find(u => u[0] === flag)[2]}: cannot modify limit: Invalid argument`);
      return 1;
    }
    (ctx.limits ??= new Map()).set(index, [nextSoft, nextHard]);
  }
  return 0;
});
