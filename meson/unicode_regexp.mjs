import fs from 'node:fs';
import path from 'node:path';

const MAX = 0x10FFFF;

const BINARY = [
  ['ASCII'], ['ASCII_Hex_Digit', 'AHex'], ['Alphabetic', 'Alpha'], ['Any'], ['Assigned'],
  ['Bidi_Control', 'Bidi_C'], ['Bidi_Mirrored', 'Bidi_M'], ['Case_Ignorable', 'CI'], ['Cased'],
  ['Changes_When_Casefolded', 'CWCF'], ['Changes_When_Casemapped', 'CWCM'], ['Changes_When_Lowercased', 'CWL'],
  ['Changes_When_NFKC_Casefolded', 'CWKCF'], ['Changes_When_Titlecased', 'CWT'], ['Changes_When_Uppercased', 'CWU'],
  ['Dash'], ['Default_Ignorable_Code_Point', 'DI'], ['Deprecated', 'Dep'], ['Diacritic', 'Dia'], ['Emoji'],
  ['Emoji_Component', 'EComp'], ['Emoji_Modifier', 'EMod'], ['Emoji_Modifier_Base', 'EBase'],
  ['Emoji_Presentation', 'EPres'], ['Extended_Pictographic', 'ExtPict'], ['Extender', 'Ext'],
  ['Grapheme_Base', 'Gr_Base'], ['Grapheme_Extend', 'Gr_Ext'], ['Hex_Digit', 'Hex'],
  ['IDS_Binary_Operator', 'IDSB'], ['IDS_Trinary_Operator', 'IDST'], ['ID_Continue', 'IDC'], ['ID_Start', 'IDS'],
  ['Ideographic', 'Ideo'], ['Join_Control', 'Join_C'], ['Logical_Order_Exception', 'LOE'], ['Lowercase', 'Lower'],
  ['Math'], ['Noncharacter_Code_Point', 'NChar'], ['Pattern_Syntax', 'Pat_Syn'], ['Pattern_White_Space', 'Pat_WS'],
  ['Quotation_Mark', 'QMark'], ['Radical'], ['Regional_Indicator', 'RI'], ['Sentence_Terminal', 'STerm'],
  ['Soft_Dotted', 'SD'], ['Terminal_Punctuation', 'Term'], ['Unified_Ideograph', 'UIdeo'], ['Uppercase', 'Upper'],
  ['Variation_Selector', 'VS'], ['White_Space', 'space'], ['XID_Continue', 'XIDC'], ['XID_Start', 'XIDS'],
];

const STRINGS = [
  'Basic_Emoji', 'Emoji_Keycap_Sequence', 'RGI_Emoji_Modifier_Sequence', 'RGI_Emoji_Flag_Sequence',
  'RGI_Emoji_Tag_Sequence', 'RGI_Emoji_ZWJ_Sequence',
];

const [root, out] = process.argv.slice(2);
const read = name => fs.readFileSync(path.join(root, name), 'utf8');

function rows(text) {
  const found = [];
  for (const raw of text.split(/\r?\n/)) {
    const line = raw.split('#')[0].trim();
    if (line) found.push(line.split(';').map(field => field.trim()));
  }
  return found;
}

function span(field) {
  const [first, last] = field.split('..');
  return [parseInt(first, 16), parseInt(last ?? first, 16)];
}

function merge(ranges) {
  const sorted = [...ranges].sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  const merged = [];
  for (const [lo, hi] of sorted) {
    const last = merged.at(-1);
    if (last && last[1] + 1 >= lo) last[1] = Math.max(last[1], hi);
    else merged.push([lo, hi]);
  }
  return merged;
}

function invert(ranges) {
  const result = [];
  let next = 0;
  for (const [lo, hi] of merge(ranges)) {
    if (lo > next) result.push([next, lo - 1]);
    next = hi + 1;
  }
  if (next <= MAX) result.push([next, MAX]);
  return result;
}

function collect(text, into = new Map()) {
  for (const [field, name] of rows(text)) {
    if (!name || !/^[0-9A-F]{4,6}(\.\.[0-9A-F]{4,6})?$/.test(field)) continue;
    if (!into.has(name)) into.set(name, []);
    into.get(name).push(span(field));
  }
  return into;
}

