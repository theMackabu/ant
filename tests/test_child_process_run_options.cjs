const assert = require('node:assert');
const { exec, execFile, fork, spawn, spawnSync } = require('node:child_process');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { promisify } = require('node:util');

if (process.platform === 'win32') {
  console.log('skip on Windows');
  process.exit(0);
}

const started = Date.now();
const run = (start, ...args) => new Promise((resolve) => {
  start(...args, (error, stdout, stderr) => resolve({ error, stdout, stderr }));
});
const ended = (child) => new Promise((resolve) => {
  const errors = [];
  child.on('error', (error) => errors.push(error.name));
  child.on('close', (code, signal) => resolve({ code, signal, killed: child.killed, errors }));
});
const sleep = ['sleep', ['5']];

async function limits() {
  for (const [start, ...args] of [[exec, 'sleep 5'], [execFile, ...sleep], [exec, 'sleep 5; echo late']]) {
    const { error } = await run(start, ...args, { timeout: 50 });
    assert.deepStrictEqual([error.killed, error.signal, error.code], [true, 'SIGTERM', null], args[0]);
  }
  assert.strictEqual((await run(exec, 'sleep 5', { timeout: 50, killSignal: 'SIGKILL' })).error.signal, 'SIGKILL');
  assert.strictEqual((await run(exec, 'sleep 5 & echo started', { timeout: 200 })).stdout, 'started\n');
  assert.strictEqual((await run(exec, 'echo done', { timeout: 60000 })).stdout, 'done\n');
  assert.deepStrictEqual(await ended(spawn(...sleep, { timeout: 50, killSignal: 'SIGINT' })), { code: null, signal: 'SIGINT', killed: true, errors: [] });

  for (const stream of ['stdout', 'stderr']) {
    const result = await run(exec, `printf 'abcdef' ${stream === 'stderr' ? '>&2' : ''}; sleep 5`, { maxBuffer: 4 });
    assert.ok(result.error instanceof RangeError);
    assert.deepStrictEqual([result.error.code, result.error.message, result[stream]], ['ERR_CHILD_PROCESS_STDIO_MAXBUFFER', `${stream} maxBuffer length exceeded`, 'abcd']);
  }
  assert.strictEqual((await run(exec, 'printf abcd', { maxBuffer: 4 })).stdout, 'abcd');
  assert.strictEqual((await run(exec, 'head -c 1048577 /dev/zero')).error.code, 'ERR_CHILD_PROCESS_STDIO_MAXBUFFER');
  assert.strictEqual((await run(exec, 'head -c 1048577 /dev/zero', { maxBuffer: Infinity })).stdout.length, 1048577);
}

async function aborts() {
  const reason = new Error('stop'), aborted = AbortSignal.abort(reason);
  for (const signal of [aborted, AbortSignal.timeout(30)]) {
    const { error } = await run(exec, 'sleep 5', { signal });
    assert.deepStrictEqual([error.name, error.code, error.cause], ['AbortError', 'ABORT_ERR', signal.reason]);
  }
  assert.deepStrictEqual(await ended(spawn(...sleep, { signal: aborted })), { code: null, signal: 'SIGTERM', killed: true, errors: ['AbortError'] });
  if (globalThis.Ant) await assert.rejects(exec('sleep 5', { signal: aborted }), { name: 'AbortError', cause: reason });

  const controller = new AbortController(), promise = promisify(exec)('echo finished', { signal: controller.signal });
  assert.strictEqual(typeof promise.child.pid, 'number');
  assert.strictEqual((await promise).stdout, 'finished\n');
  controller.abort();
}

async function starting() {
  const directory = path.dirname(__filename), url = pathToFileURL(directory);
  for (const cwd of [directory, url]) {
    assert.strictEqual((await run(exec, 'pwd', { cwd })).stdout.trim(), directory);
    assert.strictEqual(spawnSync('pwd', { cwd }).stdout.toString().trim(), directory);
  }
  assert.strictEqual((await run(exec, 'echo $0', { shell: '/bin/bash' })).stdout, '/bin/bash\n');
  assert.strictEqual(spawnSync('sh', ['-c', 'echo $0'], { argv0: 'renamed' }).stdout.toString(), 'renamed\n');
  assert.strictEqual((await run(exec, 'echo $OWN$INHERITED', { env: Object.assign(Object.create({ INHERITED: 'b' }), { OWN: 'a' }) })).stdout, 'ab\n');
  if (process.getuid() !== 0) assert.throws(() => spawn('true', [], { uid: 0 }), { code: 'EPERM', syscall: 'spawn' });
  assert.strictEqual((await run(execFile, 'id', ['-u'], { uid: process.getuid() })).stdout.trim(), String(process.getuid()));

  const child = spawn(...sleep);
  assert.throws(() => child.kill('SIGNOPE'), { code: 'ERR_UNKNOWN_SIGNAL' });
  child.kill('SIGUSR1');
  assert.strictEqual((await ended(child)).signal, 'SIGUSR1');
}

function checks() {
  const wrong = {
    timeout: ['x', -1, 1.5], killSignal: ['SIGNOPE', 0, {}], cwd: [5, {}], uid: ['x', 1.5], gid: ['x'], argv0: [5], signal: [5, {}, null],
    env: [{ A: Symbol('a') }, { A: 'a\0b' }],
  };
  const starts = {
    spawn: (options) => spawn('true', [], options),
    fork: (options) => fork(__filename, [], options),
    exec: (options) => exec('true', options, () => {}),
    execFile: (options) => execFile('true', options, () => {}),
    spawnSync: (options) => spawnSync('true', [], options),
  };
  for (const [name, start] of Object.entries(starts)) {
    for (const [option, values] of Object.entries(wrong)) for (const value of values) {
      if (name === 'spawnSync' && option === 'signal') continue;
      assert.throws(() => start({ [option]: value }), /TypeError|RangeError/, `${name} ${option}`);
      assert.throws(() => start({ get [option]() { throw new EvalError(option); } }), EvalError, `${name} ${option}`);
    }
  }
  for (const value of ['x', -1, NaN]) assert.throws(() => exec('true', { maxBuffer: value }, () => {}), /maxBuffer/);
  for (const value of [5, {}]) assert.throws(() => spawn('true', [], { shell: value }), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => spawn('true', [], { detached: 'yes' }), { code: 'ERR_INVALID_ARG_TYPE' });
}

checks();
Promise.all([limits(), aborts(), starting()]).then(() => {
  process.on('exit', () => assert.ok(Date.now() - started < 4500, 'a finished command keeps no timer'));
  console.log('ok');
});
