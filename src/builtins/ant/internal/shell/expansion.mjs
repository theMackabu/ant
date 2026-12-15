// @ant: compact_on_build
import fs from 'node:fs';
import os from 'node:os';
import { rawByte, toBytes } from 'ant:internal/shell/bytes';
import { SCALAR, INDEXED, ASSOCIATIVE } from 'ant:internal/shell/context';
import { ShellError } from 'ant:internal/shell/errors';
import { errorMessage } from 'ant:internal/shell/io';
import { decodeParameter } from 'ant:internal/shell/escapes';
import { compilePattern, escapeGlob, globExpand, hasGlob, matchPattern, unescapeGlob } from 'ant:internal/shell/pattern';
import {
  AT_INDEX, Literal, STAR_INDEX, Star, assocKeys, dynamicList, get, ifsOf, isset, joinStar, listOf, scalarOf,
  setVar, splitRef
} from 'ant:internal/shell/variables';

function binaryTarget(value) {
  return value instanceof Uint8Array || value instanceof ArrayBuffer || ArrayBuffer.isView(value) ||
    (typeof Blob !== 'undefined' && value instanceof Blob) || (typeof Response !== 'undefined' && value instanceof Response);
}

export function resolveRedirectTarget(ctx, segments) {
  if (segments.length === 2 && segments[0] === 4 && binaryTarget(segments[1])) return segments[1];
  const out = expandFields(ctx, segments, []);
  if (out.length !== 1) {
    errorMessage(ctx, `${expandString(ctx, segments) || '""'}: ambiguous redirect`);
    return null;
  }
  return out[0];
}

