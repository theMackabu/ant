const assert = require('node:assert');
const http = require('node:http');
const { spawn, spawnSync } = require('node:child_process');

if (process.platform === 'win32') {
  console.log('skip on Windows');
  process.exit(0);
}

const program = "process.kill(process.pid, 'SIGSEGV'); setInterval(() => {}, 1000);";

function crash(port) {
  const started = Date.now();
  const env = { ...process.env, ANT_ENABLE_CRASH_REPORTING: '1', ANT_CRASH_REPORT_URL: `http://127.0.0.1:${port}` };
  delete env.ANT_NO_CRASH_HANDLER;
  const child = spawn(process.execPath, ['-e', program], { env, stdio: ['ignore', 'ignore', 'pipe'] });
  let output = '';
  child.stderr.on('data', (data) => { output += data; });
  return new Promise((resolve) => child.on('close', (code, signal) => resolve({ code, signal, output, took: Date.now() - started })));
}

function reporters() {
  const out = spawnSync('ps', ['-Ao', 'pid=,ppid=,command='], { encoding: 'utf8' }).stdout;
  return out.split('\n').map((line) => /^\s*(\d+)\s+(\d+)\s+(.*)$/.exec(line)).filter((m) => m && m[3].includes('__internal-crash-report') && m[3].includes(process.execPath)).map((m) => Number(m[1]));
}

function silentServer(onReport) {
  const server = http.createServer((request) => { request.resume(); onReport?.(); });
  return new Promise((resolve) => server.listen(0, '127.0.0.1', () => resolve(server)));
}

async function endsOnItsOwnCrash() {
  const before = new Set(reporters());
  const server = await silentServer(() => {
    for (const pid of reporters()) if (!before.has(pid)) process.kill(pid, 'SIGSEGV');
  });
  const result = await crash(server.address().port);
  server.closeAllConnections?.();
  server.close();
  assert.ok(result.signal, `the program ended with ${result.code}`);
  assert.ok(result.took < 6000, `a reporter that crashes took ${result.took} ms to end`);
}

async function endsWithoutAnswer() {
  const before = new Set(reporters());
  const server = await silentServer();
  const result = await crash(server.address().port);
  server.closeAllConnections?.();
  server.close();
  assert.ok(result.signal, `the program ended with ${result.code}`);
  assert.ok(result.took < 20000, `a reporter without an answer took ${result.took} ms to end`);
  assert.match(result.output, /upload timed out/);
  assert.deepStrictEqual(reporters().filter((pid) => !before.has(pid)), []);
}

(async () => {
  await endsOnItsOwnCrash();
  await endsWithoutAnswer();
  console.log('crash reporter ends');
  process.exit(0);
})();
