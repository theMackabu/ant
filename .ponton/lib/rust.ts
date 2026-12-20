import { fail, run, RunError } from 'ponton';

import { cpSync, existsSync, globSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { alreadyPublished, retryDelay, stampManifest } from './crates.ts';
import { parseVersion, type ReleaseVersion } from './version.ts';

export async function latestRelease() {
  const latest = await run('gh release view --json tagName -q .tagName');
  const tag = latest.stdout.trim();
  const tags = await run('git tag --points-at HEAD');

  if (!tags.stdout.split('\n').includes(tag)) fail(`Check out the latest published release (${tag}) first`);
  return parseVersion(tag);
}

export function prepareWorkspace(cwd: string, release: ReleaseVersion) {
  const ignored = new Set(['target', 'lib', 'Cargo.lock']);
  cpSync('packages/embedding/rust', cwd, { recursive: true, filter: path => !ignored.has(basename(path)) });

  const manifest = join(cwd, 'Cargo.toml');
  const source = readFileSync(manifest, 'utf8');
  writeFileSync(manifest, stampManifest(source, release));
}

async function fixCallGraph(cwd: string) {
  const prefix = process.platform === 'darwin' ? 'llvm-' : '';
  const { stdout } = await run(`${prefix}readelf -SW lib/libant.a`, { cwd, pipe: false });

  if (/ \.llvm\.call-graph-profile +(?:[^ ]+ +){4}00 /.test(stdout)) {
    await run(`${prefix}objcopy --remove-section=.llvm.call-graph-profile lib/libant.a`, { cwd });
  }
}

export async function installPrebuilts(cwd: string, tag: string) {
  const manifests = globSync('prebuilt/*/Cargo.toml', { cwd }).sort();
  if (!manifests.length) fail(`No prebuilt crates for ${tag}`);

  await run('gh release download "$TAG" -p "libant-*.tar.gz" -D "$DEST"', {
    env: { TAG: tag, DEST: cwd }
  });

  const packages: string[] = [];
  for (const manifest of manifests) {
    const crate = join(cwd, dirname(manifest));
    const target = basename(crate);
    const archive = `libant-${target}.tar.gz`;

    if (!existsSync(join(cwd, archive))) fail(`Missing ${archive} in ${tag}`);
    await run('tar -xzf "$ARCHIVE"', { cwd: crate, env: { ARCHIVE: join(cwd, archive) } });

    for (const file of ['libant.a', 'libant.json']) {
      if (!existsSync(join(crate, 'lib', file))) fail(`Missing ${file} in ${archive}`);
    }

    if (target === 'x86_64-unknown-linux-gnu') await fixCallGraph(crate);
    packages.push(`rusty_ant_${target.replaceAll('-', '_')}`);
  }
  return packages;
}

async function isPublished(name: string, version: string) {
  const url = `https://index.crates.io/ru/st/${name}`;

  for (let attempt = 0; ; attempt++) {
    const response = await fetch(url, { signal: AbortSignal.timeout(30_000) });

    if (response.status === 404) return false;
    if (response.ok) return alreadyPublished(name, version, await response.text());

    if (attempt === 3 || ![408, 429, 500, 502, 503, 504].includes(response.status)) {
      fail(`Failed to check ${name} on crates.io (HTTP ${response.status})`);
    }
    await sleep(1000 * 2 ** attempt);
  }
}

export async function publishCrate(cwd: string, name: string, version: string, token: string) {
  if (await isPublished(name, version)) {
    console.log(`Skipping ${name} v${version} (already published)`);
    return;
  }

  const publish = () => run('cargo publish --package "$PACKAGE" --allow-dirty --no-verify', {
    cwd,
    label: `Publish ${name} v${version}`,
    env: { PACKAGE: name, CARGO_REGISTRY_TOKEN: token }
  });

  try {
    await publish();
  } catch (error) {
    if (!(error instanceof RunError)) throw error;
    const delay = retryDelay(error.result.output);
    if (delay === undefined) throw error;

    console.log(`Rate limited on ${name}. Retrying once in ${Math.ceil(delay / 1000)} seconds`);
    await sleep(delay);
    await publish();
  }
}
