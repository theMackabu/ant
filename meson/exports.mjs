import { execFileSync } from 'node:child_process';

const PREFIXES = ['_napi_', '_node_api_', '_uv_'];
const EXCLUDE = ['_uv_link_'];

const [nm, ...archives] = process.argv.slice(2);
const symbols = new Set();

for (const archive of archives) {
  const out = execFileSync(nm, ['-m', archive], { encoding: 'utf8', maxBuffer: 1 << 30, stdio: ['ignore', 'pipe', 'pipe'] });
  for (const line of out.split('\n')) {
    if (line.includes('(undefined)') || line.includes(' private external ')) continue;
    if (!line.includes(' external ')) continue;
    const name = line.trim().split(/\s+/).at(-1);
    if (PREFIXES.some(p => name.startsWith(p)) && !EXCLUDE.some(p => name.startsWith(p))) symbols.add(name);
  }
}

if (symbols.size === 0) {
  console.error('exports.mjs: no exportable symbols found');
  process.exit(1);
}

console.log([...symbols].sort().join('\n'));
