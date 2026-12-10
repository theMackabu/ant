import { fail } from './util.mjs';

export function shellQuote(value) {
  if (value === '') return "''";
  if (/^[A-Za-z0-9_@%+=:,./-]+$/.test(value)) return value;
  return "'" + value.replaceAll("'", `'"'"'`) + "'";
}

export function shellSplit(text) {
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
