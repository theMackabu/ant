import type { ReleaseVersion } from './version.ts';

export function stampManifest(manifest: string, { core, version }: ReleaseVersion) {
  const stamped = manifest
    .replace(/^version = "0\.0\.0"$/m, `version = "${version}"`)
    .replaceAll('version = "=0.0.0"', `version = "=${core}"`);

  if (stamped === manifest || !stamped.includes(`version = "${version}"`) || stamped.includes('"=0.0.0"')) {
    throw new Error('Failed to stamp the Rust workspace version');
  }

  return stamped;
}

export function alreadyPublished(name: string, version: string, index: string) {
  const core = version.split('+')[0];

  for (const line of index.trim().split('\n')) {
    const { vers, yanked } = JSON.parse(line);

    if (vers.split('+')[0] !== core) continue;
    if (yanked) throw new Error(`${name} v${vers} is yanked`);
    if (vers !== version) throw new Error(`${name} v${vers} conflicts with v${version}`);

    return true;
  }

  return false;
}

export function retryDelay(output: string, now = Date.now()) {
  if (!output.includes('status 429')) return;

  const reset = /Please try again after (.+? GMT)/.exec(output);
  if (!reset) return;

  const time = Date.parse(reset[1]);
  if (Number.isFinite(time)) return Math.max(0, time + 1000 - now);
}
