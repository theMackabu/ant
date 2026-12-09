import fs from 'node:fs';
import path from 'node:path';
import { ARCHIVER_STYLES, isolateRustRuntime, mergeArchives, selectArchives } from './archive.mjs';
import { packageHeaders, usedDefines } from './headers.mjs';
import { compileSection, includeDirs, linkInputs, loadTarget } from './introspect.mjs';
import { createManifest, writeMetadata } from './metadata.mjs';
import { linkShared } from './shared.mjs';
import { fail, realpath } from './util.mjs';

function packageArchive(args, archives, libDir, archiveName) {
  const scratch = fs.mkdtempSync(path.join(libDir, 'tmp'));
  try {
    const staged = path.join(scratch, archiveName);
    const isolated = archives.map(archive => isolateRustRuntime(args.nm, args.objcopy, archive, scratch));
    mergeArchives(args['archiver-style'], args.archiver, staged, isolated);
    fs.renameSync(staged, path.join(libDir, archiveName));
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}

export function bundle(args) {
  if (!ARCHIVER_STYLES.includes(args['archiver-style'])) fail(`unknown archiver style ${args['archiver-style']}`);

  const buildRoot = realpath(args['build-root']);
  const sourceRoot = realpath(args['source-root']);
  const section = compileSection(loadTarget(buildRoot, args.lib));
  const linked = linkInputs(buildRoot, loadTarget(buildRoot, args.exe));

  const libant = realpath(args.lib);
  const archives = selectArchives(args.nm, [libant, ...linked.archives.filter(a => a !== libant)]);
  const systemLibs = linked.systemLibs;

  const out = args.out;
  const libDir = path.join(out, 'lib');
  const archiveName = args['archiver-style'] === 'lib' ? 'ant.lib' : 'libant.a';

  fs.rmSync(out, { recursive: true, force: true });
  fs.mkdirSync(libDir, { recursive: true });
  packageArchive(args, archives, libDir, archiveName);

  const headerText = packageHeaders({ buildRoot, sourceRoot, section, dirs: includeDirs(buildRoot, section), out });
  const defines = usedDefines(section, headerText);
  const shared = args.shared ? linkShared(args, libDir, archiveName, systemLibs) : '';

  const manifest = createManifest({ args, archiveName, shared, defines, systemLibs });
  writeMetadata(out, manifest, { defines, systemLibs });
}
