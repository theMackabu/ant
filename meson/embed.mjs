import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { parseArgs } from 'node:util';
import { glob } from './lib/glob.mjs';

const ARCHIVE_SUFFIXES = ['.a', '.lib'];
const UNDEFINED_TYPES = new Set(['U', 'u', 'w', 'v']);

const INCLUDE_RE = /^(\s*#\s*include\s*)([<"])([^>"]+)[>"]/gm;
const PRAGMA_ONCE_RE = /^\s*#\s*pragma\s+once\b.*$/m;

const CXX_OPEN = '\n#ifdef __cplusplus\nextern "C" {\n#endif';
const CXX_CLOSE = '\n#ifdef __cplusplus\n}\n#endif\n';
const cxxSystemInclude = include => `#ifdef __cplusplus\nextern "C++" {\n#endif\n${include}\n#ifdef __cplusplus\n}\n#endif`;

function fail(message) {
  console.error(`embed: ${message}`);
  process.exit(1);
}

function realpath(p) {
  try {
    return fs.realpathSync(p);
  } catch {
    return path.resolve(p);
  }
}

function isFile(p) {
  return fs.statSync(p, { throwIfNoEntry: false })?.isFile() ?? false;
}

function unique(items) {
  return [...new Set(items)];
}

function run(argv, options = {}) {
  const result = spawnSync(argv[0], argv.slice(1), { stdio: 'inherit', ...options });
  if (result.error) fail(`${argv[0]}: ${result.error.message}`);
  if (result.status !== 0) {
    if (result.stderr) process.stderr.write(result.stderr);
    fail(`${argv[0]} exited with status ${result.status ?? result.signal}`);
  }
  return result;
}

function capture(argv, options = {}) {
  return spawnSync(argv[0], argv.slice(1), { encoding: 'utf8', maxBuffer: 1 << 30, stdio: ['ignore', 'pipe', 'pipe'], ...options });
}

function shellQuote(value) {
  if (value === '') return "''";
  if (/^[A-Za-z0-9_@%+=:,./-]+$/.test(value)) return value;
  return "'" + value.replaceAll("'", `'"'"'`) + "'";
}

function shellSplit(text) {
  const out = [];
  let token = null;
  let quote = null;
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (quote === "'") {
      if (c === "'") quote = null;
      else token += c;
    } else if (quote === '"') {
      if (c === '"') quote = null;
      else if (c === '\\' && (text[i + 1] === '"' || text[i + 1] === '\\')) token += text[++i];
      else token += c;
    } else if (/\s/.test(c)) {
      if (token !== null) out.push(token);
      token = null;
    } else {
      token ??= '';
      if (c === "'" || c === '"') quote = c;
      else if (c === '\\' && i + 1 < text.length) token += text[++i];
      else token += c;
    }
  }
  if (quote) fail(`unterminated quote in ${text}`);
  if (token !== null) out.push(token);
  return out;
}

function readHeader(file) {
  const bytes = fs.readFileSync(file);
  const utf8 = bytes.toString('utf8');
  const encoding = Buffer.from(utf8, 'utf8').equals(bytes) ? 'utf8' : 'latin1';
  return { text: bytes.toString(encoding).replace(/\r\n?/g, '\n'), encoding };
}

function loadTarget(buildRoot, file) {
  const wanted = realpath(file);
  const targets = JSON.parse(fs.readFileSync(path.join(buildRoot, 'meson-info', 'intro-targets.json'), 'utf8'));
  const target = targets.find(t => t.filename.some(p => realpath(p) === wanted));
  if (!target) fail(`${wanted} not found in meson introspection data`);
  return target;
}

function linkInputs(buildRoot, target) {
  const section = target.target_sources.find(s => 'linker' in s);
  const archives = [];
  const system = [];
  const params = section.parameters;
  for (let i = 0; i < params.length; i++) {
    const arg = params[i];
    if (arg === '-framework') {
      system.push(arg, params[++i]);
    } else if (arg.startsWith('-l') || arg.startsWith('-L') || arg.startsWith('-fsanitize=') || arg === '-pthread' || arg === '-no-pie') {
      system.push(arg);
    } else if (path.isAbsolute(arg) && /\.(so(?:\.\d+)*|dylib)$/.test(arg)) {
      system.push(arg);
    } else if (ARCHIVE_SUFFIXES.some(s => arg.endsWith(s))) {
      const resolved = realpath(path.resolve(buildRoot, arg));
      if (isFile(resolved) && resolved.startsWith(buildRoot + path.sep)) archives.push(resolved);
      else system.push(arg);
    }
  }
  return [unique(archives), unique(system)];
}

