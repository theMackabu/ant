const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const tmp = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-cache-home-layout-')));
const ant = path.resolve(process.execPath);
const home = path.join(tmp, 'home');
const own = path.join(home, '.ant');

function seed(...parts) {
  const file = path.join(own, ...parts);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, parts.join('/'));
}

function list() {
  const project = path.join(tmp, 'project');
  fs.mkdirSync(project, { recursive: true });
  fs.writeFileSync(path.join(project, 'package.json'), '{"name":"layout","version":"1.0.0"}');
  const env = { ...process.env, HOME: home, USERPROFILE: home, NO_COLOR: '1' };
  delete env.XDG_DATA_HOME;
  delete env.XDG_CACHE_HOME;
  delete env.XDG_STATE_HOME;
  const out = spawnSync(ant, ['ls'], { cwd: project, encoding: 'utf8', env });
  assert.strictEqual(out.status, 0, `ant ls failed\nstdout:\n${out.stdout}\nstderr:\n${out.stderr}`);
}

try {
  seed('remote', '0123456789abcdef');
  seed('exec', 'key', 'package.json');
  seed('version-check.json');
  seed('store', 'shared', 'leaf', 'package.json');
  seed('pkg', 'global', 'package.json');
  seed('bin', 'ant');
  seed('repl_history');
  seed('compile', 'old', 'ant-runtime');
  seed('cache', 'compile', 'new', 'ant-runtime');

  list();

  for (const moved of ['remote/0123456789abcdef', 'exec/key/package.json', 'version-check.json']) {
    assert.ok(fs.existsSync(path.join(own, 'cache', moved)), `${moved} did not move into cache`);
    assert.ok(!fs.existsSync(path.join(own, moved.split('/')[0])), `${moved} is still at the top level`);
  }

  for (const kept of ['store/shared/leaf/package.json', 'pkg/global/package.json', 'bin/ant', 'repl_history']) {
    assert.ok(fs.existsSync(path.join(own, kept)), `${kept} moved`);
  }

  assert.ok(fs.existsSync(path.join(own, 'cache', 'compile', 'new', 'ant-runtime')));
  assert.ok(!fs.existsSync(path.join(own, 'compile')));

  console.log('ok');
} finally {
  fs.rmSync(tmp, { recursive: true, force: true });
}
