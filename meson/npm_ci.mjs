import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

if (process.argv.length !== 5) {
  console.error('usage: npm_ci.mjs <npm> <tools-dir> <stamp>');
  process.exit(2);
}

const [npm, toolsDir, stamp] = process.argv.slice(2);
const nodeModules = fs.lstatSync(path.join(toolsDir, 'node_modules'), { throwIfNoEntry: false });

if (!nodeModules?.isSymbolicLink()) {
  const windows = process.platform === 'win32';
  const result = spawnSync(windows ? `"${npm}"` : npm, ['ci'], { cwd: toolsDir, stdio: 'inherit', shell: windows });
  if (result.error) throw result.error;
  if (result.status !== 0) process.exit(result.status ?? 1);
}
fs.writeFileSync(stamp, 'ok\n');
