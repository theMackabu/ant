import fs from 'node:fs';
import path from 'node:path';
import { glob } from './lib/glob.mjs';

const manifest = process.argv[2];
const base = path.dirname(manifest);
const place = p => path.normalize(path.join(base, p));

function resolve(group) {
  const matched = new Set((group.files ?? []).map(place));
  for (const pattern of group.patterns ?? []) {
    for (const file of glob(path.join(base, pattern))) matched.add(path.normalize(file));
  }
  for (const excluded of group.exclude ?? []) matched.delete(place(excluded));
  return [...matched].map(file => path.relative(base, file)).sort();
}

const lines = [];
for (const [name, group] of Object.entries(JSON.parse(fs.readFileSync(manifest, 'utf8')))) {
  if (!group.sections) lines.push([name, resolve(group)]);
  for (const [section, entry] of Object.entries(group.sections ?? {})) lines.push([`${name}:${section}`, resolve(entry)]);
}
console.log(lines.map(([name, files]) => `${name}\t${files.join(' ')}`).join('\n'));
