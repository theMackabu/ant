import fs from 'node:fs';

const PROPS = [['ID_Start', 'UNICODE_ID_START'], ['ID_Continue', 'UNICODE_ID_CONTINUE']];
const LINE = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*(\w+)/;

function ranges(text, prop) {
  const found = [];
  for (const line of text.split(/\r?\n/)) {
    const m = LINE.exec(line);
    if (m && m[3] === prop) found.push([parseInt(m[1], 16), parseInt(m[2] ?? m[1], 16)]);
  }
  found.sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  const out = [];
  for (const [lo, hi] of found) {
    const last = out.at(-1);
    if (last && last[1] + 1 >= lo) last[1] = Math.max(last[1], hi);
    else out.push([lo, hi]);
  }
  return out;
}

function section(text, prop, macro) {
  const hex = v => v.toString(16).toUpperCase();
  const body = ranges(text, prop).map(([lo, hi]) => `${macro}(0x${hex(lo)}, 0x${hex(hi)})\n`).join('');
  return `#ifdef ${macro}\n${body}#undef ${macro}\n#endif\n`;
}

const [src, dst] = process.argv.slice(2);
const text = fs.readFileSync(src, 'utf8');
fs.writeFileSync(dst, PROPS.map(([prop, macro]) => section(text, prop, macro)).join('\n'));
