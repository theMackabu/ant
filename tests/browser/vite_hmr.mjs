// Runs a Vite dev server on Ant, opens it in headless Chrome, and checks that edits arrive over
// the hot reload WebSocket without reloading the page.
//
//   cd tests/browser/vite-hmr && ant install && cd -
//   ./build/ant tests/browser/vite_hmr.mjs
//
// CHROME sets the browser. ANT_TEST_BIN sets the runtime that Vite runs on. BROWSER_TEST_OUT
// sets a directory for a screenshot and logs when the test fails.

import assert from 'node:assert';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const project = fileURLToPath(new URL('./vite-hmr', import.meta.url));
const runtime = path.resolve(process.env.ANT_TEST_BIN || process.execPath);
// longer than the server's keep-alive timeout, which must not apply to the WebSocket
const IDLE_MS = 6000;
// a broken page can report the same error thousands of times
const MAX_EVENTS = 100;

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

function findChrome() {
  if (process.env.CHROME) return process.env.CHROME;
  const names = ['google-chrome-stable', 'google-chrome', 'chromium', 'chromium-browser'];
  for (const dir of (process.env.PATH || '').split(path.delimiter)) {
    for (const name of names) {
      const candidate = path.join(dir, name);
      if (fs.existsSync(candidate)) return candidate;
    }
  }
  const mac = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
  if (fs.existsSync(mac)) return mac;
  throw new Error('Chrome not found: set CHROME to its path');
}

async function until(what, timeoutMs, check) {
  const deadline = Date.now() + timeoutMs;
  let last;
  while (Date.now() < deadline) {
    try {
      const value = await check();
      if (value) return value;
    } catch (error) {
      if (error.fatal) throw error;
      last = error;
    }
    await sleep(50);
  }
  throw new Error(`timed out waiting for ${what}${last ? `: ${last.message}` : ''}`);
}

function freePort() {
  return new Promise((resolve, reject) => {
    const server = net.createServer();
    server.on('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      server.close(() => resolve(port));
    });
  });
}

function start(command, args, options) {
  const child = spawn(command, args, options);
  const proc = { child, output: '', exited: false };
  child.stdout.on('data', chunk => { proc.output += chunk; });
  child.stderr.on('data', chunk => { proc.output += chunk; });
  child.on('error', error => { proc.output += `\n${error.message}`; proc.exited = true; });
  proc.done = new Promise(resolve => child.on('exit', (code, signal) => {
    proc.output += `\n[exit ${code ?? signal}]`;
    proc.exited = true;
    resolve();
  }));
  return proc;
}

function assertRunning(proc, name) {
  if (!proc.exited) return;
  throw Object.assign(new Error(`${name} exited early`), { fatal: true });
}