function pushText(state, text, quoted, glob) {
  state.cur += text;
  state.pat += quoted ? escapeGlob(text) : text;
  if (glob && !quoted && !state.glob && /[*?[]|[+@!]\(/.test(text)) state.glob = true;
  if (text || quoted) state.started = true;
  state.delim = 0;
}

function endField(state) {
  state.fields.push({ text: state.cur, pat: state.glob ? state.pat : null });
  state.cur = '';
  state.pat = '';
  state.glob = false;
  state.started = false;
}

function splitInto(state, text, ifs) {
  if (ifs === '') {
    pushText(state, text, false, true);
    return;
  }
  let run = '';
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (ifs.includes(ch)) {
      if (run) {
        pushText(state, run, false, true);
        run = '';
      }
      const ws = ch === ' ' || ch === '\t' || ch === '\n';
      if (ws) {
        if (state.started) {
          endField(state);
          state.delim = 1;
        }
      } else {
        if (state.started) endField(state);
        else if (state.delim !== 1) state.fields.push({ text: '', pat: null });
        state.delim = 2;
      }
      continue;
    }
    run += ch;
  }
  if (run) pushText(state, run, false, true);
}

export function expandFields(ctx, segments, out) {
  if (segments.length === 2 && segments[0] === 4) {
    appendInterpolation(out, segments[1]);
    return out;
  }
  const state = { cur: '', pat: '', glob: false, started: false, delim: 0, fields: [] };
  let ifs = null;
  for (let i = 0; i < segments.length; i += 2) {
    const flag = segments[i];
    let value = segments[i + 1];
    if (flag === 0) {
      pushText(state, value, false, true);
      continue;
    }
    if (flag === 1 || flag === 4) {
      pushText(state, typeof value === 'string' ? value : String(value), true, false);
      continue;
    }
    if (flag === 3) {
      if (value instanceof Star) value = joinStar(ctx, value.list);
      if (Array.isArray(value)) {
        for (let j = 0; j < value.length; j++) {
          if (j > 0) endField(state);
          pushText(state, value[j], true, false);
        }
        continue;
      }
      pushText(state, value, true, false);
      continue;
    }
    if (ifs === null) ifs = ifsOf(ctx);
    if (value instanceof Star) value = value.list;
    if (Array.isArray(value)) {
      for (let j = 0; j < value.length; j++) {
        if (j > 0 && state.started) endField(state);
        splitInto(state, value[j], ifs);
      }
      continue;
    }
    splitInto(state, value, ifs);
  }
  if (state.started) endField(state);
  const noglob = ctx.opts.f;
  for (const field of state.fields) {
    if (field.pat === null || noglob || !hasGlob(field.pat, ctx.opts.extglob)) {
      out.push(field.text);
      continue;
    }
    const ignore = isset(ctx, 'GLOBIGNORE', undefined, true) ? get(ctx, 'GLOBIGNORE').split(':').filter(Boolean) : null;
    let matches = globExpand(ctx.cwd, field.pat, { dotglob: ctx.opts.dotglob || !!ignore, nocase: ctx.opts.nocaseglob, extglob: ctx.opts.extglob, globstar: ctx.opts.globstar });
    if (ignore) matches = matches.filter(m => !ignore.some(p => matchPattern(m, p, false, true)) && !/(^|\/)\.\.?$/.test(m));
    if (matches.length) {
      for (const m of matches) out.push(m);
    } else if (ctx.opts.failglob) {
      throw new ShellError(`no match: ${field.text}`);
    } else if (!ctx.opts.nullglob) {
      out.push(unescapeGlob(field.pat));
    }
  }
  return out;
}

export function appendInterpolation(out, value) {
  if (Array.isArray(value)) {
    for (const item of value) out.push(String(item));
  } else out.push(String(value));
}

export function expandString(ctx, segments) {
  if (segments.length === 2) {
    const v = segments[1];
    if (typeof v === 'string') return v;
  }
  let text = '';
  for (let i = 0; i < segments.length; i += 2) {
    let value = segments[i + 1];
    if (value instanceof Star) value = joinStar(ctx, value.list);
    else if (Array.isArray(value)) value = segments[i] === 4 || segments[i] === 1 ? String(value) : value.join(' ');
    else if (typeof value !== 'string') value = String(value);
    text += value;
  }
  return text;
}

export function expandPattern(ctx, segments) {
  let text = '';
  for (let i = 0; i < segments.length; i += 2) {
    const flag = segments[i];
    let value = segments[i + 1];
    if (value instanceof Star) value = joinStar(ctx, value.list);
    else if (Array.isArray(value)) value = flag === 1 || flag === 4 ? String(value) : value.join(' ');
    else if (typeof value !== 'string') value = String(value);
    text += flag === 0 || flag === 2 ? value : escapeGlob(value);
  }
  return text;
}

function escapeRegex(text) {
  return text.replace(/[\\^$.*+?()[\]{}|/]/g, '\\$&');
}

export function expandRegex(ctx, segments) {
  let text = '';
  for (let i = 0; i < segments.length; i += 2) {
    const flag = segments[i];
    let value = segments[i + 1];
    if (value instanceof Star) value = joinStar(ctx, value.list);
    else if (Array.isArray(value)) value = value.join(' ');
    else if (typeof value !== 'string') value = String(value);
    text += flag === 0 || flag === 2 ? value : escapeRegex(value);
  }
  return text;
}

function mapValue(value, fn) {
  if (value instanceof Star) return new Star(value.list.map(fn));
  if (Array.isArray(value)) return value.map(fn);
  return fn(value);
}

function codepoints(text) {
  return /^[\x00-\x7f]*$/.test(text) ? null : Array.from(text);
}

export function byteLocale(ctx) {
  for (const name of ['LC_ALL', 'LC_CTYPE', 'LANG']) {
    const variable = ctx.vars.find(name);
    const value = variable ? scalarOf(variable) : undefined;
    if (value) return !/utf-?8/i.test(value);
  }
  return true;
}

export function units(ctx, text) {
  if (/^[\x00-\x7f]*$/.test(text)) return null;
  if (!byteLocale(ctx)) return Array.from(text);
  return Array.from(toBytes(text), rawByte);
}

function trimOne(text, op, pattern, nocase, extglob) {
  if (!hasGlob(pattern, extglob)) {
    const lit = unescapeGlob(pattern);
    if (op[0] === '#') return text.startsWith(lit) ? text.slice(lit.length) : text;
    return text.endsWith(lit) && lit ? text.slice(0, text.length - lit.length) : text;
  }
  const re = compilePattern(pattern, nocase, extglob);
  const chars = codepoints(text);
  const len = chars ? chars.length : text.length;
  const slice = (a, b) => (chars ? chars.slice(a, b).join('') : text.slice(a, b));
  if (op === '#') {
    for (let i = 0; i <= len; i++) if (re.test(slice(0, i))) return slice(i, len);
  } else if (op === '##') {
    for (let i = len; i >= 0; i--) if (re.test(slice(0, i))) return slice(i, len);
  } else if (op === '%') {
    for (let i = len; i >= 0; i--) if (re.test(slice(i, len))) return slice(0, i);
  } else {
    for (let i = 0; i <= len; i++) if (re.test(slice(i, len))) return slice(0, i);
  }
  return text;
}

export function trimPattern(ctx, value, op, pattern) {
  return mapValue(value, text => trimOne(text, op, pattern, ctx.opts.nocasematch, ctx.opts.extglob));
}

function replaceOne(text, op, pattern, rep, nocase, extglob) {
  if (pattern === '' && op !== '/#' && op !== '/%') return text;
  const chars = codepoints(text);
  const len = chars ? chars.length : text.length;
  const slice = (a, b) => (chars ? chars.slice(a, b).join('') : text.slice(a, b));
  if (!hasGlob(pattern, extglob) && !nocase) {
    const lit = unescapeGlob(pattern);
    if (op === '/#') return text.startsWith(lit) ? rep + text.slice(lit.length) : text;
    if (op === '/%') return text.endsWith(lit) ? text.slice(0, text.length - lit.length) + rep : text;
    if (op === '//') return text.split(lit).join(rep);
    const at = text.indexOf(lit);
    return at === -1 ? text : text.slice(0, at) + rep + text.slice(at + lit.length);
  }
  const re = compilePattern(pattern, nocase, extglob);
  if (op === '/#') {
    for (let i = len; i >= 0; i--) if (re.test(slice(0, i))) return rep + slice(i, len);
    return text;
  }
  if (op === '/%') {
    for (let i = 0; i <= len; i++) if (re.test(slice(i, len))) return slice(0, i) + rep;
    return text;
  }
  let out = '';
  let start = 0;
  let i = 0;
  while (i <= len) {
    let matched = -1;
    for (let j = len; j >= i; j--) {
      if (re.test(slice(i, j))) {
        matched = j;
        break;
      }
    }
    if (matched === -1 || (matched === i && pattern !== '')) {
      if (matched === i) {
        i++;
        continue;
      }
      i++;
      continue;
    }
    out += slice(start, i) + rep;
    start = matched;
    i = matched === i ? i + 1 : matched;
    if (op === '/') break;
  }
  return out + slice(start, len);
}

export function replacePattern(ctx, value, op, pattern, rep) {
  return mapValue(value, text => replaceOne(text, op, pattern, rep, ctx.opts.nocasematch, ctx.opts.extglob));
}

export function changeCase(ctx, value, op, pattern) {
  const ascii = byteLocale(ctx);
  const test = ch => (!ascii || ch.charCodeAt(0) < 128) && (pattern === null || matchPattern(ch, pattern, false, true));
  return mapValue(value, text => {
    const chars = Array.from(text);
    const upper = op[0] === '^';
    const all = op.length === 2;
    for (let i = 0; i < chars.length; i++) {
      if (test(chars[i])) chars[i] = upper ? chars[i].toUpperCase() : chars[i].toLowerCase();
      if (!all) break;
    }
    return chars.join('');
  });
}

export function sliceParameter(ctx, name, idx, offset, length) {
  if (typeof name !== 'string') name = String(name);
  if (idx === undefined) {
    const ref = splitRef(name);
    if (ref) [name, idx] = ref;
  }
  if (name === '@' || name === '*' || idx === AT_INDEX || idx === STAR_INDEX) {
    let list;
    let base = 0;
    if (name === '@' || name === '*') {
      list = [ctx.arg0, ...ctx.positionalArgs];
      if (offset < 0) base = 1;
    } else {
      const variable = ctx.vars.find(name);
      if (variable && variable.kind === INDEXED) {
        const keys = [];
        variable.elements.forEach((x, i) => keys.push(i));
        let startIndex = offset < 0 ? (keys.length ? keys[keys.length - 1] + 1 + offset : 0) : offset;
        const out = [];
        for (const k of keys) if (k >= startIndex) out.push(variable.elements[k]);
        const sliced = length === undefined ? out : length < 0 ? out.slice(0, Math.max(0, out.length + length)) : out.slice(0, length);
        return name === '*' || idx === STAR_INDEX ? new Star(sliced) : sliced;
      }
      list = listOf(variable);
    }
    let start = offset < 0 ? list.length + offset : offset;
    if (start < base) start = offset < 0 ? list.length + 1 : base;
    let end = length === undefined ? list.length : length < 0 ? list.length + length : start + length;
    if (length < 0 && end < start) throw new ShellError(`${length}: substring expression < 0`);
    const sliced = list.slice(start, end);
    return name === '*' || idx === STAR_INDEX ? new Star(sliced) : sliced;
  }
  const value = get(ctx, name, idx);
  const chars = units(ctx, value);
  const len = chars ? chars.length : value.length;
  let start = offset < 0 ? len + offset : offset;
  if (start < 0 || start > len) return '';
  let end = length === undefined ? len : length < 0 ? len + length : start + length;
  if (end < start) {
    if (length < 0) throw new ShellError(`${length}: substring expression < 0`);
    return '';
  }
  return chars ? chars.slice(start, end).join('') : value.slice(start, end);
}

export function parameterLength(ctx, name, idx) {
  if (typeof name !== 'string') name = String(name);
  if (idx === undefined) {
    const ref = splitRef(name);
    if (ref) [name, idx] = ref;
  }
  if (name === '@' || name === '*') return String(ctx.positionalArgs.length);
  if (idx === AT_INDEX || idx === STAR_INDEX) {
    const variable = ctx.vars.find(name);
    if (!variable && dynamicList(ctx, name)) return String(dynamicList(ctx, name).length);
    return String(listOf(variable).length);
  }
  const value = get(ctx, name, idx);
  return String(units(ctx, value)?.length ?? value.length);
}

export function shellQuote(value) {
  if (value === '') return "''";
  if (/[\x00-\x1f\x7f]/.test(value)) {
    let out = "$'";
    for (const ch of value) {
      const code = ch.charCodeAt(0);
      if (ch === "'") out += "\\'";
      else if (ch === '\\') out += '\\\\';
      else if (ch === '\n') out += '\\n';
      else if (ch === '\t') out += '\\t';
      else if (ch === '\r') out += '\\r';
      else if (ch === '\x1b') out += '\\E';
      else if (code < 32 || code === 127) out += '\\' + code.toString(8).padStart(3, '0');
      else out += ch;
    }
    return out + "'";
  }
  return `'${value.replace(/'/g, `'\\''`)}'`;
}

export function attrFlags(variable) {
  if (!variable) return '';
  let flags = '';
  if (variable.kind === INDEXED) flags += 'a';
  if (variable.kind === ASSOCIATIVE) flags += 'A';
  if (variable.integer) flags += 'i';
  if (variable.lowercase) flags += 'l';
  if (variable.nameref) flags += 'n';
  if (variable.readonly) flags += 'r';
  if (variable.uppercase) flags += 'u';
  if (variable.exported) flags += 'x';
  return flags;
}

export function transformParameter(ctx, name, idx, op) {
  const value = get(ctx, name, idx);
  switch (op) {
    case 'Q': return mapValue(value, shellQuote);
    case 'E': return mapValue(value, decodeParameter);
    case 'P': return mapValue(value, text => promptExpand(ctx, text));
    case 'U': return mapValue(value, s => s.toUpperCase());
    case 'L': return mapValue(value, s => s.toLowerCase());
    case 'u': return mapValue(value, s => s.charAt(0).toUpperCase() + s.slice(1));
    case 'a': return attrFlags(ctx.vars.find(typeof name === 'string' ? name : String(name)));
    case 'A': {
      const variable = ctx.vars.find(name);
      if (!variable) return '';
      if (variable.kind === SCALAR) return `${name}=${shellQuote(variable.value ?? '')}`;
      return declareLine(name, variable);
    }
    case 'K': {
      const variable = ctx.vars.find(name);
      if (!variable || variable.kind === SCALAR) return mapValue(value, shellQuote);
      const out = [];
      if (variable.kind === INDEXED) variable.elements.forEach((x, i) => out.push(`${i} ${shellQuote(x)}`));
      else for (const k of assocKeys(variable.elements)) out.push(`${k} ${shellQuote(variable.elements.get(k))}`);
      return out.join(' ');
    }
  }
  return value;
}

function promptExpand(ctx, text) {
  const now = new Date();
  const two = n => String(n).padStart(2, '0');
  const home = isset(ctx, 'HOME', undefined, true) ? get(ctx, 'HOME') : '';
  const cwd = ctx.cwd;
  const short = home && (cwd === home || cwd.startsWith(home + '/')) ? '~' + cwd.slice(home.length) : cwd;
  let user = '';
  try {
    user = os.userInfo().username;
  } catch {}
  let out = '';
  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (ch !== '\\' || i + 1 >= text.length) {
      out += ch;
      continue;
    }
    const n = text[++i];
    switch (n) {
      case 'a': out += '\x07'; break;
      case 'e': out += '\x1b'; break;
      case 'n': out += '\n'; break;
      case 'r': out += '\r'; break;
      case 'h': out += os.hostname().split('.')[0]; break;
      case 'H': out += os.hostname(); break;
      case 'u': out += user; break;
      case 'w': out += short; break;
      case 'W': out += short === '~' ? '~' : short.split('/').pop() || '/'; break;
      case 's': out += 'ant'; break;
      case 'v': out += '5.2'; break;
      case 'V': out += '5.2.0'; break;
      case 'j': out += String(ctx.root.jobs ? ctx.root.jobs.size : 0); break;
      case 't': out += `${two(now.getHours())}:${two(now.getMinutes())}:${two(now.getSeconds())}`; break;
      case 'T': out += `${two(now.getHours() % 12 || 12)}:${two(now.getMinutes())}:${two(now.getSeconds())}`; break;
      case 'A': out += `${two(now.getHours())}:${two(now.getMinutes())}`; break;
      case '@': out += `${two(now.getHours() % 12 || 12)}:${two(now.getMinutes())} ${now.getHours() < 12 ? 'AM' : 'PM'}`; break;
      case 'd': out += now.toDateString().slice(0, 10); break;
      case '$': out += typeof process.geteuid === 'function' && process.geteuid() === 0 ? '#' : '$'; break;
      case '!': case '#': out += '1'; break;
      case '[': case ']': break;
      case '\\': out += '\\'; break;
      default:
        if (n >= '0' && n <= '7') {
          const m = /^[0-7]{1,3}/.exec(text.slice(i));
          out += rawByte(parseInt(m[0], 8));
          i += m[0].length - 1;
        } else out += '\\' + n;
    }
  }
  return out;
}

export function declareLine(name, variable) {
  const flags = attrFlags(variable) || '-';
  const prefix = `declare -${flags.replace(/^-$/, '-')} `;
  if (variable.kind === INDEXED) {
    const items = [];
    variable.elements.forEach((x, i) => items.push(`[${i}]=${dquote(x)}`));
    return `${prefix}${name}=(${items.join(' ')})`;
  }
  if (variable.kind === ASSOCIATIVE) {
    const items = [];
    for (const k of assocKeys(variable.elements)) items.push(`[${shellWordKey(k)}]=${dquote(variable.elements.get(k))}`);
    return `${prefix}${name}=(${items.join(' ')}${items.length ? ' ' : ''})`;
  }
  if (variable.value === undefined) return `${prefix}${name}`;
  return `${prefix}${name}=${dquote(variable.value)}`;
}

function shellWordKey(key) {
  return /^[A-Za-z0-9_.-]+$/.test(key) ? key : dquote(key);
}

function dquote(value) {
  return `"${value.replace(/(["\\$`])/g, '\\$1')}"`;
}

export function resolveIndirectName(ctx, name) {
  const raw = ctx.vars.findRaw(name);
  if (raw && raw.nameref) return new Literal(raw.value ?? '');
  const target = get(ctx, name, undefined);
  if (target === '') {
    if (!isset(ctx, name, undefined, false)) throw new ShellError(`${name}: invalid indirect expansion`);
  }
  if (!/^([A-Za-z_][A-Za-z0-9_]*(\[.*\])?|[0-9]+|[@*#?$!-])$/.test(target)) throw new ShellError(`${target}: invalid variable name`);
  return target;
}

export function parameterNames(ctx, prefix, mode) {
  const list = ctx.vars.names().filter(name => name.startsWith(prefix));
  return mode === '@' ? list : new Star(list);
}

export function arrayKeys(ctx, name, idx) {
  const variable = ctx.vars.find(name);
  let list = [];
  if (variable) {
    if (variable.kind === INDEXED) variable.elements.forEach((x, i) => list.push(String(i)));
    else if (variable.kind === ASSOCIATIVE) list = assocKeys(variable.elements);
    else if (variable.value !== undefined) list = ['0'];
  }
  return idx === STAR_INDEX ? new Star(list) : list;
}

export function assignParameter(ctx, name, idx, value) {
  if (typeof name !== 'string') name = String(name);
  if (!/^[A-Za-z_]/.test(name)) throw new ShellError(`$${name}: cannot assign in this way`);
  setVar(ctx, name, idx === AT_INDEX || idx === STAR_INDEX ? undefined : idx, value);
  return value;
}

export function throwParameterError(ctx, name, message, colon) {
  throw new ShellError(`${name}: ${message || (colon ? 'parameter null or not set' : 'parameter not set')}`, 1, true);
}

export function expandTilde(ctx, user) {
  if (user === '') {
    const home = ctx.vars.find('HOME');
    if (home && scalarOf(home) !== undefined) return scalarOf(home);
    return os.homedir();
  }
  if (user === '+') return get(ctx, 'PWD');
  if (user === '-') return isset(ctx, 'OLDPWD', undefined, false) ? get(ctx, 'OLDPWD') : '~-';
  try {
    const info = os.userInfo();
    if (info.username === user) return info.homedir;
  } catch {}
  return passwdHome(user) ?? '~' + user;
}

function passwdHome(user) {
  if (process.platform === 'win32') return null;
  let entries;
  try {
    entries = fs.readFileSync('/etc/passwd', 'utf8');
  } catch {
    return null;
  }
  for (const line of entries.split('\n')) {
    if (line[0] === '#') continue;
    const fields = line.split(':');
    if (fields[0] === user && fields.length >= 6) return fields[5] || null;
  }
  return null;
}
