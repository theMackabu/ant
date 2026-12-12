import fs from 'node:fs';
import { argString, define, defineSpecial } from 'ant:internal/shell/builtins/shared';
import { decodeBytes } from 'ant:internal/shell/bytes';
import { ShellExit, ShellReturn } from 'ant:internal/shell/errors';
import { resolvePath } from 'ant:internal/shell/redirects';
import { evalString, runCommandOnly } from 'ant:internal/shell/runtime';
import { get } from 'ant:internal/shell/variables';

const succeed = () => 0;
defineSpecial(':', succeed);
define('true', succeed);
define('false', () => 1);

defineSpecial('exit', (ctx, argv, io) => {
  let status = ctx.status;
  if (argv.length > 1) {
    const s = argString(argv[1]).trim();
    if (!/^[-+]?[0-9]+$/.test(s)) {
      io.error('exit', `${argString(argv[1])}: numeric argument required`);
      status = 2;
    } else status = Number(BigInt.asUintN(8, BigInt(s)));
  }
  throw new ShellExit(status);
});

defineSpecial('return', (ctx, argv, io) => {
  let status = ctx.status;
  if (argv.length > 1) {
    const s = argString(argv[1]);
    if (!/^-?[0-9]+$/.test(s)) {
      io.error('return', `${s}: numeric argument required`);
      status = 2;
    } else status = Number(s) & 255;
  }
  throw new ShellReturn(status);
});

defineSpecial('break continue', (ctx, argv, io) => {
  io.error(argString(argv[0]), "only meaningful in a `for', `while', or `until' loop");
  return 0;
});

defineSpecial('eval', async (ctx, argv) => evalString(ctx, argv.slice(1).map(argString).join(' ')), { stdin: true });

async function sourceFile(ctx, argv, io) {
  if (argv.length < 2) {
    io.error(argString(argv[0]), 'filename argument required');
    return 2;
  }
  const name = argString(argv[1]);
  let path = null;
  if (name.includes('/') || (process.platform === 'win32' && name.includes('\\'))) path = resolvePath(ctx, name);
  else {
    for (const dir of get(ctx, 'PATH').split(process.platform === 'win32' ? ';' : ':')) {
      const candidate = resolvePath(ctx, (dir || '.') + '/' + name);
      try {
        if (fs.statSync(candidate).isFile()) {
          path = candidate;
          break;
        }
      } catch {}
    }
    if (!path) path = resolvePath(ctx, name);
  }
  let text;
  try {
    text = decodeBytes(await fs.promises.readFile(path));
  } catch {
    io.error(argString(argv[0]), `${name}: No such file or directory`);
    return 1;
  }
  const savedPos = ctx.positionalArgs;
  if (argv.length > 2) ctx.positionalArgs = argv.slice(2).map(argString);
  try {
    await io.flush();
    return await evalString(ctx, text, name);
  } catch (error) {
    if (error instanceof ShellReturn) return (ctx.status = error.status);
    throw error;
  } finally {
    if (argv.length > 2) ctx.positionalArgs = savedPos;
  }
}

defineSpecial('source .', sourceFile, { stdin: true });

defineSpecial('exec', async (ctx, argv, io) => {
  let i = 1;
  while (i < argv.length && /^-[cl]$/.test(argString(argv[i]))) i++;
  if (argString(argv[i] ?? '') === '-a') i += 2;
  if (i >= argv.length) return 0;
  await io.flush();
  const status = await runCommandOnly(ctx, argv.slice(i), null, null, false);
  throw new ShellExit(status);
}, { stdin: true });

define('caller', (ctx, argv, io) => {
  const depth = ctx.functionStack.length;
  const lines = ctx.functionLines ?? [];
  if (argv.length < 2) {
    if (depth === 0) return 1;
    io.out(`${lines[depth - 1] ?? ctx.lineNumber} ${depth > 1 ? ctx.functionStack[depth - 2] : 'main'}\n`);
    return 0;
  }
  const frame = Number(argString(argv[1]));
  if (!Number.isInteger(frame) || frame < 0 || frame >= depth) return 1;
  const at = depth - 1 - frame;
  io.out(`${lines[at] ?? ctx.lineNumber} ${at > 0 ? ctx.functionStack[at - 1] : 'main'} ant\n`);
  return 0;
});

define('logout', (ctx, argv, io) => {
  io.error('logout', "not login shell: use `exit'");
  return 1;
});
