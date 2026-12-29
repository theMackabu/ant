const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createRequire } = require('node:module');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-file-names-')));
const put = (file, text) => {
  fs.mkdirSync(path.dirname(path.join(root, file)), { recursive: true });
  fs.writeFileSync(path.join(root, file), text ?? (/\.(mjs|ts)$/.test(file) ? `export const tag = '${file}';` : file.endsWith('.json') ? `{ "tag": "${file}" }` : `exports.tag = '${file}';`));
};

async function main() {
  for (const name of ['server.node', 'data.json', 'mod.mjs', 'mod.cjs', 'x.js', 'y.ts', 'q.node.node', 'v1.2', 'page.css', 'plain']) {
    const id = name.replaceAll('.', '-');
    put(`${id}/one/${name}.js`); put(`${id}/one/${name}.json`); put(`${id}/one/${name}/index.js`); put(`${id}/one/${name}.mjs`);
    put(`${id}/two/${name}.json`); put(`${id}/two/${name}/index.js`); put(`${id}/two/${name}.mjs`);
    put(`${id}/three/${name}/index.js`); put(`${id}/three/${name}/index.mjs`); put(`${id}/three/${name}/index.json`);
  }
  put('folder/package.json', '{ "main": "./lib/start" }'); put('folder/lib/start.js'); put('folder/index.js');
  put('gone/package.json', '{ "main": "missing" }'); put('gone/index.js');
  put('both.js'); put('both/index.js');
  put('exact.json'); put('exact.json.js');
  put('other/package.json', '{ "main": "lib" }'); put('other/lib.mjs'); put('other/index.js');
  put('strict.js.js'); put('strict.json/index.js'); put('probe.mjs', 'export const load = (specifier) => import(specifier);');
  put('source.ts'); put('typed/pair.ts'); put('typed/pair.js');
  put('node_modules/p1/package.json', '{ "main": "server.node" }'); put('node_modules/p1/server.node.js'); put('node_modules/p1/client.json.js'); put('node_modules/p1/deep/data.json'); put('node_modules/p1/deep/data.mjs');
  put('node_modules/p2/package.json', '{ "main": "lib" }'); put('node_modules/p2/lib/index.js'); put('node_modules/p2/lib.mjs');
  put('node_modules/p3/package.json', '{ "exports": { "./a": "./a.node" } }'); put('node_modules/p3/a.node.js');
  put('node_modules/single.js'); put('node_modules/dotted.js.js'); put('inner/deeper/empty.js', '');

  for (const importer of ['from.js', 'from.cjs', 'from.mjs', 'inner/deeper/from.js']) {
    const load = createRequire(path.join(root, importer)), up = importer.startsWith('inner') ? '../../' : './';
    const check = (specifier, file) => {
      assert.strictEqual(load.resolve(specifier), path.join(root, file), `${importer}: ${specifier}`);
      assert.strictEqual(load(specifier).tag, file, `${importer}: ${specifier}`);
    };
    for (const name of ['server.node', 'data.json', 'mod.mjs', 'mod.cjs', 'x.js', 'y.ts', 'q.node.node', 'v1.2', 'page.css', 'plain']) {
      const id = name.replaceAll('.', '-');
      check(`${up}${id}/one/${name}`, `${id}/one/${name}.js`);
      check(`${up}${id}/two/${name}`, `${id}/two/${name}.json`);
      check(`${up}${id}/three/${name}`, `${id}/three/${name}/index.js`);
      check(path.join(root, id, 'one', name), `${id}/one/${name}.js`);
    }
    check(`${up}folder`, 'folder/lib/start.js');
    check(`${up}folder/`, 'folder/lib/start.js');
    check(`${up}gone`, 'gone/index.js');
    check(`${up}other`, 'other/index.js');
    check(`${up}both`, 'both.js');
    check(`${up}both/`, 'both/index.js');
    check(`${up}exact.json`, 'exact.json');
    check('p1', 'node_modules/p1/server.node.js');
    check('p1/client.json', 'node_modules/p1/client.json.js');
    check('p1/deep/data', 'node_modules/p1/deep/data.json');
    check('p2', 'node_modules/p2/lib/index.js');
    check('single', 'node_modules/single.js');
    check('dotted.js', 'node_modules/dotted.js.js');
    assert.throws(() => load.resolve('p3/a'), `${importer}: exports name exact files`);
    assert.throws(() => load.resolve(`${up}nothing.js`), { code: 'MODULE_NOT_FOUND' });
  }
  if (typeof Ant !== 'undefined') {
    assert.strictEqual(createRequire(path.join(root, 'from.js')).resolve('./source'), path.join(root, 'source.ts'));
    assert.strictEqual(createRequire(path.join(root, 'typed/from.ts')).resolve('./pair'), path.join(root, 'typed/pair.ts'));
  }

  const { load } = await import(pathToFileURL(path.join(root, 'probe.mjs')));
  for (const specifier of ['./strict.js', './strict.json']) await assert.rejects(load(specifier), undefined, `import ${specifier}`);
  console.log('ok');
}

main().finally(() => fs.rmSync(root, { recursive: true, force: true }));
