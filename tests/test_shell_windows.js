import assert from 'node:assert';
import { batchArguments, findCommand, normalizeEnvironment, resolve } from 'ant:internal/shell/windows';

const cwd = 'C:\\work dir';
const env = normalizeEnvironment({ Path: '"D:\\local bins";C:\\tools', PathExt: '.COM;.EXE;.BAT;.CMD', ComSpec: 'C:\\Windows\\System32\\cmd.exe' });
const files = new Set([
  'D:\\local bins\\tool',
  'D:\\local bins\\tool.cmd',
  'C:\\tools\\tool.exe',
  'C:\\tools\\other.cmd',
  'C:\\tools\\other.exe',
  'C:\\work dir\\bin\\run.bat'
].map(file => file.toLowerCase()));

const lookup = (name, extensions = env.PATHEXT) =>
  findCommand(cwd, name, env.PATH, extensions, file => files.has(file.toLowerCase()))?.toLowerCase();

assert.strictEqual(env.COMSPEC, 'C:\\Windows\\System32\\cmd.exe');
assert.strictEqual(lookup('tool'), 'd:\\local bins\\tool.cmd');
assert.strictEqual(lookup('other'), 'c:\\tools\\other.exe');
assert.strictEqual(lookup('other', '.CMD;.EXE'), 'c:\\tools\\other.cmd');
assert.strictEqual(lookup('other.cmd'), 'c:\\tools\\other.cmd');
assert.strictEqual(lookup('./bin/run'), 'c:\\work dir\\bin\\run.bat');
assert.strictEqual(lookup('.\\bin\\run.bat'), 'c:\\work dir\\bin\\run.bat');
assert.strictEqual(lookup('./other'), undefined);
assert.strictEqual(resolve(cwd, '..\\other'), 'C:\\other');
assert.strictEqual(resolve(cwd, 'D:\\project'), 'D:\\project');

const argv = batchArguments('D:\\local bins\\tool.cmd', ['plain', 'two words', 'a&b', '%PATH%']);
assert.deepStrictEqual(argv.slice(0, 5), ['cmd.exe', '/d', '/v:off', '/s', '/c']);
assert.ok(argv[5].startsWith('""D:\\local bins\\tool.cmd" plain '));
assert.ok(argv[5].includes('a^^^&b %%cd:~,%PATH%%cd:~,%'));
assert.throws(() => batchArguments('file.cmd', ['a\nb']), TypeError);
console.log('ant:shell Windows command resolution passed');
