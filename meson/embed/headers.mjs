import fs from 'node:fs';
import path from 'node:path';
import { glob } from '../lib/glob.mjs';
import { render } from './template.mjs';
import { capture, fail, isFile, realpath, writeFile } from './util.mjs';

const INCLUDE_RE = /^(\s*#\s*include\s*)([<"])([^>"]+)[>"]/gm;
const PRAGMA_ONCE_RE = /^\s*#\s*pragma\s+once\b.*$/m;
const SDK_SETTINGS = 'SDKSettings.json';
const SCAN_FLAG_PREFIXES = ['-I', '-D', '-std='];

const EXTERN_C_OPEN = render('extern-c-open.h.in').replace(/\n$/, '');
const EXTERN_C_CLOSE = render('extern-c-close.h.in');
const externCxx = include => render('extern-cxx-include.h.in', { INCLUDE: include }).replace(/\n$/, '');

function readHeader(file) {
  const bytes = fs.readFileSync(file);
  const utf8 = bytes.toString('utf8');
  const encoding = Buffer.from(utf8, 'utf8').equals(bytes) ? 'utf8' : 'latin1';
  return { text: bytes.toString(encoding).replace(/\r\n?/g, '\n'), encoding };
}

function headerClosure(buildRoot, section, headers) {
  const flags = section.parameters.filter(p => SCAN_FLAG_PREFIXES.some(prefix => p.startsWith(prefix)));
  const argv = [...section.compiler, ...flags, '-x', 'c', '-MM', '-MG', ...headers];
  const result = capture(argv, { cwd: buildRoot });
  if (result.error || result.status !== 0) {
    process.stderr.write(result.stderr ?? '');
    fail(`${argv[0]} failed while scanning header dependencies`);
  }

  const deps = new Set();
  for (const token of result.stdout.replaceAll('\\\n', ' ').split(/\s+/)) {
    if (!token || token.endsWith(':') || path.basename(token) === SDK_SETTINGS) continue;
    const resolved = realpath(path.resolve(buildRoot, token));
    if (isFile(resolved)) deps.add(resolved);
  }
  return deps;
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
    return wrapped ? externCxx(match) : match;
  });

  const content = wrapped ? rewritten.replace(PRAGMA_ONCE_RE, match => match + EXTERN_C_OPEN) + EXTERN_C_CLOSE : rewritten;
  return { content, encoding };
}

function headerNames(buildRoot, sourceRoot, section, dirs) {
  const includeRoot = path.join(sourceRoot, 'include');
  const headers = glob(path.join(includeRoot, '**', '*.h'));
  if (headers.length === 0) fail(`no headers under ${includeRoot}`);

  const names = new Map();
  const placed = new Map();
  for (const header of [...headerClosure(buildRoot, section, headers)].sort()) {
    const name = distName(dirs, header);
    if (placed.has(name) && placed.get(name) !== header) fail(`${header} and ${placed.get(name)} both map to ${name}`);
    placed.set(name, header);
    names.set(header, name);
  }

  for (const header of glob(path.join(includeRoot, '**', '*.hh')).map(realpath).sort()) {
    names.set(header, distName(dirs, header));
  }
  return names;
}

export function packageHeaders({ buildRoot, sourceRoot, section, dirs, out }) {
  const names = headerNames(buildRoot, sourceRoot, section, dirs);
  const umbrella = names.get(path.join(sourceRoot, 'include', 'ant.h'));
  if (!umbrella) fail('include/ant.h is not part of the header closure');

  const text = [];
  for (const [header, name] of names) {
    const { content, encoding } = namespaced(dirs, names, header);
    writeFile(path.join(out, 'include', name), content, encoding);
    text.push(content);
  }

  writeFile(path.join(out, 'include', 'ant.h'), render('umbrella.h.in', { UMBRELLA: umbrella }));
  return text.join('\n');
}

export function usedDefines(section, headerText) {
  const used = new Set(headerText.match(/\b\w+\b/g));
  return section.parameters.filter(p => p.startsWith('-D') && p !== '-DNDEBUG' && used.has(p.slice(2).split('=', 1)[0]));
}
