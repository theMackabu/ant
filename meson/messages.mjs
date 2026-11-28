import fs from 'node:fs';
import { parseToml } from './lib/toml.mjs';

const messages = parseToml(fs.readFileSync(process.argv[2], 'utf8'), process.argv[2]);

function escape(value) {
  let out = '';
  for (const ch of value) {
    const cp = ch.codePointAt(0);
    if (ch === '\\') out += '\\\\';
    else if (ch === '"') out += '\\"';
    else if (ch === '\n') out += '\\n';
    else if (ch === '\t') out += '\\t';
    else if (ch === '\r') out += '\\r';
    else if (cp >= 0x20 && cp < 0x7f) out += ch;
    else if (cp < 0x100) out += '\\x' + cp.toString(16).padStart(2, '0');
    else if (cp < 0x10000) out += '\\u' + cp.toString(16).padStart(4, '0');
    else out += '\\U' + cp.toString(16).padStart(8, '0');
  }
  return out;
}

const names = Object.keys(messages);
const out = ['#ifndef MESSAGES_H', '#define MESSAGES_H', '', 'typedef struct {'];
for (const name of names) out.push(`  const char *${name};`);
out.push('} ant_messages_t;', '', 'static const ant_messages_t msg = {');
for (const name of names) out.push(`  .${name} = "${escape(messages[name])}",`);
out.push('};', '', '#endif');
console.log(out.join('\n'));
