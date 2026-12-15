const assert = require('node:assert');
const { spawn, spawnSync } = require('node:child_process');
const crypto = require('node:crypto');
const fs = require('node:fs');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');

if (process.platform === 'win32') {
  console.log('skipping workspaces and shared leaves test on win32');
  process.exit(0);
}

const ant = path.resolve(process.execPath);
const tmp = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-pkg-ws-leaves-')));
const home = path.join(tmp, 'home');
const files = new Map();
const packuments = new Map();

function tarball(name, manifest, extra) {
  const dir = path.join(tmp, 'src', name, 'package');
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify(manifest));
  for (const [file, { text, mode }] of Object.entries(extra)) {
    fs.writeFileSync(path.join(dir, file), text);
    if (mode) fs.chmodSync(path.join(dir, file), mode);
  }
  const file = path.join(tmp, 'src', name, 'package.tgz');
  assert.strictEqual(spawnSync('tar', ['-czf', file, '-C', path.dirname(dir), 'package']).status, 0);
  return fs.readFileSync(file);
}

function publish(base, manifest, extra = {}) {
  const bytes = tarball(`${manifest.name}-${manifest.version}`, manifest, extra);
  const url = `/${manifest.name}/-/${manifest.name}-${manifest.version}.tgz`;
  files.set(url, bytes);
  const integrity = `sha512-${crypto.createHash('sha512').update(bytes).digest('base64')}`;
  const doc = packuments.get(manifest.name) ?? { name: manifest.name, versions: {}, 'dist-tags': {}, time: {} };
  doc.versions[manifest.version] = { ...manifest, dist: { tarball: `${base}${url}`, integrity } };
  doc['dist-tags'].latest = manifest.version;
  doc.time[manifest.version] = '2020-01-01T00:00:00.000Z';
  packuments.set(manifest.name, doc);
}

function antIn(dir, ...args) {
  const env = { ...process.env, HOME: home, NO_COLOR: '1' };
  for (const key of ['XDG_DATA_HOME', 'XDG_CACHE_HOME', 'XDG_CONFIG_HOME', 'FORCE_COLOR', 'UPM_DEFAULT_REGISTRY', 'UPM_FALLBACK_REGISTRY', 'UPM_STORE']) delete env[key];
  return new Promise((resolve, reject) => {
    const child = spawn(ant, args, { cwd: dir, env });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', chunk => (stdout += chunk));
    child.stderr.on('data', chunk => (stderr += chunk));
    child.on('error', reject);
    child.on('close', status => resolve({ status, stdout, stderr }));
  });
}

function ok(result, what) {
  assert.strictEqual(result.status, 0, `${what} failed\nstdout:\n${result.stdout}\nstderr:\n${result.stderr}`);
  return result;
}

function project(name, manifest, extra = {}) {
  const dir = path.join(tmp, name);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, 'package.json'), JSON.stringify(manifest));
  for (const [file, text] of Object.entries(extra)) {
    fs.mkdirSync(path.dirname(path.join(dir, file)), { recursive: true });
    fs.writeFileSync(path.join(dir, file), text);
  }
  return dir;
}

const server = http.createServer((req, res) => {
  const url = decodeURIComponent(req.url.split('?')[0]);
  if (files.has(url)) {
    res.writeHead(200, { 'content-type': 'application/octet-stream' });
    return res.end(files.get(url));
  }
  const doc = packuments.get(url.slice(1));
  if (doc) {
    res.writeHead(200, { 'content-type': 'application/json' });
    return res.end(JSON.stringify(doc));
  }
  res.writeHead(404, { 'content-type': 'application/json' });
  res.end('{"error":"not found"}');
});

async function npmWorkspaces() {
  const dir = project('npm-workspaces', { name: 'root', private: true, workspaces: ['packages/a'] }, {
    'packages/a/package.json': JSON.stringify({ name: 'a', version: '1.0.0' }),
  });
  const first = ok(await antIn(dir, 'install'), 'npm workspaces install');
  assert.match(first.stdout + first.stderr, /1 ws/);
  const lock = JSON.parse(fs.readFileSync(path.join(dir, 'ant.lock'), 'utf8'));
  assert.deepStrictEqual(lock.root.workspaces, ['packages/a']);
  const second = ok(await antIn(dir, 'install'), 'npm workspaces reinstall');
  assert.match(second.stdout + second.stderr, /up to date/);
}