const bytes = [];
function varint(value) {
  while (value >= 0x80) {
    bytes.push((value & 0x7F) | 0x80);
    value = Math.floor(value / 128);
  }
  bytes.push(value);
}

const stored = new Map();
function store(ranges) {
  const merged = merge(ranges);
  const key = merged.map(r => r.join('-')).join(',');
  if (stored.has(key)) return stored.get(key);
  const offset = bytes.length;
  let previous = 0;
  for (const [lo, hi] of merged) {
    varint(lo - previous);
    varint(hi - lo);
    previous = hi + 1;
  }
  const entry = [offset, merged.length];
  stored.set(key, entry);
  return entry;
}

const BASE_SHIFT = 30;
const BASE_ID_START = 1, BASE_ID_CONTINUE = 2, BASE_CATEGORIES = 3;
const CATEGORY_ORDER = [
  'Cn', 'Lu', 'Ll', 'Lt', 'Lm', 'Lo', 'Mn', 'Mc', 'Me', 'Nd', 'Nl', 'No', 'Pc', 'Pd', 'Ps',
  'Pe', 'Pi', 'Pf', 'Po', 'Sm', 'Sc', 'Sk', 'So', 'Zs', 'Zl', 'Zp', 'Cc', 'Cf', 'Cs', 'Co',
];
const based = (base, offset, count = 0) => [offset, base * 2 ** BASE_SHIFT + count];
const keyOf = ranges => merge(ranges).map(r => r.join('-')).join(',');
function ofCategories(parts) {
  let mask = 0;
  for (const part of parts) {
    const bit = CATEGORY_ORDER.indexOf(part);
    if (bit < 0) throw new Error(`unicode_regexp.mjs: unknown general category ${part}`);
    mask += 2 ** bit;
  }
  return based(BASE_CATEGORIES, mask);
}

