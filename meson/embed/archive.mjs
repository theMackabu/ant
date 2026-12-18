import path from 'node:path';
import { capture, fail, run } from './util.mjs';

const UNDEFINED_TYPES = new Set(['U', 'u', 'w', 'v']);
const RUST_RUNTIME_SYMBOLS = ['rust_eh_personality'];
const SYMBOL_PREFIXES = ['', '_'];

const MERGERS = {
  libtool: (tool, output, archives) => run([tool, '-static', '-o', output, ...archives]),
  lib: (tool, output, archives) => run([tool, '/NOLOGO', '/OUT:' + output, ...archives]),
  mri: (tool, output, archives) => {
    const script = archives.map(a => `${a.endsWith('.o') ? 'ADDMOD' : 'ADDLIB'} ${a}\n`).join('');
    run([tool, '-M'], { input: `CREATE ${output}\n${script}SAVE\nEND\n`, stdio: ['pipe', 'inherit', 'inherit'] });
  },
};

export const ARCHIVER_STYLES = Object.keys(MERGERS);

export function definedSymbols(nm, archive, { partial = false } = {}) {
  const result = capture([nm, '-g', '-P', '--defined-only', archive]);
  if (result.error || (result.status !== 0 && !partial)) return null;

  const symbols = new Set();
  for (const line of result.stdout.split('\n')) {
    const [name, type] = line.trim().split(/\s+/);
    if (type?.length === 1 && !name.endsWith(':') && !UNDEFINED_TYPES.has(type)) symbols.add(name);
  }
  return symbols;
}

export function selectArchives(nm, archives) {
  const selected = [];
  const seen = new Set();
  for (const archive of archives) {
    const symbols = definedSymbols(nm, archive);
    if (selected.length && symbols !== null && [...symbols].every(s => seen.has(s))) continue;
    selected.push(archive);
    for (const s of symbols ?? []) seen.add(s);
  }
  return selected;
}

export function mergeArchives(style, tool, output, archives) {
  MERGERS[style](tool, output, archives);
}

export function isolateRustRuntime(nm, objcopy, archive, scratch) {
  const symbols = definedSymbols(nm, archive, { partial: true });
  if (symbols === null) return archive;

  const renames = RUST_RUNTIME_SYMBOLS.flatMap(name =>
    SYMBOL_PREFIXES.filter(prefix => symbols.has(prefix + name)).flatMap(prefix => [
      '--redefine-sym',
      `${prefix}${name}=${prefix}ant_${name}`,
    ]),
  );

  if (renames.length === 0) return archive;
  if (!objcopy) fail(`${path.basename(archive)} defines ${RUST_RUNTIME_SYMBOLS.join(', ')} and no objcopy was found to rename it`);

  const isolated = path.join(scratch, 'isolated-' + path.basename(archive));
  run([objcopy, ...renames, archive, isolated]);
  return isolated;
}
