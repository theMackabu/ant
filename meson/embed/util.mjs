import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

export function fail(message) {
  console.error(`embed: ${message}`);
  process.exit(1);
}

export function realpath(p) {
  try {
    return fs.realpathSync(p);
  } catch {
    return path.resolve(p);
  }
}

export function isFile(p) {
  return fs.statSync(p, { throwIfNoEntry: false })?.isFile() ?? false;
}

export function unique(items) {
  return [...new Set(items)];
}

export function writeFile(file, content, encoding = 'utf8') {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, content, encoding);
}

export function run(argv, options = {}) {
  const result = spawnSync(argv[0], argv.slice(1), { stdio: 'inherit', ...options });
  if (result.error) fail(`${argv[0]}: ${result.error.message}`);
  if (result.status !== 0) {
    if (result.stderr) process.stderr.write(result.stderr);
    fail(`${argv[0]} exited with status ${result.status ?? result.signal}`);
  }
  return result;
}

export function capture(argv, options = {}) {
  return spawnSync(argv[0], argv.slice(1), { encoding: 'utf8', maxBuffer: 1 << 30, stdio: ['ignore', 'pipe', 'pipe'], ...options });
}
