// @ant: compact_on_build
import { win32 } from 'node:path';
import { quote } from 'upm/src/run.ts';

export const resolve = win32.resolve;
export const isAbsolute = win32.isAbsolute;

export function normalizeEnvironment(env) {
  const normalized = Object.create(null);
  for (const [key, value] of Object.entries(env)) {
    const upper = key.toUpperCase();
    const name = upper === 'PATH' || upper === 'PATHEXT' || upper === 'COMSPEC' ? upper : key;
    if (value !== undefined) normalized[name] = String(value);
  }
  return normalized;
}

export function findCommand(cwd, command, path, pathExt, isFile) {
  const explicit = /[\\/]/.test(command) || /^[a-z]:/i.test(command);
  const directories = explicit ? [cwd] : [cwd, ...path.split(';').filter(Boolean)];
  const extensions = (pathExt || '.COM;.EXE;.BAT;.CMD').split(';').filter(ext => /^\.(com|exe|bat|cmd)$/i.test(ext));
  const names = /\.(com|exe|bat|cmd)$/i.test(command) ? [command] : extensions.map(ext => command + ext);
  for (const dir of directories) {
    const base = win32.resolve(cwd, dir.replace(/^"(.*)"$/, '$1'));
    for (const name of names) {
      const candidate = win32.resolve(base, name);
      if (isFile(candidate)) return candidate;
    }
  }
  return null;
}

export function batchArguments(file, args) {
  if (/["\r\n\0]/.test(file)) throw new TypeError('Invalid batch file path');
  const words = ['"' + file.replaceAll('%', '%%cd:~,%') + '"'];
  for (const arg of args) {
    if (typeof arg !== 'string' || /[\r\n\0]/.test(arg)) throw new TypeError('Invalid batch argument');
    words.push(quote(arg, true, true));
  }
  return ['cmd.exe', '/d', '/v:off', '/s', '/c', '"' + words.join(' ') + '"'];
}
