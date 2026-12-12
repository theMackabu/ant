const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawn, spawnSync } = require('node:child_process');

const cwd = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-run-shell-')));
const env = { ...process.env, NO_COLOR: '1', HOME: cwd };
const options = { cwd, env, encoding: 'utf8', timeout: 10000 };

function run(args, input = '') {
  const result = spawnSync(process.execPath, ['run', ...args], { ...options, input });
  if (result.error) throw result.error;
  return result;
}

async function interrupt(name, signal, code) {
  const child = spawn(process.execPath, ['run', name], { cwd, env, stdio: ['ignore', 'pipe', 'pipe'] });
  let stdout = '';
  let stderr = '';
  let sent = false;
  child.stderr.on('data', data => { stderr += data; });
  child.stdout.on('data', data => {
    stdout += data;
    if (!sent && stdout.includes('ready\n')) {
      sent = true;
      child.kill(signal);
    }
  });
  const timer = setTimeout(() => child.kill('SIGKILL'), 3000);
  try {
    const status = await new Promise((resolve, reject) => {
      child.on('error', reject);
      child.on('close', (status, killedBy) => resolve(killedBy ?? status));
    });
    assert.strictEqual(status, code, stderr);
    assert.strictEqual(stdout, 'ready\n');
  } finally {
    clearTimeout(timer);
  }
}

function terminal() {
  const probe = String.raw`
import os, select, signal, sys, time

pid, master = os.forkpty()
if pid == 0:
    os.execv(sys.argv[1], [sys.argv[1], 'run', 'tty'])

output = bytearray()
deadline = time.monotonic() + 7
events = [(b'\r\nname? ', b'alice\n'), (b'\r\nhello alice\r\nchild-ready\r\n', b'\x03')]
while time.monotonic() < deadline:
    done, status = os.waitpid(pid, os.WNOHANG)
    if done:
        assert not events and os.waitstatus_to_exitcode(status) == -signal.SIGINT, (status, output)
        break
    if select.select([master], [], [], 0.05)[0]:
        try:
            output.extend(os.read(master, 4096))
        except OSError:
            continue
        if events and events[0][0] in output:
            os.write(master, events.pop(0)[1])
else:
    os.killpg(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    raise TimeoutError(output)
`;
  const result = spawnSync('python3', ['-c', probe, process.execPath], options);
  assert.strictEqual(result.status, 0, result.stderr);
}

