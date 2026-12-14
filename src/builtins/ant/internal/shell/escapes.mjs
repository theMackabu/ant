// @ant: compact_on_build
import { rawByte } from 'ant:internal/shell/bytes';

const SIMPLE = {
  __proto__: null,
  a: '\x07', b: '\b', e: '\x1b', E: '\x1b', f: '\f', n: '\n', r: '\r', t: '\t', v: '\v',
  '\\': '\\', '"': '"', "'": "'"
};

const HEX = /^[0-9a-fA-F]{1,2}/;
const SHORT_UNICODE = /^[0-9a-fA-F]{1,4}/;
const LONG_UNICODE = /^[0-9a-fA-F]{1,8}/;
const OCTAL = /^[0-7]{1,3}/;
const ZERO_OCTAL = /^0[0-7]{0,3}/;

const ANSI_C = { control: true, question: true, unicode: true, longUnicode: true, skipInvalid: true };
const PARAMETER = {};
const ECHO = { stop: true, unicode: true, zeroOnly: true, zeroPrefix: true };
const PRINTF = { question: true, unicode: true, longUnicode: true };
const PRINTF_B = { ...PRINTF, stop: true, zeroPrefix: true };

export function decodeAnsiC(text) {
  return decode(text, ANSI_C).text;
}

export function decodeParameter(text) {
  return decode(text, PARAMETER).text;
}

export function decodeEcho(text) {
  return decode(text, ECHO);
}

export function decodeFormat(text) {
  return decode(text, PRINTF).text;
}

export function decodePercentB(text) {
  return decode(text, PRINTF_B);
}

function decode(text, mode) {
  if (!text.includes('\\')) return { text, stop: false };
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
      if (mode.stop) return { text: out, stop: true };
      if (mode.control && i + 1 < text.length) {
        out += String.fromCharCode(text[++i].toUpperCase().charCodeAt(0) ^ 64);
        continue;
      }
    }
    if (code === '?' && mode.question) {
      out += '?';
      continue;
    }
    if (code >= '0' && code <= '7' && (!mode.zeroOnly || code === '0')) {
      const leadingZero = code === '0' && mode.zeroPrefix;
      const digits = (leadingZero ? ZERO_OCTAL : OCTAL).exec(text.slice(i, i + 4))[0];
      out += rawByte(parseInt(digits, 8));
      i += digits.length - 1;
      continue;
    }
    let pattern;
    if (code === 'x') pattern = HEX;
    else if (code === 'u' && mode.unicode) pattern = SHORT_UNICODE;
    else if (code === 'U' && mode.longUnicode) pattern = LONG_UNICODE;
    if (pattern) {
      const match = pattern.exec(text.slice(i + 1, i + 9));
      if (match) {
        const value = parseInt(match[0], 16);
        if (code === 'x') out += rawByte(value);
        else if (!mode.skipInvalid || value <= 0x10ffff) out += String.fromCodePoint(value);
        i += match[0].length;
        continue;
      }
    }
    out += '\\' + code;
  }
  return { text: out, stop: false };
}