async function connectPage(debugPort, events) {
  const targets = await (await fetch(`http://127.0.0.1:${debugPort}/json`)).json();
  const socket = new WebSocket(targets.find(target => target.type === 'page').webSocketDebuggerUrl);
  const pending = new Map();
  let nextId = 0;

  await new Promise((resolve, reject) => {
    socket.onopen = resolve;
    socket.onerror = () => reject(new Error('could not connect to Chrome'));
  });

  const record = event => {
    if (events.length < MAX_EVENTS) events.push(event.slice(0, 500));
  };

  socket.onmessage = ({ data }) => {
    const { id, result, error, method, params } = JSON.parse(data);
    if (id) {
      const { resolve, reject } = pending.get(id);
      pending.delete(id);
      if (error) reject(new Error(error.message));
      else resolve(result);
    } else if (method === 'Network.webSocketHandshakeResponseReceived') {
      record(`handshake ${params.response.status}`);
    } else if (method === 'Network.webSocketFrameReceived') {
      record(`frame ${params.response.payloadData}`);
    } else if (method === 'Network.webSocketClosed') {
      record('closed');
    } else if (method === 'Runtime.exceptionThrown') {
      record(`page error ${params.exceptionDetails.exception?.description ?? params.exceptionDetails.text}`);
    }
  };

  const send = (method, params = {}) => new Promise((resolve, reject) => {
    const id = ++nextId;
    pending.set(id, { resolve, reject });
    socket.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async expression => {
    const { result, exceptionDetails } = await send('Runtime.evaluate', { expression, returnByValue: true });
    if (exceptionDetails) throw new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
    return result.value;
  };

  return { send, evaluate, close: () => socket.close() };
}

if (!fs.existsSync(path.join(project, 'node_modules'))) {
  console.error('dependencies are missing: run "ant install" in tests/browser/vite-hmr');
  process.exit(2);
}

const temp = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-vite-hmr-')));
const site = path.join(temp, 'site');
const events = [];
let vite, chrome, page;
let failure = null;

try {
  // the test edits source files, so it works on a copy
  fs.cpSync(project, site, { recursive: true });
  const port = await freePort();
  const url = `http://127.0.0.1:${port}/`;

  vite = start(
    runtime,
    ['node_modules/vite/bin/vite.js', '--host', '127.0.0.1', '--port', String(port), '--strictPort'],
    { cwd: site }
  );
  await until('the Vite server', 60000, async () => {
    assertRunning(vite, 'Vite');
    return (await fetch(url)).ok;
  });

  chrome = start(findChrome(), [
    '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${path.join(temp, 'profile')}`,
    '--no-first-run', '--no-default-browser-check', '--disable-background-networking', 'about:blank'
  ]);
  const debugPort = await until('Chrome', 30000, () => {
    assertRunning(chrome, 'Chrome');
    return /DevTools listening on ws:\/\/[^:]+:(\d+)/.exec(chrome.output)?.[1];
  });

  page = await connectPage(debugPort, events);
  await page.send('Network.enable');
  await page.send('Runtime.enable');
  await page.send('Page.enable');
  await page.send('Page.navigate', { url });

  const showsEdit = n => page.evaluate(`document.querySelector('#probe')?.textContent === 'edit ${n}'`);
  await until('the page to render', 30000, () => showsEdit(0));
  await until('the hot reload socket', 15000, () => events.some(event => event.includes('"connected"')));
  assert.ok(events.includes('handshake 101'), 'the WebSocket upgrade must succeed');

  // a full reload would lose this
  await page.evaluate('window.sameDocument = true');
  for (const [n, idle] of [[1, 0], [2, 0], [3, IDLE_MS]]) {
    await sleep(idle);
    fs.writeFileSync(path.join(site, 'src/App.svelte'), `<h1 id="probe">edit ${n}</h1>\n`);
    await until(`edit ${n} to appear`, 15000, () => showsEdit(n));
    assert.strictEqual(await page.evaluate('window.sameDocument'), true, `edit ${n} must not reload the page`);
  }

  assert.ok(!events.includes('closed'), 'the hot reload socket must stay open');
  assert.deepStrictEqual(events.filter(event => event.startsWith('page error')), []);
} catch (error) {
  failure = error;
}

if (failure) {
  const report = [
    failure.stack, '--- page events', ...events,
    '--- Vite', vite?.output.slice(-20000) ?? 'not started',
    '--- Chrome', chrome?.output.slice(-5000) ?? 'not started'
  ].join('\n');
  console.error(report);

  if (process.env.BROWSER_TEST_OUT) {
    fs.mkdirSync(process.env.BROWSER_TEST_OUT, { recursive: true });
    fs.writeFileSync(path.join(process.env.BROWSER_TEST_OUT, 'vite-hmr.log'), report);
    const shot = await Promise.race([page?.send('Page.captureScreenshot').catch(() => null), sleep(5000)]);
    if (shot) fs.writeFileSync(path.join(process.env.BROWSER_TEST_OUT, 'vite-hmr.png'), Buffer.from(shot.data, 'base64'));
  }
}

page?.close();
for (const proc of [chrome, vite]) {
  if (!proc || proc.exited) continue;
  proc.child.kill();
  await Promise.race([proc.done, sleep(3000)]);
  if (!proc.exited) proc.child.kill('SIGKILL');
}
fs.rmSync(temp, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });

if (!failure) console.log('PASS: Vite hot reload in Chrome');
process.exit(failure ? 1 : 0);
