// @ant: compact_on_build
import fs from 'node:fs';
import { isatty } from 'node:tty';
import { argString, define } from 'ant:internal/shell/builtins/shared';
import { decodeBytes } from 'ant:internal/shell/bytes';
import { fillStream } from 'ant:internal/shell/io';
import { isName } from 'ant:internal/shell/parser';
import { get, isset, setArray, setVar } from 'ant:internal/shell/variables';

const encoder = new TextEncoder();

class Reader {
  constructor(entry) {
    this.entry = entry;
    this.eof = !entry || (entry.kind !== 'bytes' && entry.kind !== 'host' && entry.kind !== 'stream');
  }

  byte() {
    const entry = this.entry;
    if (this.eof) return -1;
    if (entry.kind === 'bytes' || entry.kind === 'stream') {
      if (entry.pos >= entry.data.length) {
        this.eof = true;
        return -1;
      }
      return entry.data[entry.pos++];
    }
    const buf = Buffer.alloc(1);
    let n = 0;
    try {
      n = fs.readSync(entry.fd, buf, 0, 1, null);
    } catch {
      n = 0;
    }
    if (n <= 0) {
      this.eof = true;
      return -1;
    }
    return buf[0];
  }

  until(delim, maxChars, raw) {
    const entry = this.entry;
    if (this.eof) return null;
    if ((entry.kind === 'bytes' || entry.kind === 'stream') && maxChars < 0 && delim >= 0) {
      if (entry.pos >= entry.data.length) {
        this.eof = true;
        return null;
      }
      let end = entry.data.indexOf(delim, entry.pos);
      const found = end !== -1;
      if (!found) end = entry.data.length;
      if (!raw && entry.data.subarray(entry.pos, end).indexOf(92) !== -1) return this.slow(delim, maxChars, raw);
      const text = decodeBytes(entry.data.subarray(entry.pos, end));
      entry.pos = found ? end + 1 : end;
      if (!found) this.eof = true;
      return { chars: Array.from(text), escaped: null, found };
    }
    return this.slow(delim, maxChars, raw);
  }

  slow(delim, maxChars, raw) {
    const bytes = [];
    const escaped = new Set();
    let found = false;
    let chars = 0;
    for (;;) {
      if (maxChars >= 0 && chars >= maxChars) break;
      const b = this.byte();
      if (b < 0) break;
      if (b === delim && !(maxChars >= 0 && delim === -2)) {
        found = true;
        break;
      }
      if (!raw && b === 92) {
        const n = this.byte();
        if (n < 0) break;
        if (n === 10) continue;
        escaped.add(bytes.length);
        bytes.push(n);
        chars++;
        continue;
      }
      bytes.push(b);
      if ((b & 0xc0) !== 0x80) chars++;
    }
    if (!found && bytes.length === 0 && this.eof) return null;
    const text = decodeBytes(Uint8Array.from(bytes));
    const list = Array.from(text);
    let esc = null;
    if (escaped.size) {
      esc = new Set();
      let byteIndex = 0;
      list.forEach((ch, index) => {
        if (escaped.has(byteIndex)) esc.add(index);
        byteIndex += encoder.encode(ch).length;
      });
    }
    return { chars: list, escaped: esc, found };
  }
}

function ifsValue(ctx) {
  if (!isset(ctx, 'IFS', undefined, false)) return ' \t\n';
  return get(ctx, 'IFS');
}

function splitRead(chars, escaped, ifs, count) {
  const isWs = ch => ch === ' ' || ch === '\t' || ch === '\n';
  const isIfs = (ch, i) => !(escaped && escaped.has(i)) && ifs.includes(ch);
  const isIfsWs = (ch, i) => isIfs(ch, i) && isWs(ch);
  const fields = [];
  let i = 0;
  const n = chars.length;
  while (i < n && isIfsWs(chars[i], i)) i++;
  while (i < n) {
    if (count > 0 && fields.length === count - 1) {
      let end = n;
      while (end > i && isIfsWs(chars[end - 1], end - 1)) end--;
      fields.push(chars.slice(i, end).join(''));
      return fields;
    }
    let field = '';
    while (i < n && !isIfs(chars[i], i)) field += chars[i++];
    fields.push(field);
    if (i >= n) break;
    let sawNonWs = false;
    while (i < n && isIfs(chars[i], i)) {
      if (!isWs(chars[i])) {
        if (sawNonWs) break;
        sawNonWs = true;
      }
      i++;
      if (sawNonWs && i < n && isIfs(chars[i], i) && !isWs(chars[i])) break;
    }
  }
  return fields;
}

