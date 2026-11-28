const ESCAPES = { b: '\b', t: '\t', n: '\n', f: '\f', r: '\r', e: '\x1b', '"': '"', '\\': '\\' };
const KEY = /^[A-Za-z0-9_-]+/;

export function parseToml(text, file = 'toml') {
  const src = text.replace(/\r\n/g, '\n');
  const root = {};
  let table = root;
  let pos = 0;

  const fail = message => {
    const line = src.slice(0, pos).split('\n').length;
    throw new Error(`${file}:${line}: ${message}`);
  };

  const skipSpace = () => {
    while (src[pos] === ' ' || src[pos] === '\t') pos++;
  };

  const skipBlank = () => {
    for (;;) {
      skipSpace();
      if (src[pos] === '#') while (pos < src.length && src[pos] !== '\n') pos++;
      if (src[pos] !== '\n') return;
      pos++;
    }
  };

  const key = () => {
    const m = KEY.exec(src.slice(pos, pos + 256));
    if (!m) fail('expected a bare key');
    pos += m[0].length;
    return m[0];
  };

  const escape = () => {
    const c = src[pos++];
    if (c in ESCAPES) return ESCAPES[c];
    const width = { x: 2, u: 4, U: 8 }[c];
    const hex = width && src.slice(pos, pos + width);
    if (!width || !/^[0-9A-Fa-f]+$/.test(hex) || hex.length !== width) fail(`unsupported escape \\${c}`);
    pos += width;
    return String.fromCodePoint(parseInt(hex, 16));
  };

  const basic = () => {
    const multiline = src.startsWith('"""', pos);
    pos += multiline ? 3 : 1;
    if (multiline && src[pos] === '\n') pos++;
    let out = '';
    for (;;) {
      if (pos >= src.length) fail('unterminated string');
      if (multiline && src.startsWith('"""', pos)) {
        pos += 3;
        while (src[pos] === '"') out += src[pos++];
        return out;
      }
      const c = src[pos++];
      if (c === '"' && !multiline) return out;
      if (c === '\n' && !multiline) fail('unterminated string');
      if (c !== '\\') {
        out += c;
        continue;
      }
      if (multiline && /^[ \t]*\n/.test(src.slice(pos))) {
        while (/\s/.test(src[pos] ?? '')) pos++;
        continue;
      }
      out += escape();
    }
  };

  const literal = () => {
    const multiline = src.startsWith("'''", pos);
    const quote = multiline ? "'''" : "'";
    pos += quote.length;
    if (multiline && src[pos] === '\n') pos++;
    const end = src.indexOf(quote, pos);
    if (end < 0 || (!multiline && src.slice(pos, end).includes('\n'))) fail('unterminated string');
    const out = src.slice(pos, end);
    pos = end + quote.length;
    return out;
  };

  const value = () => {
    if (src[pos] === '"') return basic();
    if (src[pos] === "'") return literal();
    const m = /^(true|false|[+-]?\d+)(?=[ \t]*(#|\n|$))/.exec(src.slice(pos, pos + 64));
    if (!m) fail('only strings, integers and booleans are supported');
    pos += m[0].length;
    return m[1] === 'true' ? true : m[1] === 'false' ? false : Number(m[1]);
  };

  const endOfLine = () => {
    skipSpace();
    if (src[pos] === '#') while (pos < src.length && src[pos] !== '\n') pos++;
    if (pos < src.length && src[pos] !== '\n') fail('unexpected text after value');
  };

  for (skipBlank(); pos < src.length; skipBlank()) {
    if (src[pos] === '[') {
      if (src[pos + 1] === '[') fail('arrays of tables are not supported');
      pos++;
      skipSpace();
      const name = key();
      skipSpace();
      if (src[pos++] !== ']') fail('expected ]');
      if (name in root) fail(`duplicate table ${name}`);
      table = root[name] = {};
      endOfLine();
      continue;
    }
    const name = key();
    skipSpace();
    if (src[pos++] !== '=') fail('expected =');
    skipSpace();
    if (name in table) fail(`duplicate key ${name}`);
    table[name] = value();
    endOfLine();
  }
  return root;
}
