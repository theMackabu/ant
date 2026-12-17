import fs from 'node:fs';
import path from 'node:path';

const CP_COUNT = 0x110000;
const FLAG_CANON = 1, FLAG_COMPAT = 2, FLAG_COMP_FIRST = 4, FLAG_COMP_SECOND = 8;
const FLAG_NFC_UNSTABLE = 16, FLAG_NFD_UNSTABLE = 32, FLAG_NFKC_UNSTABLE = 64, FLAG_NFKD_UNSTABLE = 128;
const UNSTABLE = [FLAG_NFC_UNSTABLE, FLAG_NFD_UNSTABLE, FLAG_NFKC_UNSTABLE, FLAG_NFKD_UNSTABLE];
const FORMS = [[true, false], [false, false], [true, true], [false, true]];
const SBASE = 0xAC00, LBASE = 0x1100, VBASE = 0x1161, TBASE = 0x11A7;
const LCOUNT = 19, VCOUNT = 21, TCOUNT = 28;
const NCOUNT = VCOUNT * TCOUNT;
const SCOUNT = LCOUNT * NCOUNT;
const NONE = 0xFFFF;

function cArray(text, name) {
  const m = new RegExp(`\\b${name}\\[\\] = \\{(.*?)\\};`, 's').exec(text);
  if (!m) throw new Error(`unicode_tables.mjs: ${name} not found`);
  return m[1];
}

function number(raw, enums) {
  const token = raw.trim();
  if (token === 'true' || token === 'false') return Number(token === 'true');
  if (token === 'UINT16_MAX') return NONE;
  if (enums.has(token)) return enums.get(token);
  const negative = token.startsWith('-');
  const value = Number(negative ? token.slice(1) : token);
  if (token === '' || token === '-' || !Number.isInteger(value)) throw new Error(`unicode_tables.mjs: bad number ${raw}`);
  return negative ? -value : value;
}

function sameSequence(a, b) {
  return a.length === b.length && a.every((v, i) => v === b[i]);
}

class Utf8proc {
  constructor(root) {
    const header = fs.readFileSync(path.join(root, 'utf8proc.h'), 'utf8');
    const data = fs.readFileSync(path.join(root, 'utf8proc_data.c'), 'utf8');
    const source = fs.readFileSync(path.join(root, 'utf8proc.c'), 'utf8');
    this.version = /utf8proc_unicode_version\(void\)\s*\{\s*return "([^"]+)"/.exec(source)[1];
    const enums = new Map();
    for (const m of header.matchAll(/\b(UTF8PROC_[A-Z0-9_]+)\s*=\s*(0x[0-9A-Fa-f]+|\d+)/g)) enums.set(m[1], Number(m[2]));
    const ints = name => cArray(data, name).split(',').filter(t => t.trim()).map(t => number(t, enums));
    this.sequences = ints('utf8proc_sequences');
    this.stage1 = ints('utf8proc_stage1table');
    this.stage2 = ints('utf8proc_stage2table');
    this.second = ints('utf8proc_combinations_second');
    this.combined = ints('utf8proc_combinations_combined');
    this.props = [];
    for (const row of cArray(data, 'utf8proc_properties').matchAll(/\{([^{}]*)\}/g)) {
      const f = row[1].split(',').map(t => number(t, enums));
      this.props.push({
        category: f[0], ccc: f[1], decompType: f[3], decomp: f[4], upper: f[6], lower: f[7],
        combIndex: f[9], combLength: f[10], combSecond: f[11], width: f[16],
      });
    }
  }

  prop(cp) {
    if (cp < 0 || cp >= CP_COUNT) return this.props[0];
    return this.props[this.stage2[this.stage1[cp >> 8] + (cp & 0xFF)]];
  }

  entry(i) {
    const cp = this.sequences[i];
    if ((cp & 0xF800) === 0xD800) {
      return [(((cp & 0x3FF) << 10) | (this.sequences[i + 1] & 0x3FF)) + 0x10000, i + 2];
    }
    return [cp, i + 1];
  }

  mapped(cp, key) {
    const index = this.prop(cp)[key];
    return index === NONE ? cp : this.entry(index)[0];
  }

  decompose(cp, compat, out = []) {
    if (cp >= SBASE && cp < SBASE + SCOUNT) {
      const s = cp - SBASE;
      out.push(LBASE + Math.floor(s / NCOUNT), VBASE + Math.floor((s % NCOUNT) / TCOUNT));
      if (s % TCOUNT) out.push(TBASE + (s % TCOUNT));
      return out;
    }
    const p = this.prop(cp);
    if (p.decomp === NONE || (p.decompType && !compat)) {
      out.push(cp);
      return out;
    }
    let i = p.decomp & 0x3FFF;
    let length = p.decomp >> 14;
    if (length >= 3) length = this.sequences[i++];
    for (let n = 0; n <= length; n++) {
      const [c, next] = this.entry(i);
      i = next;
      this.decompose(c, compat, out);
    }
    return out;
  }

  normalize(cp, compose, compat) {
    const buf = this.decompose(cp, compat);
    let pos = 0;
    while (pos < buf.length - 1) {
      const a = this.prop(buf[pos]).ccc;
      const b = this.prop(buf[pos + 1]).ccc;
      if (a > b && b > 0) {
        [buf[pos], buf[pos + 1]] = [buf[pos + 1], buf[pos]];
        pos = pos > 0 ? pos - 1 : pos + 1;
      } else {
        pos++;
      }
    }
    if (!compose) return buf;
    const out = [];
    let starter = -1;
    let maxCcc = -1;
    for (const cur of buf) {
      const p = this.prop(cur);
      if (starter >= 0 && p.ccc > maxCcc) {
        const l = out[starter] - LBASE, v = cur - VBASE;
        if (l >= 0 && l < LCOUNT && v >= 0 && v < VCOUNT) {
          out[starter] = SBASE + (l * VCOUNT + v) * TCOUNT;
          continue;
        }
        const s = out[starter] - SBASE, t = cur - TBASE;
        if (s >= 0 && s < SCOUNT && s % TCOUNT === 0 && t > 0 && t < TCOUNT) {
          out[starter] += t;
          continue;
        }
        const sp = this.prop(out[starter]);
        if (sp.combIndex < 0x3FF && p.combSecond) {
          let hit = -1;
          for (let k = sp.combIndex; k < sp.combIndex + sp.combLength && hit < 0; k++) {
            if (this.second[k] === cur) hit = k;
          }
          if (hit >= 0) {
            out[starter] = this.combined[hit];
            continue;
          }
        }
      }
      out.push(cur);
      if (p.ccc) {
        maxCcc = Math.max(maxCcc, p.ccc);
      } else {
        starter = out.length - 1;
        maxCcc = -1;
      }
    }
    return out;
  }
}

