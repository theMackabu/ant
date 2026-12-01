const { spawnSync } = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

function fail(message) {
  throw new Error(message);
}

function resolveExecutable(execPath) {
  if (path.isAbsolute(execPath)) return execPath;

  const localPath = path.resolve(execPath);
  if (fs.existsSync(localPath)) return localPath;

  for (const dir of (process.env.PATH || '').split(path.delimiter)) {
    if (!dir) continue;
    const candidate = path.join(dir, execPath);
    if (fs.existsSync(candidate)) return candidate;
  }

  return execPath;
}

const lines = [
  'const res = await Promise.reject(new TypeError("boom"));',
  'console.log("U1=" + res)',
  'const res = 5;',
  'console.log("R1=" + res)',
  'let w = (() => { throw new Error("sync") })();',
  'let w = 2;',
  'console.log("R2=" + w)',
  'const [a1, b1] = null;',
  'a1 = 1',
  'console.log("U2=" + a1 + b1)',
  'let a1 = 3, b1 = 4;',
  'console.log("R3=" + (a1 + b1))',
  'class K extends nope {}',
  'class K {}',
  'console.log("R4=" + typeof K)',
  'let w = 9;',
  'const q = await zz.blob();',
  'if (false) await 1; 41 + 1',
  'console.log("REPL" + "_DONE")',
  '.exit',
];

function runInPty() {
  const script = `
import os, select, signal, sys, time

exec_path = sys.argv[1]
lines = sys.argv[2:]
pid, master = os.forkpty()

if pid == 0:
    os.execv(exec_path, [exec_path])

buf = bytearray()
sent = False
exit_code = None
deadline = time.time() + 20.0

while time.time() < deadline:
    done, status = os.waitpid(pid, os.WNOHANG)
    if done == pid:
        exit_code = os.waitstatus_to_exitcode(status)
        break

    r, _, _ = select.select([master], [], [], 0.1)
    if master not in r:
        continue

    try:
        chunk = os.read(master, 4096)
    except OSError:
        break

    if not chunk:
        break

    buf.extend(chunk)
    if (not sent) and b'Welcome' in buf:
        for line in lines:
            os.write(master, line.encode() + b'\\r')
        sent = True

if exit_code is None:
    os.kill(pid, signal.SIGKILL)
    _, status = os.waitpid(pid, 0)
    exit_code = os.waitstatus_to_exitcode(status)

while True:
    r, _, _ = select.select([master], [], [], 0.05)
    if master not in r:
        break
    try:
        chunk = os.read(master, 4096)
    except OSError:
        break
    if not chunk:
        break
    buf.extend(chunk)

sys.stdout.buffer.write(bytes(buf))
sys.exit(exit_code)
`;

  if (process.platform === 'win32') {
    console.log('skipping repl failed declaration tty test on win32');
    process.exit(0);
  }

  const home = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-repl-'));
  try {
    return spawnSync('python3', ['-c', script, resolveExecutable(process.execPath), ...lines], {
      encoding: 'utf8',
      timeout: 25000,
      env: { ...process.env, HOME: home, XDG_STATE_HOME: home },
    });
  } finally {
    fs.rmSync(home, { recursive: true, force: true });
  }
}

const result = runInPty();

if (result.error && result.error.code === 'ENOENT') {
  console.log('skipping repl failed declaration tty test because `python3` is unavailable');
  process.exit(0);
}

if (result.error) throw result.error;

const raw = `${result.stdout || ''}${result.stderr || ''}`;
const output = raw.replace(/\x1b\[[0-9;?]*[A-Za-z]/g, '').replace(/\r/g, '\n');

if (result.status !== 0) {
  fail(`repl exited ${result.status}\n${output}`);
}

for (const marker of ['U1=undefined', 'U2=1undefined', 'R1=5', 'R2=2', 'R3=7', 'R4=function', 'REPL_DONE']) {
  if (!output.includes(marker)) fail(`expected ${marker} in output\n${output}`);
}

const redeclared = output.split("has already been declared").length - 1;
if (redeclared !== 1) {
  fail(`expected only the initialized binding to reject redeclaration, saw ${redeclared}\n${output}`);
}

if (!output.includes("Identifier 'w' has already been declared")) {
  fail(`expected redeclaring an initialized binding to stay an error\n${output}`);
}

if (output.includes('Uncaught (in promise)') || output.includes('<rejected>')) {
  fail(`a throw before the first await was reported as a rejected promise\n${output}`);
}

if (!/^42$/m.test(output)) {
  fail(`expected a chunk that never suspends to print its value\n${output}`);
}

console.log('repl failed declaration test passed');
