// @ant: compact_on_build
import { argString, define, defineSpecial } from 'ant:internal/shell/builtins/shared';
import { ShellExit } from 'ant:internal/shell/errors';
import { decodeEcho } from 'ant:internal/shell/escapes';

const succeed = () => 0;
defineSpecial(':', succeed);
define('true', succeed);
define('false', () => 1);

defineSpecial('exit', (ctx, argv, io) => {
  let status = ctx.status;
  const first = argv.length > 1 && argString(argv[1]) === '--' ? 2 : 1;
  if (argv.length > first) {
    const s = argString(argv[first]).trim();
    if (!/^[-+]?[0-9]+$/.test(s)) {
      io.error('exit', `${argString(argv[first])}: numeric argument required`);
      return 2;
    }
    if (argv.length > first + 1) {
      io.error('exit', 'too many arguments');
      status = 1;
    } else status = Number(BigInt.asUintN(8, BigInt(s)));
  }
  throw new ShellExit(status);
});

define('echo', (ctx, argv, io) => {
  let i = 1;
  let newline = true;
  let escapes = ctx.opts.xpg_echo;
  while (i < argv.length && /^-[neE]+$/.test(argString(argv[i]))) {
    for (const flag of argString(argv[i]).slice(1)) {
      if (flag === 'n') newline = false;
      else if (flag === 'e') escapes = true;
      else escapes = false;
    }
    i++;
  }
  let text = '';
  for (let k = i; k < argv.length; k++) {
    if (k > i) text += ' ';
    text += argString(argv[k]);
  }
  if (escapes) {
    const r = decodeEcho(text);
    io.out(r.text);
    if (r.stop) return 0;
  } else io.out(text);
  if (newline) io.out('\n');
  return 0;
});