function compileSection(target) {
  return target.target_sources.find(s => s.language === 'c');
}

function definedSymbols(nm, archive, partial = false) {
  const result = capture([nm, '-g', '-P', '--defined-only', archive]);
  if (result.error || (result.status !== 0 && !partial)) return null;
  const symbols = new Set();
  for (const line of result.stdout.split('\n')) {
    const fields = line.trim().split(/\s+/);
    if (fields.length >= 2 && !fields[0].endsWith(':') && fields[1].length === 1 && !UNDEFINED_TYPES.has(fields[1])) {
      symbols.add(fields[0]);
    }
  }
  return symbols;
}

function selectArchives(nm, archives) {
  const selected = [];
  const seen = new Set();
  for (const archive of archives) {
    const symbols = definedSymbols(nm, archive);
    if (selected.length && symbols !== null && [...symbols].every(s => seen.has(s))) continue;
    selected.push(archive);
    for (const s of symbols ?? []) seen.add(s);
  }
  return selected;
}

function mergeArchives(style, tool, output, archives) {
  if (style === 'libtool') {
    run([tool, '-static', '-o', output, ...archives]);
  } else if (style === 'lib') {
    run([tool, '/NOLOGO', '/OUT:' + output, ...archives]);
  } else {
    const script = archives.map(a => `ADDLIB ${a}\n`).join('');
    run([tool, '-M'], { input: `CREATE ${output}\n${script}SAVE\nEND\n`, stdio: ['pipe', 'inherit', 'inherit'] });
  }
}

function headerClosure(buildRoot, section, headers) {
  const flags = section.parameters.filter(p => p.startsWith('-I') || p.startsWith('-D') || p.startsWith('-std='));
  const argv = [...section.compiler, ...flags, '-x', 'c', '-MM', '-MG', ...headers];
  const result = capture(argv, { cwd: buildRoot });
  if (result.error || result.status !== 0) {
    process.stderr.write(result.stderr ?? '');
    fail(`${argv[0]} failed while scanning header dependencies`);
  }
  const deps = new Set();
  for (const token of result.stdout.replaceAll('\\\n', ' ').split(/\s+/)) {
    if (!token || token.endsWith(':')) continue;
    const resolved = realpath(path.resolve(buildRoot, token));
    if (isFile(resolved)) deps.add(resolved);
  }
  return deps;
}

function includeDirs(buildRoot, section) {
  return unique(section.parameters.filter(p => p.startsWith('-I')).map(p => realpath(path.resolve(buildRoot, p.slice(2)))));
}

function distName(dirs, header) {
  const owners = dirs.filter(d => header.startsWith(d + path.sep));
  if (owners.length === 0) fail(`${header} is not under any include directory`);
  const owner = owners.reduce((best, d) => (d.length > best.length ? d : best));
  return 'ant/' + path.relative(owner, header).split(path.sep).join('/');
}

function resolveInclude(dirs, including, quote, name) {
  const search = quote === '"' ? [path.dirname(including), ...dirs] : dirs;
  for (const dir of search) {
    const candidate = path.join(dir, name);
    if (isFile(candidate)) return realpath(candidate);
  }
  return null;
}

function namespaced(dirs, names, header) {
  const { text, encoding } = readHeader(header);
  const wrapped = !header.endsWith('.hh') && PRAGMA_ONCE_RE.test(text);
  const rewritten = text.replace(INCLUDE_RE, (match, prefix, quote, name) => {
    const target = resolveInclude(dirs, header, quote, name);
    if (names.has(target)) return `${prefix}<${names.get(target)}>`;
    return wrapped ? cxxSystemInclude(match) : match;
  });
  const content = wrapped ? rewritten.replace(PRAGMA_ONCE_RE, match => match + CXX_OPEN) + CXX_CLOSE : rewritten;
  return { content, encoding };
}