const values = rows(read('PropertyValueAliases.txt'));
const valueComments = new Map();
for (const raw of read('PropertyValueAliases.txt').split(/\r?\n/)) {
  const m = /^gc\s*;\s*(\w+)\s*;[^#]*#\s*(.+)$/.exec(raw);
  if (m) valueComments.set(m[1], m[2].split('|').map(part => part.trim()));
}

const categoryRanges = collect(read('extracted/DerivedGeneralCategory.txt'));
const categories = [];
for (const [kind, short, ...names] of values) {
  if (kind !== 'gc') continue;
  const parts = valueComments.get(short) ?? [short];
  const entry = ofCategories(parts);
  for (const name of new Set([short, ...names])) categories.push([name, entry]);
}

const scriptRanges = collect(read('Scripts.txt'));
const shortScripts = new Map();
const scriptNames = [];
for (const [kind, short, long, ...extra] of values) {
  if (kind !== 'sc') continue;
  shortScripts.set(short, long);
  scriptNames.push([long, new Set([short, long, ...extra])]);
}

const extended = new Map();
const listed = [];
for (const [field, list] of rows(read('ScriptExtensions.txt'))) {
  const range = span(field);
  listed.push(range);
  for (const short of list.split(/\s+/)) {
    const long = shortScripts.get(short);
    if (!extended.has(long)) extended.set(long, []);
    extended.get(long).push(range);
  }
}
const unlisted = invert(listed);
function clip(ranges, within) {
  const result = [];
  for (const [lo, hi] of merge(ranges)) {
    for (const [from, to] of within) {
      const low = Math.max(lo, from), high = Math.min(hi, to);
      if (low <= high) result.push([low, high]);
    }
  }
  return result;
}

const scripts = [];
const extensions = [];
for (const [long, names] of scriptNames) {
  if (long !== 'Unknown' && !scriptRanges.has(long)) continue;
  const own = long === 'Unknown' ? invert([...scriptRanges.values()].flat()) : scriptRanges.get(long);
  const unknown = ['Cn', 'Co', 'Cs'];
  const reach = [...clip(own, unlisted), ...(extended.get(long) ?? [])];
  const unassigned = long === 'Unknown' ? keyOf(unknown.flatMap(part => categoryRanges.get(part))) : null;
  const plain = keyOf(own) === unassigned ? ofCategories(unknown) : store(own);
  const wide = keyOf(reach) === unassigned ? ofCategories(unknown) : store(reach);
  for (const name of names) {
    scripts.push([name, plain]);
    extensions.push([name, wide]);
  }
}

const sources = new Map();
for (const file of ['PropList.txt', 'DerivedCoreProperties.txt', 'emoji/emoji-data.txt', 'DerivedNormalizationProps.txt', 'extracted/DerivedBinaryProperties.txt'])
  collect(read(file), sources);

const binary = [];
for (const [long, short] of BINARY) {
  let ranges = sources.get(long) ?? sources.get(short);
  if (long === 'Any') ranges = [[0, MAX]];
  if (long === 'ASCII') ranges = [[0, 0x7F]];
  if (!ranges && long !== 'Assigned') throw new Error(`unicode_regexp.mjs: no data for ${long}`);
  const within = { XID_Start: ['ID_Start', BASE_ID_START], XID_Continue: ['ID_Continue', BASE_ID_CONTINUE] }[long];
  let entry;
  if (long === 'Assigned') entry = ofCategories(CATEGORY_ORDER.slice(1));
  else if (long === 'ID_Start') entry = based(BASE_ID_START, 0);
  else if (long === 'ID_Continue') entry = based(BASE_ID_CONTINUE, 0);
  else if (within) {
    const whole = sources.get(within[0]);
    const outside = invert(whole);
    if (clip(ranges, outside).length) throw new Error(`unicode_regexp.mjs: ${long} is not within ${within[0]}`);
    const [offset, count] = store(clip(whole, invert(ranges)));
    entry = based(within[1], offset, count);
  } else entry = store(ranges);
  binary.push([long, entry]);
  if (short) binary.push([short, entry]);
  if (long === 'White_Space') binary.push(['WSpace', entry]);
}

const sequences = new Map(STRINGS.map(name => [name, []]));
for (const file of ['emoji/emoji-sequences.txt', 'emoji/emoji-zwj-sequences.txt']) {
  for (const [field, name] of rows(read(file))) {
    const list = sequences.get(name);
    if (!list) continue;
    if (field.includes('..')) {
      const [lo, hi] = span(field);
      for (let cp = lo; cp <= hi; cp++) list.push([cp]);
    } else list.push(field.split(/\s+/).map(cp => parseInt(cp, 16)));
  }
}
const zigzag = value => (value < 0 ? -value * 2 - 1 : value * 2);
const compare = (a, b) => {
  for (let i = 0; i < a.length && i < b.length; i++) if (a[i] !== b[i]) return a[i] - b[i];
  return a.length - b.length;
};

const uses = new Map();
for (const list of sequences.values())
  for (const sequence of list)
    if (sequence.length > 1) for (const cp of sequence) uses.set(cp, (uses.get(cp) ?? 0) + 1);
const tokens = [...uses.keys()].sort((a, b) => uses.get(b) - uses.get(a) || a - b);
const tokenIndex = new Map(tokens.map((cp, index) => [cp, index]));
if (tokens.length >= 0x1000) throw new Error('unicode_regexp.mjs: too many sequence code points');
const tokenEntry = [bytes.length, tokens.length];
for (const cp of tokens) varint(zigzag(cp - 0x1F300));

const strings = [];
const stringSets = [];
for (const [name, list] of sequences) {
  if (!list.length) throw new Error(`unicode_regexp.mjs: no sequences for ${name}`);
  stringSets.push([name, store(list.filter(sequence => sequence.length === 1).map(([cp]) => [cp, cp]))]);

  const longer = list.filter(sequence => sequence.length > 1).sort(compare);
  const offset = bytes.length;
  let previous = [];
  for (const sequence of longer) {
    let shared = 0;
    while (shared < previous.length && shared < sequence.length - 1 && previous[shared] === sequence[shared]) shared++;
    bytes.push(shared, sequence.length - shared);
    for (const cp of sequence.slice(shared)) {
      const index = tokenIndex.get(cp);
      if (index < 0xF0) bytes.push(index);
      else bytes.push(0xF0 + (index >> 8), index & 0xFF);
    }
    previous = sequence;
  }
  strings.push([name, [offset, longer.length]]);
}
stringSets.push(['RGI_Emoji', [0, 0]]);
strings.push(['RGI_Emoji', [0, 0]]);

const fold = [];
for (const [code, status, mapping] of rows(read('CaseFolding.txt')))
  if (status === 'C' || status === 'S') fold.push([parseInt(code, 16), parseInt(mapping, 16)]);

const special = new Map();
for (const [code, , , upper, condition] of rows(read('SpecialCasing.txt')))
  if (!condition) special.set(parseInt(code, 16), upper.split(/\s+/).map(cp => parseInt(cp, 16)));

const upper = [];
for (const fields of rows(read('UnicodeData.txt'))) {
  const code = parseInt(fields[0], 16);
  if (code > 0xFFFF) continue;
  const full = special.get(code) ?? (fields[12] ? [parseInt(fields[12], 16)] : [code]);
  if (full.length !== 1 || full[0] === code || full[0] > 0xFFFF) continue;
  if (code >= 128 && full[0] < 128) continue;
  upper.push([code, full[0]]);
}

function mapping(list) {
  const sorted = [...list].sort((a, b) => a[0] - b[0]);
  const offset = bytes.length;
  let previous = 0;
  for (const [from, to] of sorted) {
    varint(from - previous);
    varint(zigzag(to - from));
    previous = from;
  }
  return [offset, sorted.length];
}
const foldEntry = mapping(fold);
const upperEntry = mapping(upper);

const table = (name, entries) => {
  const sorted = [...entries].sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
  const body = sorted.map(([key, [offset, count]]) => `  { "${key}", ${offset}u, ${count}u },\n`).join('');
  return `static const regexp_unicode_entry_t ${name}[] = {\n${body}};\n`;
};

const kinds = [['GENERAL_CATEGORY', categories], ['BINARY', binary], ['STRING', strings], ['SCRIPT', scripts]];
const names = kinds.flatMap(([kind, entries]) =>
  [...new Set(entries.map(([name]) => name))].sort().map(name => `REGEXP_UNICODE_PROPERTY(${kind}, "${name}")\n`)).join('');

const data = [];
for (let i = 0; i < bytes.length; i += 24) data.push(`  ${bytes.slice(i, i + 24).join(',')},\n`);

fs.writeFileSync(out, [
  `#ifdef REGEXP_UNICODE_PROPERTY\n${names}#undef REGEXP_UNICODE_PROPERTY\n#endif\n`,
  '#ifdef REGEXP_UNICODE_TABLES\n',
  `#define REGEXP_UNICODE_BASE_SHIFT ${BASE_SHIFT}\n#define REGEXP_UNICODE_BASE_ID_START ${BASE_ID_START}\n#define REGEXP_UNICODE_BASE_ID_CONTINUE ${BASE_ID_CONTINUE}\n#define REGEXP_UNICODE_BASE_CATEGORIES ${BASE_CATEGORIES}\n`,
  'typedef struct {\n  const char *name;\n  uint32_t offset;\n  uint32_t count;\n} regexp_unicode_entry_t;\n',
  `static const uint8_t regexp_unicode_bytes[] = {\n${data.join('')}};\n`,
  table('regexp_unicode_categories', categories),
  table('regexp_unicode_scripts', scripts),
  table('regexp_unicode_extensions', extensions),
  table('regexp_unicode_binary', binary),
  table('regexp_unicode_strings', strings),
  table('regexp_unicode_string_sets', stringSets),
  `static const regexp_unicode_entry_t regexp_unicode_tokens = { "", ${tokenEntry[0]}, ${tokenEntry[1]} };\n`,
  `static const regexp_unicode_entry_t regexp_unicode_fold = { "", ${foldEntry[0]}, ${foldEntry[1]} };\n`,
  `static const regexp_unicode_entry_t regexp_unicode_upper = { "", ${upperEntry[0]}, ${upperEntry[1]} };\n`,
  '#undef REGEXP_UNICODE_TABLES\n#endif\n',
].join('\n'));
