import fs from 'node:fs';
import path from 'node:path';

import { parseArgs } from '../args.ts';
import type { Spec } from '../args.ts';
import { addGlobal, removeGlobal } from '../global/packages.ts';
import { pinSpecs } from '../land.ts';
import { afterInstall } from '../lifecycle/report.ts';
import { migrateLockb } from '../lockb/migrate.ts';
import { writeJson } from '../project.ts';
import { useProjectStore } from '../registry.ts';
import { projectRoot, upm } from '../session.ts';
import type { Session } from '../session.ts';
import { note, usage } from '../ui/output.ts';

function startProject(session: Session): string | undefined {
  const root = projectRoot(session);
  const file = path.join(root, 'package.json');
  if (fs.existsSync(file)) return undefined;
  writeJson(file, { dependencies: {} });
  session.dir = root;
  session.projectStore = useProjectStore(session.settings, root);
  return file;
}

async function addTo(command: string, specs: Spec[], flags: string[], session: Session): Promise<number> {
  const created = startProject(session);
  let code = 1;
  try {
    const wanted = await pinSpecs(specs, projectRoot(session));
    code = await upm([command, ...wanted, ...flags], session);
  } finally {
    if (created && code !== 0) fs.rmSync(created, { force: true });
  }
  if (created && code === 0) note('created package.json');
  return code;
}

export async function install(command: string, args: string[], session: Session): Promise<number> {
  const { specs, flags, global } = parseArgs(args);
  const names = specs.map(({ spec }) => spec);

  if (global) {
    if (command === 'remove') return await removeGlobal(names, flags, session);
    if (specs.length === 0) return usage('add -g needs at least one spec');
    return await addGlobal(specs, flags, session);
  }

  await migrateLockb(session);
  const adds = command === 'add' || (command === 'install' && specs.length > 0);
  const code = adds ? await addTo(command, specs, flags, session) : await upm([command, ...names, ...flags], session);
  return code !== 0 ? code : await afterInstall(session, flags);
}
