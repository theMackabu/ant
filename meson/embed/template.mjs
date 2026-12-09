import fs from 'node:fs';
import { fail } from './util.mjs';

const PLACEHOLDER_RE = /@([A-Z][A-Z0-9_]*)@/g;

export function render(name, values = {}) {
  const text = fs.readFileSync(new URL(`./templates/${name}`, import.meta.url), 'utf8');
  return text.replace(PLACEHOLDER_RE, (match, key) => {
    if (!(key in values)) fail(`template ${name} has no value for ${key}`);
    return values[key];
  });
}
