import fs from 'node:fs';
import path from 'node:path';
import { fail, isFile, realpath, unique } from './util.mjs';

const ARCHIVE_SUFFIXES = ['.a', '.lib'];
const SHARED_LIBRARY_RE = /\.(so(?:\.\d+)*|dylib)$/;
const CODEGEN_FLAG_RE = /^(-flto(=.*|-jobs=.*)?|-fuse-ld=.*|-Wl,-lto_library,.*|-m(macosx|macos)-version-min=.*|--target=.*|--sysroot=.*|-O.*)$/;
const SYSTEM_FLAG_RE = /^(-l|-L|-fsanitize=)|^(-pthread|-no-pie)$/;

export function loadTarget(buildRoot, file) {
  const wanted = realpath(file);
  const targets = JSON.parse(fs.readFileSync(path.join(buildRoot, 'meson-info', 'intro-targets.json'), 'utf8'));
  const target = targets.find(t => t.filename.some(p => realpath(p) === wanted));
  if (!target) fail(`${wanted} not found in meson introspection data`);
  return target;
}

export function compileSection(target) {
  return target.target_sources.find(s => s.language === 'c');
}

export function includeDirs(buildRoot, section) {
  return unique(section.parameters.filter(p => p.startsWith('-I')).map(p => realpath(path.resolve(buildRoot, p.slice(2)))));
}

export function linkInputs(buildRoot, target) {
  const params = target.target_sources.find(s => 'linker' in s).parameters;
  const archives = [];
  const system = [];

  for (let i = 0; i < params.length; i++) {
    const arg = params[i];
    if (arg === '-framework') {
      system.push(arg, params[++i]);
    } else if (SYSTEM_FLAG_RE.test(arg) || (path.isAbsolute(arg) && SHARED_LIBRARY_RE.test(arg))) {
      system.push(arg);
    } else if (ARCHIVE_SUFFIXES.some(s => arg.endsWith(s))) {
      const resolved = realpath(path.resolve(buildRoot, arg));
      if (isFile(resolved) && resolved.startsWith(buildRoot + path.sep)) archives.push(resolved);
      else system.push(arg);
    }
  }

  return { archives: unique(archives), systemLibs: unique(system) };
}

export function linkerFlags(target) {
  return unique(target.target_sources.find(s => 'linker' in s).parameters.filter(p => CODEGEN_FLAG_RE.test(p)));
}

export function linkFields(systemLibs) {
  const fields = { libs: [], frameworks: [], search: [], args: [] };
  for (let i = 0; i < systemLibs.length; i++) {
    const arg = systemLibs[i];
    if (arg === '-framework') fields.frameworks.push(systemLibs[++i]);
    else if (arg.startsWith('-l')) fields.libs.push(arg.slice(2));
    else if (arg.startsWith('-L')) fields.search.push(arg.slice(2));
    else fields.args.push(arg);
  }
  return fields;
}