async function sharedLeaf(registry) {
  const dir = project('shared-leaf', { name: 'leaf-app', private: true, dependencies: { leafpkg: '1.0.0' } }, {
    '.npmrc': `registry=${registry}/\n`,
  });
  ok(await antIn(dir, 'install'), 'shared leaf install');
  const resolved = spawnSync(ant, ['-e', "console.log(require('fs').realpathSync(require.resolve('leafpkg')))"], {
    cwd: dir,
    encoding: 'utf8',
  });
  assert.strictEqual(resolved.status, 0, resolved.stderr);
  const real = resolved.stdout.trim();
  assert.ok(!real.startsWith(dir), `leafpkg should be shared from the store, got ${real}`);
  assert.ok(real.endsWith(`${path.sep}node_modules${path.sep}leafpkg${path.sep}index.js`), `shared leaf realpath keeps node_modules/<name>: ${real}`);

  const entry = fs.readdirSync(path.join(dir, 'node_modules', '.ant')).find(key => key.startsWith('leafpkg@'));
  const at = path.join(dir, 'node_modules', '.ant', entry, 'node_modules', 'leafpkg');
  ok(await antIn(dir, 'config', 'set', 'install.sharedLeaves', 'off'), 'turn shared leaves off');
  ok(await antIn(dir, 'install'), 'install with shared leaves off');
  assert.strictEqual(fs.lstatSync(at).isSymbolicLink(), false, 'turning sharing off relinks the entry with its own files');
  assert.strictEqual(fs.readFileSync(path.join(at, 'index.js'), 'utf8'), 'module.exports = 1;\n');
  ok(await antIn(dir, 'config', 'set', 'install.sharedLeaves', 'on'), 'turn shared leaves on');
}

async function undeclaredImport(registry) {
  const dir = project('undeclared-import', { name: 'plugin-app', private: true, dependencies: { hostpkg: '1.0.0', pluginpkg: '1.0.0' } }, {
    '.npmrc': `registry=${registry}/\n`,
  });
  ok(await antIn(dir, 'install'), 'undeclared import install');
  const ran = spawnSync(ant, ['-e', "console.log(require('pluginpkg'))"], { cwd: dir, encoding: 'utf8' });
  assert.strictEqual(ran.status, 0, `a package importing its devDependency resolves it from the project\n${ran.stderr}`);
  assert.strictEqual(ran.stdout.trim(), 'host');
}

async function platformStrings(registry) {
  const dir = project('platform-strings', { name: 'platform-app', private: true, dependencies: { herepkg: '1.0.0' }, optionalDependencies: { glibcpkg: '1.0.0' } }, {
    '.npmrc': `registry=${registry}/\n`,
  });
  ok(await antIn(dir, 'install'), 'install of packages naming os, cpu and libc as bare strings');
  const { packages } = JSON.parse(fs.readFileSync(path.join(dir, 'ant.lock'), 'utf8'));
  assert.deepStrictEqual(packages['herepkg@1.0.0'].os, [process.platform]);
  assert.deepStrictEqual(packages['herepkg@1.0.0'].cpu, [process.arch]);
  assert.deepStrictEqual(packages['glibcpkg@1.0.0'].libc, ['glibc']);
  const again = ok(await antIn(dir, 'install'), 'reinstall from the written lock');
  assert.match(again.stdout + again.stderr, /up to date/);
}

async function execBesideForeignWorkspaces(registry) {
  const dir = project('pnpm-workspace', { name: 'root', private: true }, {
    '.npmrc': `registry=${registry}/\n`,
    'pnpm-workspace.yaml': 'packages:\n  - packages/*\n',
    'packages/a/package.json': JSON.stringify({ name: 'a', version: '1.0.0' }),
    'pnpm-lock.yaml': "lockfileVersion: '9.0'\n\nimporters:\n\n  .: {}\n\n  packages/a: {}\n",
  });
  const before = fs.readdirSync(dir).sort();
  const ran = ok(await antIn(dir, 'x', 'exectool@1.0.0'), 'ant x beside a pnpm workspace lock');
  assert.match(ran.stdout, /exectool ran/);
  assert.doesNotMatch(ran.stderr, /--trust/);
  assert.deepStrictEqual(fs.readdirSync(dir).sort(), before, 'ant x leaves the project alone');
}

