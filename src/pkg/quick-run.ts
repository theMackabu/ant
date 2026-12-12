import { parseManifest } from 'upm/src/package-json.ts';
import { statePath } from 'upm/src/state.ts';

import fs from 'node:fs';
import path from 'node:path';

import { useAnt } from './paths.ts';
import { needsInstallTree, PNPM_WORKSPACE } from './project.ts';
import { useDefaultRegistry } from './registry.ts';
import { readScripts, runScript, shellLine } from './run.ts';
import { loadConfig } from './settings.ts';
import { printBanner } from './ui/banner.ts';
import { note } from './ui/output.ts';

function standalone(dir: string, manifest: ReturnType<typeof parseManifest>): boolean {
  if (needsInstallTree(manifest) || fs.existsSync(statePath(dir)) || fs.existsSync(path.join(dir, PNPM_WORKSPACE))) return false;
  for (;;) {
    const parent = path.dirname(dir);
    if (parent === dir) return true;
    if (fs.existsSync(path.join(parent, 'package.json'))) return false;
    dir = parent;
  }
}

export async function quickRun(argv: string[]): Promise<number | undefined> {
  const [verb, name, ...rest] = argv;
  if (verb !== 'run' || !name || name.startsWith('-')) return undefined;

  const dir = process.cwd();
  const file = path.join(dir, 'package.json');
  let manifest: ReturnType<typeof parseManifest>;
  let scripts: Record<string, string>;
  try {
    manifest = parseManifest(fs.readFileSync(file, 'utf8'), file);
    scripts = readScripts(manifest, file);
  } catch {
    return undefined;
  }
  if (!Object.hasOwn(scripts, name)) return undefined;

  useAnt();
  const config = loadConfig();
  useDefaultRegistry(config);

  if (!standalone(dir, manifest)) {
    const { checkScriptTree } = await import('ant:internal/pkg_tree');
    const warnings = await checkScriptTree(dir, config.sharedLeaves === 'on').catch(() => undefined);
    if (!warnings) return undefined;
    for (const warning of warnings) note(warning, 'warn');
  }

  const command = scripts[name]!;
  const scriptArgs = rest[0] === '--' ? rest.slice(1) : rest;
  printBanner({ script: name, line: shellLine(command, scriptArgs), workspace: undefined });
  return await runScript({ dir, file, name, command, args: scriptArgs, pkg: manifest });
}