define('read', async (ctx, argv, io) => {
  let prompt = '';
  let raw = false;
  let arrayName = null;
  let delim = 10;
  let count = -1;
  let fd = 0;
  let exact = false;
  let timeout = -1;
  let i = 1;
  for (; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (a === '--') {
      i++;
      break;
    }
    if (!a.startsWith('-') || a === '-') break;
    for (let k = 1; k < a.length; k++) {
      const flag = a[k];
      const value = () => {
        const rest = a.slice(k + 1);
        k = a.length;
        if (rest) return rest;
        return argString(argv[++i] ?? '');
      };
      switch (flag) {
        case 'r': raw = true; break;
        case 's': case 'e': break;
        case 'a': arrayName = value(); break;
        case 'd': {
          const d = value();
          delim = d === '' ? 0 : encoder.encode(d)[0];
          break;
        }
        case 'n': count = Number(value()); break;
        case 'N': count = Number(value()); exact = true; break;
        case 'p': prompt = value(); break;
        case 't': timeout = Number(value()); break;
        case 'u': fd = Number(value()); break;
        case 'i': value(); break;
        default:
          io.error('read', `-${flag}: invalid option`);
          return 2;
      }
    }
  }
  const names = argv.slice(i).map(argString);
  for (const name of names) {
    if (!isName(name)) {
      io.error('read', `\`${name}': not a valid identifier`);
      return 1;
    }
  }
  if (fd < 0 || fd > 255 || !ctx.fds[fd] && fd !== 0) {
    io.error('read', `${fd}: invalid file descriptor: Bad file descriptor`);
    return 1;
  }
  const entry = ctx.fds[fd];
  const options = { exact, delim, count, raw, arrayName, names };
  if (timeout === 0) {
    const ready = entry && ((entry.kind === 'bytes' && entry.pos < entry.data.length) || (entry.kind === 'stream' && (entry.pos < entry.data.length || entry.eof)));
    return ready ? 0 : 1;
  }
  if (prompt && entry?.kind === 'host' && isatty(entry.fd)) {
    io.err(prompt);
    await io.flush();
  }
  if (entry && entry.kind === 'stream' && !entry.eof && !(count < 0 && !exact && delim >= 0 && entry.data.indexOf(delim, entry.pos) !== -1)) {
    const filled = fillStream(ctx, entry, exact ? -1 : delim, count >= 0 ? count * 4 : 0);
    if (timeout > 0 && Number.isFinite(timeout)) {
      let timer;
      const expired = new Promise(resolve => (timer = setTimeout(() => resolve(false), timeout * 1000)));
      return Promise.race([filled.then(() => true), expired]).then(ok => {
        clearTimeout(timer);
        if (!ok) {
          if (names.length) for (const name of names) setVar(ctx, name, undefined, '');
          else if (!arrayName) setVar(ctx, 'REPLY', undefined, '');
          return 142;
        }
        return finishRead(ctx, entry, options);
      });
    }
    return filled.then(() => finishRead(ctx, entry, options));
  }
  return finishRead(ctx, entry, options);
}, { stdin: true });

function finishRead(ctx, entry, { exact, delim, count, raw, arrayName, names }) {
  const reader = new Reader(entry);
  const line = reader.until(exact ? -2 : delim, count, raw);
  if (line === null) {
    if (arrayName) setArray(ctx, arrayName, [], false);
    else if (names.length === 0) setVar(ctx, 'REPLY', undefined, '');
    else for (const name of names) setVar(ctx, name, undefined, '');
    return 1;
  }
  const status = line.found || exact ? 0 : 1;
  const ifs = ifsValue(ctx);
  if (arrayName) {
    const parts = splitRead(line.chars, line.escaped, ifs, 0);
    setArray(ctx, arrayName, parts.map(p => [null, p, 0]), false);
    return status;
  }
  if (names.length === 0) {
    setVar(ctx, 'REPLY', undefined, line.chars.join(''));
    return status;
  }
  const parts = exact ? [line.chars.join('')] : splitRead(line.chars, line.escaped, ifs, names.length);
  names.forEach((name, index) => setVar(ctx, name, undefined, parts[index] ?? ''));
  return status;
}

define('mapfile readarray', (ctx, argv, io) => {
  let strip = false;
  let delim = 10;
  let limit = 0;
  let origin = 0;
  let skip = 0;
  let fd = 0;
  let i = 1;
  for (; i < argv.length; i++) {
    const a = argString(argv[i]);
    if (!a.startsWith('-') || a === '-') break;
    if (a === '--') {
      i++;
      break;
    }
    const flag = a[1];
    if (flag === 't') {
      strip = true;
      continue;
    }
    if (flag === 'C' || flag === 'c') {
      if (a.length === 2) i++;
      continue;
    }
    const value = a.length > 2 ? a.slice(2) : argString(argv[++i] ?? '');
    switch (flag) {
      case 'd': delim = value === '' ? 0 : encoder.encode(value)[0]; break;
      case 'n': limit = Number(value); break;
      case 'O': origin = Number(value); break;
      case 's': skip = Number(value); break;
      case 'u': fd = Number(value); break;
      default:
        io.error(argString(argv[0]), `-${flag}: invalid option`);
        return 2;
    }
  }
  const name = argv[i] !== undefined ? argString(argv[i]) : 'MAPFILE';
  const entry = ctx.fds[fd];
  if (entry && entry.kind === 'stream' && !entry.eof) {
    return fillStream(ctx, entry, -1, 0).then(() => finishMapfile(ctx, entry, { name, strip, delim, limit, origin, skip }));
  }
  return finishMapfile(ctx, entry, { name, strip, delim, limit, origin, skip });
}, { stdin: true });

function finishMapfile(ctx, entry, { name, strip, delim, limit, origin, skip }) {
  const reader = new Reader(entry);
  const items = [];
  let index = origin;
  let read = 0;
  for (;;) {
    if (limit && items.length >= limit) break;
    const line = reader.until(delim, -1, true);
    if (line === null) break;
    read++;
    if (read <= skip) continue;
    let text = line.chars.join('');
    if (!strip && line.found) text += String.fromCharCode(delim);
    items.push([String(index++), text, 0]);
  }
  const variable = ctx.vars.writable(name);
  if (origin === 0) {
    variable.setIndexed([]);
  }
  setArray(ctx, name, items, true);
  return 0;
}
