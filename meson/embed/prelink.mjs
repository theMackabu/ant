import fs from 'node:fs';
import path from 'node:path';
import { definedSymbols, mergeArchives } from './archive.mjs';
import { linkerFlags, loadTarget } from './introspect.mjs';
import { ABI_SYMBOL_RE } from './shared.mjs';
import { capture, fail, realpath, run, writeFile } from './util.mjs';

const EXPORT_FLAGS = {
  darwin: exportsFile => [`-Wl,-exported_symbols_list,${exportsFile}`],
};

export function prelink(args) {
  const dist = realpath(args.dist);
  const manifest = JSON.parse(fs.readFileSync(path.join(dist, 'lib', 'libant.json'), 'utf8'));
  const archive = path.join(dist, manifest.archive);
  const system = manifest.target.system;

  const symbols = [...(definedSymbols(args.nm, archive, { partial: true }) ?? [])].filter(s => ABI_SYMBOL_RE.test(s)).sort();
  if (symbols.length === 0) fail(`${archive} exports no Ant_Embed_ symbols`);

  const out = args.out;
  const libDir = path.join(out, 'lib');
  fs.rmSync(out, { recursive: true, force: true });
  fs.mkdirSync(libDir, { recursive: true });

  const exportsFile = path.join(libDir, 'libant.exports');
  const object = path.join(libDir, 'libant.o');
  fs.writeFileSync(exportsFile, symbols.join('\n') + '\n');

  const buildRoot = realpath(args['build-root']);
  const flags = linkerFlags(loadTarget(buildRoot, args.exe));
  const roots = symbols.map(symbol => `-Wl,-u,${symbol}`);
  const exported = EXPORT_FLAGS[system]?.(exportsFile) ?? [];
  run([...args.cxx, '-r', '-nostdlib', ...flags, ...roots, ...exported, archive, '-o', object], { cwd: buildRoot });

  if (!(system in EXPORT_FLAGS)) {
    if (!args.objcopy) fail('no objcopy was found to hide the symbols outside the embedding ABI');
    const flags = [`--keep-global-symbols=${exportsFile}`];
    if (system === 'linux') {
      const sections = capture(['readelf', '-SW', object]);
      if (sections.status !== 0) fail(sections.error?.message || sections.stderr);
      if (/\s\.llvm\.call-graph-profile\s+(?:\S+\s+){4}00\s/.test(sections.stdout)) {
        flags.push('--remove-section=.llvm.call-graph-profile');
      }
    }
    run([args.objcopy, ...flags, object]);
  }

  mergeArchives(args['archiver-style'], args.archiver, path.join(libDir, path.basename(manifest.archive)), [object]);
  fs.rmSync(object);
  fs.rmSync(exportsFile);

  const prebuilt = { ...manifest, archive: `lib/${path.basename(manifest.archive)}`, shared: '', prelinked: true };
  writeFile(path.join(libDir, 'libant.json'), JSON.stringify(prebuilt, null, 2) + '\n');
}
