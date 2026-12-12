import { readConfig } from 'upm/src/config.ts';
import { treeStanding } from 'upm/src/link.ts';
import { LOCKFILE } from 'upm/src/lock.ts';
import { currentPlatform } from 'upm/src/resolve.ts';
import { readState, sameStamp, settingsOf, stampOf } from 'upm/src/state.ts';
import type { InstallState, Stamp, TarballStamp } from 'upm/src/state.ts';
import { findRoot, workspacesOf } from 'upm/src/workspaces.ts';

import fs from 'node:fs';
import path from 'node:path';

import { needsInstallTree, PNPM_WORKSPACE } from './project.ts';

function sameFiles(dir: string, files: Record<string, TarballStamp | null>): boolean {
  return Object.entries(files).every(([source, stamp]) => {
    const at = path.resolve(dir, source.slice('file:'.length));
    return stamp?.[4] !== undefined && sameStamp(stampOf(at), stamp.slice(0, 4) as Stamp);
  });
}

function sameLinks(dir: string, links: InstallState['links'] = {}): boolean {
  return Object.entries(links).every(([at, stamp]) => {
    const now = stampOf(path.join(dir, at, 'package.json'));
    return stamp === null ? now === undefined : sameStamp(now, stamp);
  });
}

export async function checkScriptTree(cwd: string, shared: boolean): Promise<string[] | undefined> {
  const root = await findRoot(cwd);
  const { dir, manifest } = root;
  if (!manifest || fs.existsSync(path.join(dir, PNPM_WORKSPACE))) return undefined;

  const state = await readState(dir);
  if (!state) return needsInstallTree(manifest) ? undefined : [];

  const { stamps, tarballs } = state;
  if (state.inputs === undefined || !stamps || !tarballs || stamps.pnpm !== undefined) return undefined;
  if (!sameStamp(stampOf(path.join(dir, LOCKFILE)), stamps.lock)) return undefined;
  if (!sameStamp(stampOf(path.join(dir, 'package.json')), stamps.manifest)) return undefined;

  const { registry, scopes, fallback, hoist } = readConfig(dir);
  const hosts = fallback ? [registry, scopes, fallback] : [registry, scopes];
  const production = state.production === true;
  if (settingsOf({ production, store: state.store, hoist, hosts, platform: currentPlatform(), shared }) !== stamps.settings) return undefined;

  const listed = root.listed ?? (await workspacesOf(dir, manifest, true));
  if (!listed.proven || listed.learned || !state.summary) return undefined;
  if (!sameFiles(dir, tarballs) || !sameLinks(dir, state.links) || !treeStanding(dir, state, hoist)) return undefined;
  return state.summary.warnings;
}