function dedupe(values, size) {
  const index = new Map();
  const unique = [];
  const ids = [];
  for (let start = 0; start < values.length; start += size) {
    const block = values.slice(start, start + size);
    const key = block.join(',');
    let id = index.get(key);
    if (id === undefined) {
      id = unique.length;
      index.set(key, id);
      unique.push(block);
    }
    ids.push(id);
  }
  return [unique, ids];
}

function emit(out, ctype, name, values) {
  out.push(`static const ${ctype} ${name}[${values.length}] = {`);
  values.forEach((v, i) => out.push((i % 12 === 0 ? '\n  ' : ' ') + `0x${v.toString(16)},`));
  out.push('\n};\n\n');
}

function utf16(cps) {
  const out = [];
  for (let c of cps) {
    if (c >= 0x10000) {
      c -= 0x10000;
      out.push(0xD800 + (c >> 10), 0xDC00 + (c & 0x3FF));
    } else {
      out.push(c);
    }
  }
  return out;
}

function width(count) {
  return count < 256 ? 1 : 2;
}

function ctype(count) {
  return count < 256 ? 'uint8_t' : 'uint16_t';
}

function members(text, prop) {
  const set = new Uint8Array(CP_COUNT);
  for (const line of text.split(/\r?\n/)) {
    const m = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*(\w+)/.exec(line);
    if (m && m[3] === prop) set.fill(1, parseInt(m[1], 16), parseInt(m[2] ?? m[1], 16) + 1);
  }
  return set;
}