async function execLifecycle(registry) {
  const manifest = { name: 'exec-app', trustedDependencies: ['execdep'] };
  const dir = project('exec-lifecycle', manifest, { '.npmrc': `registry=${registry}/\n` });
  const spec = 'execpkg@1.0.0';
  publish(registry, { name: 'execdep', version: '1.0.0', scripts: { install: 'exit 9' } });
  publish(registry, {
    name: 'execpkg', version: '1.0.0', bin: { tool: 'bin.sh' },
    dependencies: { execdep: '1.0.0' },
    scripts: { postinstall: 'echo built >> "$HOME/builds"; cp ready.sh bin.sh' },
  }, {
    'bin.sh': { text: '#!/bin/sh\necho stub "$@"\n', mode: 0o755 },
    'ready.sh': { text: '#!/bin/sh\necho ready "$@"\n', mode: 0o755 },
  });

  const skipped = ok(await antIn(dir, 'x', '--ant', spec, '--trust'), 'trust passed to the bin');
  assert.strictEqual(skipped.stdout, 'stub --trust\n');
  assert.match(skipped.stderr, /lifecycle scripts not run for execpkg.*--trust/);
  assert.strictEqual(fs.existsSync(path.join(home, 'builds')), false);

  const built = ok(await antIn(dir, 'x', '--ant', '--trust', spec, 'ok'), 'trust a cached exec package');
  assert.strictEqual(built.stdout, 'ready ok\n');
  const again = ok(await antIn(dir, 'x', '--trust', '--ant', spec), 'reuse a trusted exec package');
  assert.strictEqual(again.stdout, 'ready\n');
  const cached = ok(await antIn(dir, 'x', spec), 'reuse a built package without trust');
  assert.doesNotMatch(cached.stderr, /--trust/);
  assert.strictEqual(cached.stdout, 'ready\n');
  assert.strictEqual(fs.readFileSync(path.join(home, 'builds'), 'utf8'), 'built\n');
  assert.deepStrictEqual(JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8')), manifest);

  const failed = await antIn(dir, 'x', '-p', 'execdep@1.0.0', '--trust', '-c', 'echo launched');
  assert.notStrictEqual(failed.status, 0);
  assert.match(failed.stderr, /execdep: install script exited with code 9/);
  assert.strictEqual(failed.stdout, '');
}

async function pnpmWorkspaces(registry) {
  const manifest = JSON.stringify({ name: 'root', private: true }, null, 2) + '\n';
  const dir = project('pnpm-workspace-packages', {}, {
    'package.json': manifest,
    '.npmrc': `registry=${registry}/\n`,
    'pnpm-workspace.yaml': 'packages:\n  - "packages/*" # members\n  - "!packages/skip"\n\nallowBuilds:\n  esbuild: true\n',
    'packages/a/package.json': JSON.stringify({ name: 'a', version: '1.0.0', dependencies: { b: 'workspace:*', leafpkg: '1.0.0' } }),
    'packages/b/package.json': JSON.stringify({ name: 'b', version: '1.0.0' }),
    'packages/skip/package.json': JSON.stringify({ name: 'skip', version: '1.0.0' }),
    'tools/c/package.json': JSON.stringify({ name: 'c', version: '1.0.0' }),
    'pnpm-lock.yaml': "lockfileVersion: '9.0'\n\nimporters:\n\n  .: {}\n\n  packages/a: {}\n",
  });

  const refused = await antIn(dir, 'install');
  assert.notStrictEqual(refused.status, 0);
  assert.match(refused.stderr, /does not read workspaces from pnpm-lock\.yaml: delete it to switch/);
  fs.rmSync(path.join(dir, 'pnpm-lock.yaml'));

  const first = ok(await antIn(dir, 'install'), 'pnpm workspace install');
  assert.match(first.stdout + first.stderr, /2 ws/);
  const lock = JSON.parse(fs.readFileSync(path.join(dir, 'ant.lock'), 'utf8'));
  assert.deepStrictEqual(lock.root.workspaces, ['packages/*', '!packages/skip']);
  assert.deepStrictEqual(Object.keys(lock.workspaces).sort(), ['packages/a', 'packages/b']);
  assert.strictEqual(fs.realpathSync(path.join(dir, 'packages/a/node_modules/b')), path.join(dir, 'packages/b'));
  assert.ok(fs.existsSync(path.join(dir, 'packages/a/node_modules/leafpkg/package.json')));
  const again = ok(await antIn(dir, 'install'), 'pnpm workspace reinstall');
  assert.match(again.stdout + again.stderr, /up to date/);

  const inside = ok(await antIn(path.join(dir, 'packages/b'), 'add', 'leafpkg@1.0.0'), 'add from inside a pnpm workspace member');
  assert.match(inside.stdout + inside.stderr, /2 ws/);
  assert.deepStrictEqual(JSON.parse(fs.readFileSync(path.join(dir, 'packages/b/package.json'), 'utf8')).dependencies, { leafpkg: '1.0.0' });
  assert.ok(!fs.existsSync(path.join(dir, 'packages/b/ant.lock')));

  ok(await antIn(dir, 'add', 'hostpkg@1.0.0'), 'add at a pnpm workspace root');
  const edited = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8'));
  assert.deepStrictEqual(edited, { name: 'root', private: true, dependencies: { hostpkg: '1.0.0' } });
  assert.deepStrictEqual(Object.keys(JSON.parse(fs.readFileSync(path.join(dir, 'ant.lock'), 'utf8')).workspaces).sort(), ['packages/a', 'packages/b']);
  const settled = ok(await antIn(dir, 'install'), 'install after edits');
  assert.match(settled.stdout + settled.stderr, /up to date/);

  fs.writeFileSync(path.join(dir, 'pnpm-workspace.yaml'), 'packages:\n- packages/*\n- tools/*\n');
  const grown = ok(await antIn(dir, 'install'), 'install after pnpm-workspace.yaml changes');
  assert.match(grown.stdout + grown.stderr, /4 ws/);
  assert.deepStrictEqual(Object.keys(JSON.parse(fs.readFileSync(path.join(dir, 'ant.lock'), 'utf8')).workspaces).sort(), [
    'packages/a',
    'packages/b',
    'packages/skip',
    'tools/c',
  ]);
}

async function main() {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const registry = `http://127.0.0.1:${server.address().port}`;
  publish(registry, { name: 'leafpkg', version: '1.0.0', main: 'index.js' }, { 'index.js': { text: 'module.exports = 1;\n' } });
  publish(registry, { name: 'exectool', version: '1.0.0', bin: { exectool: 'bin.sh' } }, {
    'bin.sh': { text: '#!/bin/sh\necho exectool ran\n', mode: 0o755 },
  });
  publish(registry, { name: 'hostpkg', version: '1.0.0', main: 'index.js' }, { 'index.js': { text: "module.exports = 'host';\n" } });
  publish(registry, { name: 'pluginpkg', version: '1.0.0', main: 'index.js', devDependencies: { hostpkg: '1.0.0' } }, {
    'index.js': { text: "module.exports = require('hostpkg');\n" },
  });
  publish(registry, { name: 'herepkg', version: '1.0.0', main: 'index.js', os: process.platform, cpu: process.arch }, { 'index.js': { text: 'module.exports = 1;\n' } });
  publish(registry, { name: 'glibcpkg', version: '1.0.0', main: 'index.js', libc: 'glibc' }, { 'index.js': { text: 'module.exports = 1;\n' } });
  fs.mkdirSync(home);

  await npmWorkspaces();
  await sharedLeaf(registry);
  await undeclaredImport(registry);
  await platformStrings(registry);
  await execBesideForeignWorkspaces(registry);
  await execLifecycle(registry);
  await pnpmWorkspaces(registry);
  console.log('ok');
}

main()
  .catch(error => {
    process.exitCode = 1;
    console.error(error);
  })
  .finally(() => {
    server.close();
    fs.rmSync(tmp, { recursive: true, force: true });
  });
