import { createHash } from 'node:crypto';
import { createReadStream, createWriteStream } from 'node:fs';
import { mkdir, mkdtemp, readFile, rename, rm } from 'node:fs/promises';
import path from 'node:path';
import { pipeline } from 'node:stream/promises';
import { fileURLToPath } from 'node:url';

const manifest = await readFile(new URL('./sources.json', import.meta.url));
const revision = createHash('sha256').update(manifest).digest('hex');
const cache = fileURLToPath(new URL('../../../.cache/intl-sources/', import.meta.url));
const supplied = process.env.ANT_INTL_SOURCE_DIR;
const dir = supplied ? path.resolve(supplied) : path.join(cache, revision);

async function digest(file) {
  const hash = createHash('sha256');
  for await (const chunk of createReadStream(file)) hash.update(chunk);
  return hash.digest('hex');
}

async function prepare(name, { url, sha256 }) {
  const dest = path.join(dir, name);
  try {
    if (await digest(dest) === sha256) return;
    if (supplied) throw new Error(`SHA-256 mismatch for ${dest}`);
  } catch (error) {
    if (supplied || error.code !== 'ENOENT') throw error;
  }
  await mkdir(dir, { recursive: true });
  const tmp = await mkdtemp(path.join(dir, '.download-'));
  try {
    const response = await fetch(url);
    if (!response.ok) throw new Error(`${url}: HTTP ${response.status}`);
    const file = path.join(tmp, name);
    await pipeline(response.body, createWriteStream(file));
    if (await digest(file) !== sha256) throw new Error(`SHA-256 mismatch for ${url}`);
    await rename(file, dest);
  } finally {
    await rm(tmp, { recursive: true, force: true });
  }
}

await Promise.all(Object.entries(JSON.parse(manifest)).map(([name, input]) => prepare(name, input)));
console.log(dir);
