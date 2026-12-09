import fs from 'node:fs';
import path from 'node:path';
import { shellSplit } from './shell.mjs';
import { fail, realpath, run } from './util.mjs';

const REQUIRED_FIELDS = ['Cflags', 'Libs'];

function pcFields(file) {
  const variables = new Map([['pcfiledir', path.dirname(realpath(file))]]);
  const fields = {};
  const expand = value => {
    for (const [name, replacement] of variables) value = value.replaceAll('${' + name + '}', replacement);
    return value;
  };

  for (const line of fs.readFileSync(file, 'utf8').split('\n')) {
    const eq = line.indexOf('=');
    const colon = line.indexOf(': ');
    if (eq >= 0 && !line.slice(0, eq).includes(':')) variables.set(line.slice(0, eq), expand(line.slice(eq + 1)));
    else if (colon >= 0) fields[line.slice(0, colon)] = expand(line.slice(colon + 2));
  }

  for (const name of REQUIRED_FIELDS) if (!(name in fields)) fail(`${file} has no ${name} field`);
  return Object.fromEntries(REQUIRED_FIELDS.map(name => [name, shellSplit(fields[name])]));
}

export function example(args) {
  const fields = pcFields(path.join(args.dist, 'lib', 'pkgconfig', 'libant.pc'));
  const obj = args.out + '.o';
  run([...args.cc, '-std=gnu23', ...args.extra, ...fields.Cflags, '-c', args.source, '-o', obj]);
  run([...args.cxx, ...args.extra, obj, ...fields.Libs, '-o', args.out]);
  fs.rmSync(obj);
}