function writePc(file, version, defines, systemLibs) {
  const cflags = ['-I${includedir}', ...defines.map(shellQuote)].join(' ');
  const libs = ['-L${libdir}', '-lant', ...systemLibs.map(shellQuote)].join(' ');
  fs.writeFileSync(
    file,
    'prefix=${pcfiledir}/../..\n' +
      'libdir=${prefix}/lib\n' +
      'includedir=${prefix}/include\n\n' +
      'Name: libant\n' +
      "Description: javascript for 🐜's\n" +
      `Version: ${version}\n` +
      `Cflags: ${cflags}\n` +
      `Libs: ${libs}\n`,
  );
}

const RUST_RUNTIME_SYMBOLS = ['rust_eh_personality'];

function isolateRustRuntime(nm, objcopy, archive, scratch) {
  const symbols = definedSymbols(nm, archive, true);
  if (symbols === null) return archive;
  const renames = [];
  for (const name of RUST_RUNTIME_SYMBOLS) {
    for (const prefix of ['', '_']) {
      if (symbols.has(prefix + name)) renames.push('--redefine-sym', `${prefix}${name}=${prefix}ant_${name}`);
    }
  }
  if (renames.length === 0) return archive;
  if (!objcopy) fail(`${path.basename(archive)} defines ${RUST_RUNTIME_SYMBOLS.join(', ')} and no objcopy was found to rename it`);
  const isolated = path.join(scratch, 'isolated-' + path.basename(archive));
  run([objcopy, ...renames, archive, isolated]);
  return isolated;
}

