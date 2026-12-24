import { copyFileSync, globSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { parseVersion } from './version.ts';
import releaseManifest from '../../.github/release-manifest.cjs';

interface Build {
  target: string;
  version: string;
  revision: string;
  source: { repository: string; workflow: string; run_id: number };
}

export async function latestStableBuild() {
  const response = await fetch('https://manifest.antjs.org/v1/latest');
  if (!response.ok) throw new Error(`Cannot read stable manifest (HTTP ${response.status})`);

  const { channel, ant }: { channel: string; ant: Build[] } = await response.json();
  const build = ant.find(entry => entry.target === 'linux-x64');

  if (channel !== 'stable' || build?.source.workflow !== 'build.yml') {
    throw new Error('Missing stable Build All Platforms run');
  }

  const { version, revision, source } = build;
  if (!Number.isSafeInteger(source.run_id) || source.run_id < 1) throw new Error('Invalid stable build ID');

  const { tag } = parseVersion(`v${version}`);
  return { tag, revision, repo: source.repository, runId: source.run_id };
}

function targetTriples(os: string, arch: string, libc?: string) {
  const cpu = arch === 'x64' ? 'x86_64' : arch;
  switch (os) {
    case 'darwin': return [`${cpu}-apple-darwin`];
    case 'linux': return [`${cpu}-unknown-linux-${libc === 'musl' ? 'musl' : 'gnu'}`];
    case 'windows': return [`${cpu}-pc-windows-gnu`, `${cpu}-pc-windows-msvc`];
    default: throw new Error(`Unsupported release platform: ${os}`);
  }
}

export function collectAssets(work: string, build: Awaited<ReturnType<typeof latestStableBuild>>) {
  const { tag, repo, revision } = build;
  const artifacts = join(work, 'artifacts');
  const dist = join(work, 'dist');
  const version = readFileSync(join(artifacts, 'version-ant-linux-x64/version.txt'), 'utf8').trim();

  if (`v${version}` !== tag) throw new Error(`Expected ${tag}, downloaded v${version}`);

  mkdirSync(dist);
  const patterns = ['ant-*/ant', 'ant-*/ant.exe', 'ant-*/*.img', 'libant-*/*.tar.gz'];

  for (const path of globSync(patterns, { cwd: artifacts })) {
    const artifact = dirname(path);
    if (artifact.startsWith('ant-runtime-')) continue;

    const file = basename(path);
    const name = file === 'ant' || file === 'ant.exe' ? artifact + file.slice(3) : file;
    copyFileSync(join(artifacts, path), join(dist, name));
  }

  const manifest = releaseManifest(dist, repo, tag, revision);
  writeFileSync(join(dist, 'latest.json'), JSON.stringify(manifest, null, 2) + '\n');

  const executables = Object.fromEntries(manifest.ant.map(({ download_url, os, arch, libc }) => [
    download_url, { name: 'ant', target_triples: targetTriples(os, arch, libc) }
  ]));
  
  writeFileSync(join(dist, 'dist-manifest.json'), JSON.stringify({ artifacts: executables }, null, 2) + '\n');
}
