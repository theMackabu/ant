import fs from 'node:fs';
import path from 'node:path';
import { definedSymbols } from './archive.mjs';
import { render } from './template.mjs';
import { fail, run } from './util.mjs';

export const ABI_SYMBOL_RE = /^_?Ant_Embed_/;
const SHARED_DIR = 'shared';

const PLATFORMS = {
  darwin: {
    name: 'libant.dylib',
    exports: symbols => symbols.join('\n') + '\n',
    flags: (name, exportsFile) => ['-dynamiclib', `-Wl,-install_name,@rpath/${name}`, `-Wl,-exported_symbols_list,${exportsFile}`],
  },
  linux: {
    name: 'libant.so',
    exports: symbols => render('exports.map.in', { SYMBOLS: symbols.map(symbol => `    ${symbol};`).join('\n') }),
    flags: (name, exportsFile) => ['-shared', `-Wl,--version-script=${exportsFile}`],
  },
};

export function linkShared({ system, cxx, extra, nm }, libDir, archiveName, systemLibs) {
  const platform = PLATFORMS[system];
  if (!platform || !cxx?.length) return '';

  const archive = path.join(libDir, archiveName);
  const symbols = [...(definedSymbols(nm, archive, { partial: true }) ?? [])].filter(s => ABI_SYMBOL_RE.test(s)).sort();
  if (symbols.length === 0) fail(`${archiveName} exports no Ant_Embed_ symbols`);

  const exportsFile = path.join(libDir, 'libant.exports');
  const roots = symbols.map(symbol => `-Wl,-u,${symbol}`);
  fs.writeFileSync(exportsFile, platform.exports(symbols));

  const sharedDir = path.join(libDir, SHARED_DIR);
  fs.mkdirSync(sharedDir, { recursive: true });
  run([...cxx, ...extra, ...platform.flags(platform.name, exportsFile), ...roots, archive, ...systemLibs, '-o', path.join(sharedDir, platform.name)]);
  fs.rmSync(exportsFile);

  return `lib/${SHARED_DIR}/${platform.name}`;
}