function main(root, derived, dest) {
  const u = new Utf8proc(root);
  const core = fs.readFileSync(derived, 'utf8');
  const idStart = members(core, 'ID_Start');
  const idContinue = members(core, 'ID_Continue');
  const records = [];
  const recordIds = new Map();
  const cpRecord = [];
  const canon = [];
  const compat = [];

  for (let cp = 0; cp < CP_COUNT; cp++) {
    const p = u.prop(cp);
    let flags = (p.combIndex < 0x3FF ? FLAG_COMP_FIRST : 0) | (p.combSecond ? FLAG_COMP_SECOND : 0);
    const surrogate = cp >= 0xD800 && cp <= 0xDFFF;
    if (!surrogate && !(cp >= SBASE && cp < SBASE + SCOUNT)) {
      const full = u.decompose(cp, false);
      if (!sameSequence(full, [cp])) {
        canon.push([cp, full]);
        flags |= FLAG_CANON;
      }
      const kfull = u.decompose(cp, true);
      if (!sameSequence(kfull, flags & FLAG_CANON ? full : [cp])) {
        compat.push([cp, kfull]);
        flags |= FLAG_COMPAT;
      }
    }
    if (!surrogate) {
      const jamoVT = (cp >= VBASE && cp < VBASE + VCOUNT) || (cp > TBASE && cp < TBASE + TCOUNT);
      FORMS.forEach(([compose, k], f) => {
        const changes = !sameSequence(u.normalize(cp, compose, k), [cp]);
        const composes = compose && (p.combSecond || jamoVT);
        if (changes || composes || p.ccc) flags |= UNSTABLE[f];
      });
    }
    const record = [u.mapped(cp, 'upper') - cp, u.mapped(cp, 'lower') - cp, p.category, idStart[cp], idContinue[cp], p.width, p.ccc, flags];
    const key = record.join(',');
    let id = recordIds.get(key);
    if (id === undefined) {
      id = records.length;
      recordIds.set(key, id);
      records.push(record);
    }
    cpRecord.push(id);
  }

  let best = null;
  for (let a = 3; a < 9; a++) {
    const [leaves, mid] = dedupe(cpRecord, 1 << a);
    const leafBytes = leaves.length * (1 << a) * width(records.length);
    for (let m = 3; m < 11; m++) {
      if (a + m > 20) break;
      const [mids, top] = dedupe(mid, 1 << m);
      const size = leafBytes + mids.length * (1 << m) * width(leaves.length) + top.length * width(mids.length);
      if (best === null || size < best.size) best = { size, a, m };
    }
  }
  const [leaves, mid] = dedupe(cpRecord, 1 << best.a);
  const [mids, top] = dedupe(mid, 1 << best.m);

  const pool = [];
  const canonOff = [];
  const compatOff = [];
  for (const [, seq] of canon) {
    canonOff.push(pool.length);
    pool.push(...utf16(seq));
  }
  canonOff.push(pool.length);
  for (const [, seq] of compat) {
    compatOff.push(pool.length);
    pool.push(...utf16(seq));
  }
  compatOff.push(pool.length);

  const firsts = [];
  for (let cp = 0; cp < CP_COUNT; cp++) if (u.prop(cp).combIndex < 0x3FF) firsts.push(cp);
  const secondSet = new Set();
  for (const cp of firsts) {
    const p = u.prop(cp);
    for (let k = 0; k < p.combLength; k++) secondSet.add(u.second[p.combIndex + k]);
  }
  const seconds = [...secondSet].sort((a, b) => a - b);
  const secondIndex = new Map(seconds.map((v, i) => [v, i]));
  const pairs = [];
  for (const cp of firsts) {
    const p = u.prop(cp);
    for (let k = 0; k < p.combLength; k++) {
      pairs.push([(cp << 8) | secondIndex.get(u.second[p.combIndex + k]), u.combined[p.combIndex + k]]);
    }
  }
  pairs.sort((a, b) => a[0] - b[0] || a[1] - b[1]);

  const out = ['#ifndef ANT_UNICODE_DATA_H\n#define ANT_UNICODE_DATA_H\n\n', '#include <stdint.h>\n\n'];
  out.push(`#define UNICODE_DATA_VERSION "${u.version}"\n`);
  out.push(`#define UNICODE_LEAF_SHIFT ${best.a}\n#define UNICODE_MID_SHIFT ${best.m}\n`);
  out.push(`#define UNICODE_FLAG_CANON ${FLAG_CANON}\n#define UNICODE_FLAG_COMPAT ${FLAG_COMPAT}\n`);
  out.push(`#define UNICODE_FLAG_COMP_FIRST ${FLAG_COMP_FIRST}\n#define UNICODE_FLAG_COMP_SECOND ${FLAG_COMP_SECOND}\n`);
  out.push(`#define UNICODE_FLAG_NFC_UNSTABLE ${FLAG_NFC_UNSTABLE}\n#define UNICODE_FLAG_NFD_UNSTABLE ${FLAG_NFD_UNSTABLE}\n`);
  out.push(`#define UNICODE_FLAG_NFKC_UNSTABLE ${FLAG_NFKC_UNSTABLE}\n#define UNICODE_FLAG_NFKD_UNSTABLE ${FLAG_NFKD_UNSTABLE}\n\n`);
  out.push('typedef struct {\n  int32_t upper;\n  int32_t lower;\n  uint8_t category : 6;\n  uint8_t id_start : 1;\n  uint8_t id_continue : 1;\n  uint8_t width;\n  uint8_t ccc;\n  uint8_t flags;\n} unicode_record_t;\n\n');
  out.push(`static const unicode_record_t unicode_records[${records.length}] = {`);
  for (const r of records) out.push(`\n  { ${r.join(', ')} },`);
  out.push('\n};\n\n');
  emit(out, ctype(mids.length), 'unicode_top', top);
  emit(out, ctype(leaves.length), 'unicode_mid', mids.flat());
  emit(out, ctype(records.length), 'unicode_leaf', leaves.flat());
  emit(out, 'uint32_t', 'unicode_canon_cp', canon.map(([cp]) => cp));
  emit(out, 'uint16_t', 'unicode_canon_off', canonOff);
  emit(out, 'uint32_t', 'unicode_compat_cp', compat.map(([cp]) => cp));
  emit(out, 'uint16_t', 'unicode_compat_off', compatOff);
  emit(out, 'uint16_t', 'unicode_decomp_pool', pool);
  emit(out, 'uint32_t', 'unicode_comp_second', seconds);
  emit(out, 'uint32_t', 'unicode_comp_key', pairs.map(([k]) => k));
  emit(out, 'uint32_t', 'unicode_comp_value', pairs.map(([, v]) => v));
  out.push('#endif\n');
  fs.writeFileSync(dest, out.join(''));
}

main(process.argv[2], process.argv[3], process.argv[4]);
