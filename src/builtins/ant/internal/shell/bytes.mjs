// @ant: compact_on_build
const encoder = new TextEncoder();
export const EMPTY = new Uint8Array(0);

const strictDecoder = new TextDecoder('utf-8', { fatal: true });
function hasRawByte(s) {
  for (let i = 0; i < s.length; i++) {
    const code = s.charCodeAt(i);
    if (code >= 0xdc80 && code <= 0xdcff) return true;
  }
  return false;
}

export function rawByte(b) {
  b &= 255;
  return String.fromCharCode(b < 0x80 ? b : 0xdc00 + b);
}

export function encodeOut(s) {
  if (typeof s !== 'string' || !hasRawByte(s)) return s;
  const out = [];
  for (let i = 0; i < s.length; i++) {
    let cp = s.charCodeAt(i);
    if (cp >= 0xdc80 && cp <= 0xdcff) {
      out.push(cp - 0xdc00);
      continue;
    }
    if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < s.length) {
      const lo = s.charCodeAt(i + 1);
      if (lo >= 0xdc00 && lo <= 0xdfff) {
        cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        i++;
      }
    }
    if (cp < 0x80) out.push(cp);
    else if (cp < 0x800) out.push(0xc0 | (cp >> 6), 0x80 | (cp & 63));
    else if (cp < 0x10000) out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63));
    else out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 63), 0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63));
  }
  return Uint8Array.from(out);
}

export function toBytes(s) {
  const encoded = encodeOut(s);
  return typeof encoded === 'string' ? encoder.encode(encoded) : encoded;
}

export function decodeBytes(bytes) {
  if (!bytes.length) return '';
  try {
    return strictDecoder.decode(bytes);
  } catch {}
  let out = '';
  let i = 0;
  const n = bytes.length;
  while (i < n) {
    const b = bytes[i];
    let need = 0;
    let cp = 0;
    if (b < 0x80) {
      out += String.fromCharCode(b);
      i++;
      continue;
    } else if (b >= 0xc2 && b <= 0xdf) {
      need = 1;
      cp = b & 31;
    } else if (b >= 0xe0 && b <= 0xef) {
      need = 2;
      cp = b & 15;
    } else if (b >= 0xf0 && b <= 0xf4) {
      need = 3;
      cp = b & 7;
    } else {
      out += String.fromCharCode(0xdc00 + b);
      i++;
      continue;
    }
    let ok = i + need < n;
    for (let k = 1; ok && k <= need; k++) {
      const next = bytes[i + k];
      if ((next & 0xc0) !== 0x80) ok = false;
      else cp = (cp << 6) | (next & 63);
    }
    if (ok && ((need === 2 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (need === 3 && (cp < 0x10000 || cp > 0x10ffff)))) ok = false;
    if (!ok) {
      out += String.fromCharCode(0xdc00 + b);
      i++;
      continue;
    }
    out += String.fromCodePoint(cp);
    i += need + 1;
  }
  return out;
}

function asBuffer(bytes) {
  if (Buffer.isBuffer(bytes)) return bytes;
  return Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength);
}

export class Sink {
  constructor() {
    this.chunks = [];
    this.size = 0;
  }

  push(data) {
    if (typeof data === 'string') {
      if (!data) return;
      data = toBytes(data);
    }
    if (!data.length) return;
    this.chunks.push(data);
    this.size += data.length;
    if (this.mirror) this.mirror.write(data);
  }

  bytes() {
    if (this.chunks.length === 0) return Buffer.alloc(0);
    if (this.chunks.length === 1) return asBuffer(this.chunks[0]);
    const out = Buffer.alloc(this.size);
    let offset = 0;
    for (const chunk of this.chunks) {
      out.set(chunk, offset);
      offset += chunk.length;
    }
    this.chunks = [out];
    return out;
  }

  text() {
    return this.size ? decodeBytes(this.bytes()) : '';
  }
}
