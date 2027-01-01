const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createRequire } = require('node:module');
const { spawnSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-package-config-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(name, content) {
  const file = path.join(root, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, typeof content === 'string' ? content : JSON.stringify(content));
  return file;
}
function pack(name, config) {
  write(`node_modules/${name}/package.json`, config);
  for (const file of ['index', 'main', 'other']) write(`node_modules/${name}/${file}.js`, `module.exports = '${file}';`);
}

const load = createRequire(path.join(root, 'main.js'));
const importer = write('importer.mjs', 'export const load = (name) => import(name);');
const code = (run) => { try { return run(); } catch (error) { return error.code; } };

async function check(name, expected) {
  const { load: dynamic } = await import(pathToFileURL(importer).href);
  assert.strictEqual(code(() => load(name)), expected, `require ${name}`);
  assert.strictEqual(code(() => load(name)), expected, `require ${name} again`);
  assert.strictEqual(await dynamic(name).then((ns) => ns.default, (error) => error.code.replace('ERR_MODULE', 'MODULE')), expected, `import ${name}`);
}

(async () => {
  const broken = {
    comma: '{ "main": "./main.js", }', comment: '{ "main": "./main.js" // entry\n}', cut: '{ "main": "./main.js"',
    empty: '', list: '[]', text: '"main.js"', nothing: 'null',
  };
  for (const [name, content] of Object.entries(broken)) {
    pack(`broken-${name}`, content);
    await check(`broken-${name}`, 'ERR_INVALID_PACKAGE_CONFIG');
    await check(`broken-${name}/other.js`, 'ERR_INVALID_PACKAGE_CONFIG');
    await check(`./node_modules/broken-${name}/index.js`, 'ERR_INVALID_PACKAGE_CONFIG');
  }
  assert.throws(() => load('broken-comma'), { message: `Invalid package config ${path.join(root, 'node_modules/broken-comma/package.json')}.` });

  pack('marked', '\uFEFF{ "main": "./main.js" }');
  await check('marked', 'main');
  pack('marked-exports', '\uFEFF{ "exports": "./other.js" }');
  await check('marked-exports', 'other');

  for (const exports of [null, false, 5]) {
    pack(`open-${exports}`, { main: './main.js', exports });
    await check(`open-${exports}`, 'main');
    await check(`open-${exports}/other.js`, 'other');
  }

  pack('conditions', { exports: {
    './refused': { node: null, default: './main.js' },
    './inner': { node: { browser: './main.js' }, default: './other.js' },
    './list': [null, '../outside.js', { browser: './main.js' }, './other.js'],
    './gone': ['./gone.js', './main.js'],
    './files/*': './*.js',
    './files/main': null,
  } });
  for (const [name, expected] of Object.entries({
    refused: /NOT_FOUND|NOT_EXPORTED/, inner: 'other', list: 'other', gone: /NOT_FOUND/, 'files/other': 'other', 'files/main': /NOT_FOUND|NOT_EXPORTED/,
  })) {
    if (typeof expected === 'string') await check(`conditions/${name}`, expected);
    else assert.match(code(() => load(`conditions/${name}`)), expected, name);
  }

  write('project/package.json', '{ "type": "module", }');
  for (const [file, works] of Object.entries({ 'run.js': false, 'sub/run.js': false, 'run.mjs': true, 'run.cjs': true })) {
    const { stdout, stderr } = spawnSync(process.execPath, [write(`project/${file}`, 'console.log("ran");')], { encoding: 'utf8' });
    assert.strictEqual(stdout.includes('ran'), works, file);
    assert.strictEqual(stderr.includes('ERR_INVALID_PACKAGE_CONFIG'), !works, file);
  }
  console.log('ok');
})();