function linkFields(systemLibs) {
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

function writeManifest(file, args, archiveName, defines, systemLibs) {
  const manifest = {
    version: args.version,
    archive: `lib/${archiveName}`,
    include: 'include',
    defines: defines.map(d => d.slice(2)),
    cxx_runtime: args['cxx-runtime'] ?? '',
    target: { system: args.system ?? '', cpu: args.cpu ?? '', deployment: args.deployment ?? '' },
    link: linkFields(systemLibs),
  };
  fs.writeFileSync(file, JSON.stringify(manifest, null, 2) + '\n');
  return manifest;
}

function cmakeList(items) {
  return '"' + items.map(item => item.replaceAll('\\', '\\\\').replaceAll('"', '\\"').replaceAll(';', '\\;')).join(';') + '"';
}

function writeCmake(file, manifest) {
  const link = manifest.link;
  const libraries = [
    ...link.search.map(dir => `-L${dir}`),
    ...link.libs.map(lib => `-l${lib}`),
    ...link.frameworks.map(name => `-framework ${name}`),
    ...link.args,
  ];
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(
    file,
    'get_filename_component(ANT_PREFIX "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)\n' +
      `set(ANT_VERSION "${manifest.version}")\n` +
      `set(ANT_DEPLOYMENT_TARGET "${manifest.target.deployment}")\n\n` +
      'if(NOT TARGET ant::ant)\n' +
      '  add_library(ant::ant STATIC IMPORTED GLOBAL)\n' +
      '  set_target_properties(ant::ant PROPERTIES\n' +
      `    IMPORTED_LOCATION "\${ANT_PREFIX}/${manifest.archive}"\n` +
      '    IMPORTED_LINK_INTERFACE_LANGUAGES "C;CXX"\n' +
      `    INTERFACE_INCLUDE_DIRECTORIES "\${ANT_PREFIX}/${manifest.include}"\n` +
      `    INTERFACE_COMPILE_DEFINITIONS ${cmakeList(manifest.defines)}\n` +
      `    INTERFACE_LINK_LIBRARIES ${cmakeList(libraries)}\n` +
      '  )\n' +
      '  if(APPLE AND ANT_DEPLOYMENT_TARGET AND (NOT CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS ANT_DEPLOYMENT_TARGET))\n' +
      '    set_property(TARGET ant::ant APPEND PROPERTY INTERFACE_COMPILE_OPTIONS "-mmacosx-version-min=${ANT_DEPLOYMENT_TARGET}")\n' +
      '    set_property(TARGET ant::ant APPEND PROPERTY INTERFACE_LINK_OPTIONS "-mmacosx-version-min=${ANT_DEPLOYMENT_TARGET}")\n' +
      '  endif()\n' +
      'endif()\n',
  );
}

function bundle(args) {
  const buildRoot = realpath(args['build-root']);
  const sourceRoot = realpath(args['source-root']);
  const exe = loadTarget(buildRoot, args.exe);
  const lib = loadTarget(buildRoot, args.lib);
  const section = compileSection(lib);

  const [linked, systemLibs] = linkInputs(buildRoot, exe);
  const libant = realpath(args.lib);
  const archives = selectArchives(args.nm, [libant, ...linked.filter(a => a !== libant)]);

  const out = args.out;
  fs.rmSync(out, { recursive: true, force: true });
  fs.mkdirSync(path.join(out, 'lib', 'pkgconfig'), { recursive: true });

  const archiveName = args['archiver-style'] === 'lib' ? 'ant.lib' : 'libant.a';
  const tmp = fs.mkdtempSync(path.join(out, 'tmp'));
  try {
    const staged = path.join(tmp, archiveName);
    const isolated = archives.map(archive => isolateRustRuntime(args.nm, args.objcopy, archive, tmp));
    mergeArchives(args['archiver-style'], args.archiver, staged, isolated);
    fs.renameSync(staged, path.join(out, 'lib', archiveName));
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }

  const headers = glob(path.join(sourceRoot, 'include', '**', '*.h'));
  if (headers.length === 0) fail(`no headers under ${sourceRoot}/include`);
  const dirs = includeDirs(buildRoot, section);
  const names = new Map();
  const placed = new Map();
  for (const header of [...headerClosure(buildRoot, section, headers)].sort()) {
    const name = distName(dirs, header);
    if (placed.has(name) && placed.get(name) !== header) fail(`${header} and ${placed.get(name)} both map to ${name}`);
    placed.set(name, header);
    names.set(header, name);
  }

  for (const header of glob(path.join(sourceRoot, 'include', '**', '*.hh')).map(realpath).sort()) {
    names.set(header, distName(dirs, header));
  }

  const text = [];
  for (const [header, name] of names) {
    const { content, encoding } = namespaced(dirs, names, header);
    const dest = path.join(out, 'include', name);
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.writeFileSync(dest, content, encoding);
    text.push(content);
  }

  const umbrella = names.get(path.join(sourceRoot, 'include', 'ant.h'));
  if (!umbrella) fail('include/ant.h is not part of the header closure');
  fs.writeFileSync(path.join(out, 'include', 'ant.h'), `#include <${umbrella}>\n`);

  const used = new Set(text.join('\n').match(/\b\w+\b/g));
  const defines = section.parameters.filter(p => p.startsWith('-D') && p !== '-DNDEBUG' && used.has(p.slice(2).split('=', 1)[0]));
  writePc(path.join(out, 'lib', 'pkgconfig', 'libant.pc'), args.version, defines, systemLibs);
  const manifest = writeManifest(path.join(out, 'lib', 'libant.json'), args, archiveName, defines, systemLibs);
  writeCmake(path.join(out, 'lib', 'cmake', 'ant', 'AntConfig.cmake'), manifest);
}

function pcFields(file) {
  const variables = new Map([['pcfiledir', path.dirname(realpath(file))]]);
  const fields = {};
  const expand = value => {
    for (const [name, replacement] of variables) value = value.replaceAll('${' + name + '}', replacement);
    return value;
  };
  for (const line of fs.readFileSync(file, 'utf8').split('\n')) {
    const eq = line.indexOf('=');
    const colon = line.indexOf(': ');
    if (eq >= 0 && !line.slice(0, eq).includes(':')) variables.set(line.slice(0, eq), expand(line.slice(eq + 1)));
    else if (colon >= 0) fields[line.slice(0, colon)] = expand(line.slice(colon + 2));
  }
  for (const name of ['Cflags', 'Libs']) if (!(name in fields)) fail(`${file} has no ${name} field`);
  return { Cflags: shellSplit(fields.Cflags), Libs: shellSplit(fields.Libs) };
}

function example(args) {
  const fields = pcFields(path.join(args.dist, 'lib', 'pkgconfig', 'libant.pc'));
  const obj = args.out + '.o';
  run([...args.cc, '-std=gnu23', ...args.extra, ...fields.Cflags, '-c', args.source, '-o', obj]);
  run([...args.cxx, ...args.extra, obj, ...fields.Libs, '-o', args.out]);
  fs.rmSync(obj);
}

const BINDINGS = {
  rust(args, env, check) {
    const manifest = path.join(args.package, 'Cargo.toml');
    const base = [args.tool, 'build', '--manifest-path', manifest, '--target-dir', args.work];
    run([...base, '--package', 'ant', '--example', 'embed'], { env });
    if (check) run([args.tool, 'test', '--manifest-path', manifest, '--target-dir', args.work], { env });
    return path.join(args.work, 'debug', 'examples', 'embed');
  },
  zig(args, env, check) {
    const prefix = path.join(args.work, 'out');
    const base = [args.tool, 'build', '--build-file', path.join(args.package, 'build.zig'), `-Dant-embed=${args.dist}`];
    const dirs = ['--prefix', prefix, '--cache-dir', path.join(args.work, 'cache')];
    run([...base, ...dirs, 'install', ...(check ? ['test'] : [])], { env, cwd: args.package });
    return path.join(prefix, 'bin', 'ant-zig-example');
  },
  cxx(args, env, check) {
    const configure = [args.tool, '-S', args.package, '-B', args.work, `-DANT_EMBED_DIR=${args.dist}`, '-DCMAKE_BUILD_TYPE=Release'];
    if (args.cxx?.length) configure.push(`-DCMAKE_CXX_COMPILER=${args.cxx[0]}`);
    if (args.generator) configure.push('-G', args.generator);
    run(configure, { env });
    run([args.tool, '--build', args.work], { env });
    if (check) run([path.join(path.dirname(args.tool), 'ctest'), '--test-dir', args.work, '--output-on-failure'], { env });
    return path.join(args.work, 'ant-cxx-example');
  },
};

function binding(args) {
  const build = BINDINGS[args.lang];
  if (!build) fail(`unknown binding ${args.lang}`);
  const dist = realpath(args.dist);
  const env = { ...process.env, ANT_EMBED_DIR: dist };
  fs.mkdirSync(args.work, { recursive: true });
  const built = build({ ...args, dist, package: realpath(args.package), work: path.resolve(args.work) }, env, args.check);
  const suffix = isFile(built) ? '' : '.exe';
  if (args.out) fs.copyFileSync(built + suffix, args.out);
}

const COMMANDS = {
  bundle: {
    run: bundle,
    required: ['build-root', 'source-root', 'exe', 'lib', 'nm', 'archiver', 'archiver-style', 'version', 'out'],
  },
  example: { run: example, required: ['dist', 'source', 'out', 'cc', 'cxx'] },
  binding: { run: binding, required: ['lang', 'dist', 'package', 'work', 'tool'] },
};

const { values, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    'build-root': { type: 'string' },
    'source-root': { type: 'string' },
    exe: { type: 'string' },
    lib: { type: 'string' },
    nm: { type: 'string' },
    objcopy: { type: 'string' },
    'cxx-runtime': { type: 'string' },
    system: { type: 'string' },
    cpu: { type: 'string' },
    deployment: { type: 'string' },
    archiver: { type: 'string' },
    'archiver-style': { type: 'string' },
    version: { type: 'string' },
    out: { type: 'string' },
    dist: { type: 'string' },
    source: { type: 'string' },
    cc: { type: 'string', multiple: true },
    cxx: { type: 'string', multiple: true },
    lang: { type: 'string' },
    package: { type: 'string' },
    work: { type: 'string' },
    tool: { type: 'string' },
    generator: { type: 'string' },
    check: { type: 'boolean', default: false },
    extra: { type: 'string', multiple: true, default: [] },
  },
});

const command = COMMANDS[positionals[0]];
if (!command || positionals.length !== 1) fail('usage: embed.mjs <bundle|example|binding> [options]');
for (const name of command.required) if (values[name] === undefined) fail(`--${name} is required`);
if (command.run === bundle && !['libtool', 'mri', 'lib'].includes(values['archiver-style'])) {
  fail(`unknown archiver style ${values['archiver-style']}`);
}
command.run(values);