async function main() {
  const scripts = {
    windows: 'echo "$npm_lifecycle_event"; echo %npm_lifecycle_event%',
    shim: 'ant-fixture',
    batch: 'cd "batch dir" && ./fixture.bat > result.txt; echo "$?"',
    identify: 'echo $$',
    literals: 'false && echo skipped || FOO=bar true && echo "two words" && echo',
    scoped: 'ANT_RUN_CHECK=temporary printenv ANT_RUN_CHECK && printenv ANT_RUN_CHECK',
    fallback: 'echo once && echo "$npm_package_name" && echo item{1,2}',
    partial: 'echo unreachable && if',
    failure: 'false && echo unreachable || exit 19',
    joined: 'echo left" right"',
    keyword: 'if true; then echo yes; fi',
    input: 'read -r first; echo "$first"; cat; echo diagnostic >&2',
    pipeline: 'FOO=bar env | grep "^FOO="; echo "$(printf nested)"; exit 17',
    args: 'printf "<%s>\\n"',
    metadata: 'echo "$npm_lifecycle_event $npm_package_name $npm_package_version"; pwd',
    redirect: 'echo written > output; cat output; echo after',
    invalid: 'if',
    interrupt: "sh -c 'echo ready; exec sleep 5'; echo unreachable",
    group: "sh -c 'echo ready; exec sleep 5' | cat; echo unreachable",
    trapped: "trap 'exit 42' TERM; sh -c 'echo ready; exec sleep 5'",
    tty: [
      'test -t 0 && [ -t 1 ] && [[ -t 2 ]] || exit 8',
      'test -t 1 > file && exit 9',
      'echo x | test -t 0 && exit 10',
      'read -rp "name? " name',
      'echo "hello $name"',
      "sh -c 'test -t 0 && test -t 1 && test -t 2 || exit 11; echo child-ready; exec sleep 10'",
      'exit 12',
    ].join('; '),
  };
  fs.writeFileSync(path.join(cwd, 'package.json'), JSON.stringify({ name: 'sample', version: '1.2.3', scripts }));
  const literalArgs = ['two words', '&&', '$HOME', '$(echo wrong)', 'a;b'];
  const literals = run(['literals', '--', ...literalArgs]);
  assert.strictEqual(literals.status, 0, literals.stderr);
  assert.strictEqual(literals.stdout, 'two words\n' + literalArgs.join(' ') + '\n');
  assert.strictEqual(run(['fallback']).stdout, 'once\nsample\nitem1 item2\n');
  const partial = run(['partial']);
  assert.strictEqual(partial.status, 2);
  assert.strictEqual(partial.stdout, '');
  assert.strictEqual(run(['joined']).stdout, 'left right\n');
  assert.strictEqual(run(['keyword']).stdout, 'yes\n');
  assert.strictEqual(run(['failure']).status, 19);

  const traced = { ...options, env: { ...env, ANT_DEBUG: 'dump/compile:trace' } };
  const direct = spawnSync(process.execPath, ['run', 'literals'], traced);
  const compiled = spawnSync(process.execPath, ['run', 'fallback'], traced);
  assert.strictEqual(direct.status, 0, direct.stderr);
  assert.strictEqual(compiled.status, 0, compiled.stderr);
  const asyncFunction = /\[compile\] start kind=function .*async=1/;
  assert.doesNotMatch(direct.stderr, asyncFunction);
  assert.match(compiled.stderr, asyncFunction);

  if (process.platform === 'win32') {
    for (const flags of [[], ['--if-present']]) {
      const result = run([...flags, 'windows']);
      assert.strictEqual(result.status, 0, result.stderr);
      assert.deepStrictEqual(result.stdout.trim().split(/\r?\n/), ['windows', '%npm_lifecycle_event%']);
    }
    const bin = path.join(cwd, 'node_modules', '.bin');
    fs.mkdirSync(bin, { recursive: true });
    fs.writeFileSync(path.join(bin, 'ant-fixture'), '#!/bin/sh\nexit 99\n');
    fs.writeFileSync(path.join(bin, 'ant-fixture.cmd'), `@echo off\r\n"${process.execPath}" args.cjs %*\r\n`);
    fs.writeFileSync(path.join(cwd, 'args.cjs'), 'console.log(JSON.stringify(process.argv.slice(2)))');
    const args = ['two words', 'a&b', '', 'a|b', '%PATH%', '$HOME'];
    const shim = run(['shim', '--', ...args]);
    assert.strictEqual(shim.status, 0, shim.stderr);
    assert.deepStrictEqual(JSON.parse(shim.stdout), args);
    const batch = path.join(cwd, 'batch dir');
    fs.mkdirSync(batch);
    fs.writeFileSync(path.join(batch, 'fixture.bat'), '@echo off\r\necho %npm_lifecycle_event%\r\nexit /b 7\r\n');
    const redirected = run(['batch']);
    assert.strictEqual(redirected.stdout.trim(), '7', redirected.stderr);
    assert.strictEqual(fs.readFileSync(path.join(batch, 'result.txt'), 'utf8').trim(), 'batch');
    return;
  }
  for (const flags of [[], ['--if-present']]) {
    const result = run([...flags, 'identify']);
    assert.strictEqual(result.status, 0, result.stderr);
    assert.strictEqual(result.stdout.trim(), String(result.pid));
  }
  env.ANT_RUN_CHECK = 'original';
  assert.strictEqual(run(['scoped']).stdout, 'temporary\noriginal\n');
  delete env.ANT_RUN_CHECK;
  const input = run(['input'], 'first line\nsecond line\n');
  assert.strictEqual(input.status, 0, input.stderr);
  assert.strictEqual(input.stdout, 'first line\nsecond line\n');
  assert.ok(input.stderr.endsWith('diagnostic\n'));
  const pipeline = run(['pipeline']);
  assert.strictEqual(pipeline.status, 17, pipeline.stderr);
  assert.strictEqual(pipeline.stdout, 'FOO=bar\nnested\n');
  const args = ['two words', "it's", '', '$HOME', '$(echo wrong)', '; echo wrong', '--flag'];
  assert.strictEqual(run(['args', '--', ...args]).stdout, args.map(arg => `<${arg}>\n`).join(''));
  assert.strictEqual(run(['metadata']).stdout, `metadata sample 1.2.3\n${cwd}\n`);
  assert.strictEqual(run(['redirect']).stdout, 'written\nafter\n');
  assert.strictEqual(run(['invalid']).status, 2);
  await interrupt('interrupt', 'SIGINT', 'SIGINT');
  await interrupt('group', 'SIGTERM', 'SIGTERM');
  await interrupt('trapped', 'SIGTERM', 42);
  terminal();
}

main().then(() => console.log('ant run shell integration passed')).finally(() => {
  fs.rmSync(cwd, { recursive: true, force: true });
});
