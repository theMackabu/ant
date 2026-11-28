import fs from 'node:fs';
import { parseToml } from './lib/toml.mjs';

const theme = parseToml(fs.readFileSync(process.argv[2], 'utf8'), process.argv[2]);
const colors = theme.colors ?? {};

const out = [
  '#ifndef THEME_H',
  '#define THEME_H',
  '',
  '#include "highlight.h"',
  '',
  'static const char *hl_theme_color(hl_token_class cls) {',
  '  switch (cls) {',
];
for (const [name, value] of Object.entries(colors)) {
  const escaped = value.replaceAll('\\', '\\\\').replaceAll('"', '\\"');
  out.push(`    case HL_${name.toUpperCase()}: return "${escaped}";`);
}
out.push('    default: return NULL;', '  }', '}', '', '#endif');
console.log(out.join('\n'));
