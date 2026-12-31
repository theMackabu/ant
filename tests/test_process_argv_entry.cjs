const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-argv-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

const at = (...parts) => path.join(root, ...parts);
fs.mkdirSync(at('package'));
fs.mkdirSync(at('bin'));
fs.writeFileSync(at('package/cli.js'), 'console.log(JSON.stringify([process.argv.slice(1), __filename, require.main === module]));');
fs.writeFileSync(at('package/index.mjs'), "import { fileURLToPath } from 'node:url'; console.log(JSON.stringify([process.argv.slice(1), fileURLToPath(import.meta.url), true]));");
fs.symlinkSync('../package/cli.js', at('bin/tool'));
fs.symlinkSync('../package/index.mjs', at('bin/module.mjs'));
fs.symlinkSync('package', at('linked'));

function check(entry, shown, file = 'package/cli.js', cwd = root) {
  const { stdout, stderr } = spawnSync(process.execPath, [entry, 'a', '--b'], { cwd, encoding: 'utf8' });
  assert.ok(stdout, stderr);
  assert.deepStrictEqual(JSON.parse(stdout), [[at(shown), 'a', '--b'], at(file), true], entry);
}

check('package/cli.js', 'package/cli.js');
check('./package/../package//cli.js', 'package/cli.js');
check('package/cli', 'package/cli');
check('bin/tool', 'bin/tool');
check(at('bin/tool'), 'bin/tool');
check('tool', 'bin/tool', 'package/cli.js', at('bin'));
check('bin/module.mjs', 'bin/module.mjs', 'package/index.mjs');
check('linked/cli.js', 'linked/cli.js');

console.log('ok');
