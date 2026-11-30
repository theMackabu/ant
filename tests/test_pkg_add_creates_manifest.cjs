const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const tmp = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-add-creates-manifest-')));
const ant = path.resolve(process.execPath);

function run(project, ...args) {
  const env = { ...process.env, HOME: path.join(tmp, 'home'), NO_COLOR: '1' };
  delete env.XDG_DATA_HOME;
  delete env.XDG_CACHE_HOME;
  delete env.FORCE_COLOR;
  delete env.UPM_DEFAULT_REGISTRY;
  delete env.UPM_FALLBACK_REGISTRY;
  fs.mkdirSync(project, { recursive: true });
  return spawnSync(ant, args, { cwd: project, encoding: 'utf8', env });
}

try {
  const project = path.join(tmp, 'project');
  const added = run(project, 'add', 'maid');
  assert.strictEqual(added.status, 0, `ant add maid failed\nstdout:\n${added.stdout}\nstderr:\n${added.stderr}`);

  const manifest = JSON.parse(fs.readFileSync(path.join(project, 'package.json'), 'utf8'));
  assert.deepStrictEqual(Object.keys(manifest.dependencies), ['maid']);
  assert.ok(fs.existsSync(path.join(project, 'node_modules', 'maid', 'package.json')));

  const missing = path.join(tmp, 'missing');
  const failed = run(missing, 'add', 'ant-no-such-package-0a1b2c3d4e');
  assert.notStrictEqual(failed.status, 0);
  assert.ok(!fs.existsSync(path.join(missing, 'package.json')));

  console.log('ok');
} finally {
  fs.rmSync(tmp, { recursive: true, force: true });
}
