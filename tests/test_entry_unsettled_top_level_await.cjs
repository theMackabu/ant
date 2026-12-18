const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");

const root = fs.mkdtempSync(path.join(os.tmpdir(), "ant-unsettled-tla-"));

function run(source, options = {}) {
  const file = path.join(root, "entry.mjs");
  fs.writeFileSync(file, source);
  const args = options.eval ? ["--input-type=module", "-e", source] : [file];
  const result = spawnSync(process.execPath, args, { encoding: "utf8", timeout: 5000 });
  if (result.error) throw result.error;
  return result;
}

try {
  for (const evalMode of [false, true]) {
    const options = { eval: evalMode };
    const pending = run("await new Promise(() => {});", options);
    assert.equal(pending.status, 13);
    assert.match(pending.stderr, /unsettled top-level await/i);
    assert.equal(pending.stdout, "");

    const explicit = run("process.exitCode = 7; await new Promise(() => {});", options);
    assert.equal(explicit.status, 7);

    const explicitZero = run("process.exitCode = 0; await new Promise(() => {});", options);
    assert.equal(explicitZero.status, 13);

    const exitEvent = run("process.on('exit', code => console.log('exit:' + code)); await new Promise(() => {});", options);
    assert.equal(exitEvent.status, 13);
    assert.equal(exitEvent.stdout, "exit:13\n");

    const exited = run("process.exit(9); await new Promise(() => {});", options);
    assert.equal(exited.status, 9);

    const resolved = run("await new Promise(resolve => setTimeout(resolve, 0)); console.log('done');", options);
    assert.equal(resolved.status, 0);
    assert.equal(resolved.stdout, "done\n");

    const beforeExit = run("let resolve; const wait = new Promise(r => { resolve = r; }); process.once('beforeExit', () => setTimeout(resolve, 0)); await wait; console.log('resumed');", options);
    assert.equal(beforeExit.status, 0);
    assert.equal(beforeExit.stdout, "resumed\n");

    const unused = run("new Promise(() => {}); console.log('unused');", options);
    assert.equal(unused.status, 0);
    assert.equal(unused.stdout, "unused\n");
  }

  fs.writeFileSync(path.join(root, "child.mjs"), "await new Promise(() => {});");
  const dependency = run("import './child.mjs';");
  assert.equal(dependency.status, 13);
  assert.match(dependency.stderr, /unsettled top-level await/i);

  const pendingExport = run("export default await new Promise(() => {});");
  assert.equal(pendingExport.status, 13);
  assert.match(pendingExport.stderr, /unsettled top-level await/i);

  const detected = spawnSync(process.execPath, ["-e", "await new Promise(() => {});"], {
    encoding: "utf8",
    timeout: 5000,
  });
  if (detected.error) throw detected.error;
  assert.equal(detected.status, 13);
  assert.match(detected.stderr, /unsettled top-level await/i);
} finally {
  fs.rmSync(root, { recursive: true, force: true });
}

console.log("unsettled top-level await exit status ok");
