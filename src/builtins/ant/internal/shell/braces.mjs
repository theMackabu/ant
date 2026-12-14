// @ant: compact_on_build
const BRACE_ITEM = Symbol('brace-item');

function braceAtoms(word) {
  const atoms = [];
  for (const part of word) {
    if (part.t === 'lit' && !part.q) for (const ch of part.v) atoms.push(ch);
    else atoms.push({ [BRACE_ITEM]: part });
  }
  return atoms;
}

function atomsToWord(atoms) {
  const word = [];
  let text = '';
  for (const atom of atoms) {
    if (typeof atom === 'string') text += atom;
    else {
      if (text) word.push({ t: 'lit', v: text, q: false });
      text = '';
      word.push(atom[BRACE_ITEM]);
    }
  }
  if (text) word.push({ t: 'lit', v: text, q: false });
  if (!word.length) word.push({ t: 'lit', v: '', q: false });
  return word;
}

function findBrace(atoms, from) {
  for (let i = from; i < atoms.length; i++) {
    if (atoms[i] === '\\') {
      i++;
      continue;
    }
    if (atoms[i] !== '{') continue;
    if (atoms[i + 1] === '}' && i + 1 < atoms.length) continue;
    let depth = 0;
    const commas = [];
    for (let j = i; j < atoms.length; j++) {
      const a = atoms[j];
      if (a === '{') depth++;
      else if (a === '}') {
        depth--;
        if (depth === 0) {
          if (commas.length) return { open: i, close: j, commas };
          const inner = atoms.slice(i + 1, j);
          if (inner.every(x => typeof x === 'string')) {
            const seq = inner.join('');
            if (/^(-?\d+)\.\.(-?\d+)(\.\.(-?\d+))?$/.test(seq) || /^([A-Za-z])\.\.([A-Za-z])(\.\.(-?\d+))?$/.test(seq)) {
              return { open: i, close: j, seq };
            }
          }
          break;
        }
      } else if (a === ',' && depth === 1) commas.push(j);
    }
  }
  return null;
}

function sequence(seq) {
  let m = /^(-?\d+)\.\.(-?\d+)(?:\.\.(-?\d+))?$/.exec(seq);
  if (m) {
    const a = Number(m[1]);
    const b = Number(m[2]);
    let step = Math.abs(Number(m[3] || 1)) || 1;
    const width = (/^-?0\d/.test(m[1]) || /^-?0\d/.test(m[2])) ? Math.max(m[1].replace('-', '').length, m[2].replace('-', '').length) : 0;
    const out = [];
    const dir = a <= b ? 1 : -1;
    for (let v = a; dir > 0 ? v <= b : v >= b; v += dir * step) {
      let text = String(Math.abs(v));
      if (width) text = text.padStart(width - (v < 0 ? 1 : 0), '0');
      out.push((v < 0 ? '-' : '') + text);
      if (out.length > 100000) break;
    }
    return out;
  }
  m = /^([A-Za-z])\.\.([A-Za-z])(?:\.\.(-?\d+))?$/.exec(seq);
  const a = m[1].charCodeAt(0);
  const b = m[2].charCodeAt(0);
  const step = Math.abs(Number(m[3] || 1)) || 1;
  const out = [];
  const dir = a <= b ? 1 : -1;
  for (let v = a; dir > 0 ? v <= b : v >= b; v += dir * step) out.push(String.fromCharCode(v));
  return out;
}

function expandAtoms(atoms) {
  const found = findBrace(atoms, 0);
  if (!found) return [atoms];
  const prefix = atoms.slice(0, found.open);
  const suffix = atoms.slice(found.close + 1);
  const alternatives = [];
  if (found.seq !== undefined) {
    for (const item of sequence(found.seq)) alternatives.push([...item]);
  } else {
    let start = found.open + 1;
    for (const comma of [...found.commas, found.close]) {
      alternatives.push(atoms.slice(start, comma));
      start = comma + 1;
    }
  }
  const out = [];
  for (const alt of alternatives) {
    for (const expanded of expandAtoms([...prefix, ...alt, ...suffix])) out.push(expanded);
  }
  return out;
}

export function braceExpand(word) {
  let candidate = false;
  for (const part of word) {
    if (part.t === 'lit' && !part.q && part.v.includes('{')) candidate = true;
  }
  if (!candidate) return [word];
  const expanded = expandAtoms(braceAtoms(word));
  if (expanded.length === 1) return [word];
  return expanded.map(atomsToWord);
}
