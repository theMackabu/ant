// @ant: compact_on_build
import { rawByte } from 'ant:internal/shell/bytes';

const SIMPLE = {
  a: '\x07', b: '\b', e: '\x1b', E: '\x1b', f: '\f', n: '\n', r: '\r', t: '\t', v: '\v',
  '\\': '\\', '"': '"', "'": "'"
};

const HEX = /^[0-9a-fA-F]{1,2}/;
const SHORT_UNICODE = /^[0-9a-fA-F]{1,4}/;
const LONG_UNICODE = /^[0-9a-fA-F]{1,8}/;
const OCTAL = /^[0-7]{1,3}/;
const ZERO_OCTAL = /^0[0-7]{0,3}/;

// $'...', parameter expansion, echo -e, printf formats and printf %b each
// recognize a different subset of escapes. Only echo and %b can stop output.
export function decodeEscapes(text, mode) {
  let out = '';
  for (let i = 0; i < text.length; i++) {
    if (text[i] !== '\\' || i + 1 === text.length) {
      out += text[i];
      continue;
    }
    const code = text[++i];
    if (SIMPLE[code] !== undefined) {
      out += SIMPLE[code];
      continue;
    }
    if (code === 'c') {
      if (mode === 'echo' || mode === '%b') return { text: out, stop: true };
      if (mode === 'ansi' && i + 1 < text.length) {
        out += String.fromCharCode(text[++i].toUpperCase().charCodeAt(0) ^ 64);
        continue;
      }
    }
    if (code === '?' && mode !== 'echo' && mode !== 'parameter') {
      out += '?';
      continue;
    }
    if (code >= '0' && code <= '7' && (mode !== 'echo' || code === '0')) {
      const leadingZero = code === '0' && (mode === 'echo' || mode === '%b');
      const digits = (leadingZero ? ZERO_OCTAL : OCTAL).exec(text.slice(i))[0];
      out += rawByte(parseInt(digits, 8));
      i += digits.length - 1;
      continue;
    }
    let pattern;
    if (code === 'x') pattern = HEX;
    else if (code === 'u' && mode !== 'parameter') pattern = SHORT_UNICODE;
    else if (code === 'U' && mode !== 'parameter' && mode !== 'echo') pattern = LONG_UNICODE;
    if (pattern) {
      const match = pattern.exec(text.slice(i + 1));
      if (match) {
        const value = parseInt(match[0], 16);
        if (code === 'x') out += rawByte(value);
        else if (mode !== 'ansi' || value <= 0x10ffff) out += String.fromCodePoint(value);
        i += match[0].length;
        continue;
      }
    }
    out += '\\' + code;
  }
  return { text: out, stop: false };
}
