import fs from 'node:fs';
import path from 'node:path';

const SEPARATORS = /[/\\]/;

function segmentRegex(segment) {
  const body = segment.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*').replace(/\?/g, '.');
  return new RegExp(`^${body}$`, 's');
}

function entries(dir) {
  try {
    return fs.readdirSync(dir || '.').filter(name => !name.startsWith('.'));
  } catch {
    return [];
  }
}

function isDirectory(p) {
  return fs.statSync(p, { throwIfNoEntry: false })?.isDirectory() ?? false;
}

function walk(dir, segments, out) {
  if (segments.length === 0) {
    out.push(dir);
    return;
  }
  const [segment, ...rest] = segments;
  const descend = child => {
    if (rest.length === 0 ? fs.existsSync(child) : isDirectory(child)) walk(child, rest, out);
  };
  if (segment === '**') {
    walk(dir, rest, out);
    for (const name of entries(dir)) {
      const child = path.join(dir, name);
      if (isDirectory(child)) walk(child, segments, out);
    }
  } else if (/[*?]/.test(segment)) {
    const re = segmentRegex(segment);
    for (const name of entries(dir)) if (re.test(name)) descend(path.join(dir, name));
  } else {
    descend(path.join(dir, segment));
  }
}

export function glob(pattern) {
  const root = path.isAbsolute(pattern) ? path.parse(pattern).root : '';
  const out = [];
  walk(root, pattern.slice(root.length).split(SEPARATORS).filter(Boolean), out);
  return [...new Set(out)].sort();
}
