// @ant: compact_on_build
import { createRequire } from 'node:module';

const load = createRequire(import.meta.url);
export const builtins = Object.create(null);

export const RESERVED_WORDS = new Set([
  'if', 'then', 'else', 'elif', 'fi', 'do', 'done', 'case', 'esac', 'while', 'until',
  'for', 'in', 'function', 'select', 'time', 'coproc', '{', '}', '!', '[[', ']]'
]);

function family(module, names) {
  for (const name of names.split(' ')) builtins[name] = module;
}

family('basic', ': true false exit echo');
family('output', 'printf');
family('directory', 'cd pwd dirs pushd popd');
family('variables', 'declare typeset local export readonly unset let');
family('options', 'set shift getopts shopt');
family('test', 'test [');
family('read', 'read mapfile readarray');
family('control', 'return break continue eval source . exec caller logout');
family('jobs', 'wait jobs disown fg bg suspend kill trap');
family('commands', 'type command builtin hash alias unalias compgen complete compopt bind enable help history fc');
family('limits', 'umask times ulimit');

export function lookupBuiltin(name) {
  const entry = builtins[name];
  if (typeof entry !== 'string') return entry;
  load('ant:internal/shell/builtins/' + entry);
  return builtins[name];
}
