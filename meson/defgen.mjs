import fs from 'node:fs';
import { fileURLToPath } from 'node:url';

const DEF = /^(\s*)#(\s*)def\s+(.*?)\s*$/;
const ENDDEF = /^\s*#\s*enddef\s*$/;
const MASK = /^(\s*)#\s*mask\b\s*(.*?)\s*$/;
const IDENT = /^[A-Za-z_]\w*$/;
const HEAD = /^[A-Za-z_]\w*(\([^()]*\))?$/;
const LITERAL = /"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'/g;

function fail(file, lineno, message) {
  process.stderr.write(`${file}:${lineno}: error: ${message}\n`);
  process.exit(1);
}

function expandedWidth(line) {
  let width = 0;
  for (const ch of line) width = ch === '\t' ? width + 8 - (width % 8) : width + 1;
  return width;
}

function emit(out, head, body) {
  const lines = [head, ...body.map(line => line.trimEnd())];
  const width = Math.max(0, ...lines.slice(0, -1).map(expandedWidth));
  for (const line of lines.slice(0, -1)) out.push(line + ' '.repeat(width - expandedWidth(line)) + ' \\');
  out.push(lines.at(-1), '');
}

function mask(file, lineno, indent, spec) {
  const [, name, rest = ''] = /^(\S+)\s*(.*)$/.exec(spec) ?? [];
  if (!name || !IDENT.test(name)) fail(file, lineno, '#mask takes a name followed by a comma-separated list of bit positions');
  const items = rest.split(',').map(item => item.trim());
  if (items.some(item => !IDENT.test(item))) fail(file, lineno, `#mask ${name} needs a comma-separated list of identifiers`);
  const repeated = items.find((item, index) => items.indexOf(item) !== index);
  if (repeated) fail(file, lineno, `#mask ${name} lists ${repeated} twice`);
  if (items.length > 32) fail(file, lineno, `#mask ${name} has more than 32 bits`);
  const bits = items.map(item => `(1u << (${item}))`).join(' | ');
  return `${indent}static constexpr uint32_t ${name} = ${bits};`;
}

function expand(file, text) {
  const out = [`#line 1 "${file}"`];
  let head = null;
  let body = [];
  let start = 0;
  const lines = text.split('\n');
  if (lines.at(-1) === '') lines.pop();
  lines.forEach((line, index) => {
    const lineno = index + 1;
    const opening = DEF.exec(line);
    if (head === null) {
      if (ENDDEF.test(line)) fail(file, lineno, '#enddef without #def');
      const masked = MASK.exec(line);
      if (masked) {
        out.push(mask(file, lineno, masked[1], masked[2]));
        return;
      }
      if (!opening) {
        out.push(line);
        return;
      }
      if (!HEAD.test(opening[3])) {
        fail(file, lineno, '#def takes a macro name and optional parameter list, with the body on the following lines');
      }
      head = `${opening[1]}#${opening[2]}define ${opening[3]}`;
      body = [];
      start = lineno;
      return;
    }
    if (ENDDEF.test(line)) {
      emit(out, head, body);
      head = null;
      return;
    }
    if (opening) fail(file, lineno, `#def inside the #def opened on line ${start}`);
    if (line.trimStart().startsWith('#')) fail(file, lineno, 'preprocessing directives are not allowed inside #def');
    if (line.trimEnd().endsWith('\\')) fail(file, lineno, 'line continuations are not needed inside #def');
    if (line.replace(LITERAL, '').includes('//')) {
      fail(file, lineno, '// comments would swallow the rest of the macro; use /* */');
    }
    body.push(line);
  });
  if (head !== null) fail(file, start, '#def without #enddef');
  return out.join('\n') + '\n';
}

const [source, output, depfile] = process.argv.slice(2);
const text = fs.readFileSync(source, 'utf8').replace(/\r\n?/g, '\n');
fs.writeFileSync(output, expand(source, text));
if (depfile) {
  const deps = [output + ':', source, fileURLToPath(import.meta.url)];
  fs.writeFileSync(depfile, deps.map(p => p.replaceAll(' ', '\\ ')).join(' ') + '\n');
}
