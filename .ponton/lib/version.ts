export interface ReleaseVersion {
  tag: string;
  core: string;
  version: string;
}

export function parseVersion(tag: string): ReleaseVersion {
  const match = /^v(\d+)\.(\d+)\.([0-9a-f]+)\.(\d+)$/.exec(tag);
  if (!match) throw new Error(`Expected v<major>.<minor>.<hash>.<patch>, got ${tag}`);

  const [, major, minor, hash, patch] = match;
  const core = `${major}.${minor}.${patch}`;

  return { tag, core, version: `${core}+${hash}` };
}
