const assert = require('node:assert');
const { AsyncLocalStorage, AsyncResource } = require('node:async_hooks');
const { spawn } = require('node:child_process');
const fs = require('node:fs');
const http = require('node:http');
const net = require('node:net');
const os = require('node:os');
const path = require('node:path');
const { Readable, Writable } = require('node:stream');
const vm = require('node:vm');
const { BroadcastChannel, MessageChannel, Worker } = require('node:worker_threads');

const host = '127.0.0.1';
const storage = new AsyncLocalStorage();
const seen = [];

const store = () => String(storage.getStore());
const finish = () => {
  console.log(seen.join(' '));
  process.exit(0);
};
const hit = () => {
  seen.push(store());
  finish();
};

const get = (url) => `GET ${url} HTTP/1.1\r\nHost: a\r\n\r\n`;
const post = (url) => `POST ${url} HTTP/1.1\r\nHost: a\r\nContent-Length: 4\r\n\r\n`;
const upgrade = 'GET /2 HTTP/1.1\r\nHost: a\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n';

function send(server, packets) {
  server.listen(0, host, () => {
    const client = net.connect(server.address().port, host, () => {
      packets.forEach((packet, i) => setTimeout(() => client.write(packet), i * 60));
      setTimeout(finish, packets.length * 60 + 150);
    });
    client.on('data', () => {});
    client.on('error', () => {});
  });
}

function throwingServer(respond) {
  process.on('uncaughtException', () => seen.push(store()));
  return http.createServer((req, res) => {
    storage.enterWith('user' + req.url);
    if (req.url === '/b') throw new Error('expected');
    respond(res);
  });
}

const startup = {
  signal() {
    process.on('SIGUSR2', hit);
    setTimeout(() => process.kill(process.pid, 'SIGUSR2'), 30);
  },
  worker() {
    new Worker("require('node:worker_threads').parentPort.postMessage(1)", { eval: true }).on('message', hit);
  },
  messagePort() {
    const { port1, port2 } = new MessageChannel();
    port1.on('message', hit);
    port2.postMessage(1);
  },
  broadcastChannel() {
    const receiver = new BroadcastChannel('survival');
    receiver.onmessage = hit;
    new BroadcastChannel('survival').postMessage(1);
  },
  abortTimeout() {
    AbortSignal.timeout(20).addEventListener('abort', hit);
    setTimeout(() => {}, 500);
  },
  watchFile() {
    const file = path.join(os.tmpdir(), 'ant-survival-' + process.pid);
    fs.writeFileSync(file, 'a');
    fs.watchFile(file, { interval: 20 }, () => {
      fs.unwatchFile(file);
      fs.unlinkSync(file);
      hit();
    });
    setTimeout(() => fs.writeFileSync(file, 'abcd'), 100);
  },
  readline() {
    require('node:readline').createInterface({ input: process.stdin }).on('line', hit);
  },
  repeatedMessages() {
    const { port1, port2 } = new MessageChannel();
    port1.on('message', () => {
      seen.push(store());
      storage.enterWith('dirty');
      if (seen.length === 3) finish();
      else port2.postMessage(1);
    });
    port2.postMessage(1);
  },
};

const cases = {
  portListeners: ['first', () => {
    const { port1, port2 } = new MessageChannel();
    port1.on('message', () => storage.enterWith('first'));
    port1.on('message', hit);
    port2.postMessage(1);
  }],
  portListenerOrder: ['one two micro', () => {
    const { port1, port2 } = new MessageChannel();
    port1.on('message', () => {
      seen.push('one');
      Promise.resolve().then(() => seen.push('micro'));
    });
    port1.on('message', () => {
      seen.push('two');
      setTimeout(finish, 5);
    });
    port2.postMessage(1);
  }],
  finishClose: ['finish', () => {
    const stream = new Writable({ write(chunk, encoding, done) { done(); } });
    stream.on('finish', () => storage.enterWith('finish'));
    stream.on('close', hit);
    stream.end('x');
  }],
  endClose: ['end', () => {
    const stream = Readable.from(['a']);
    stream.on('data', () => {});
    stream.on('end', () => storage.enterWith('end'));
    stream.on('close', hit);
  }],
  openReady: ['open', () => {
    const stream = fs.createReadStream(__filename);
    stream.on('open', () => storage.enterWith('open'));
    stream.on('ready', hit);
  }],
  exitClose: ['exit', () => {
    const child = spawn(process.execPath, ['--version'], { stdio: 'ignore' });
    child.on('exit', () => storage.enterWith('exit'));
    child.on('close', hit);
  }],
  bindThrow: ['outer', () => {
    process.on('uncaughtException', hit);
    const bound = storage.run('bound', () => AsyncResource.bind(() => { throw new Error('expected'); }));
    storage.run('outer', () => setTimeout(bound, 5));
  }],
  snapshotThrow: ['outer', () => {
    process.on('uncaughtException', hit);
    const snapshot = storage.run('snapshot', () => AsyncLocalStorage.snapshot());
    storage.run('outer', () => setTimeout(snapshot, 5, () => { throw new Error('expected'); }));
  }],
  enterThrow: ['entered', () => {
    process.on('uncaughtException', hit);
    setTimeout(() => {
      storage.enterWith('entered');
      throw new Error('expected');
    }, 5);
  }],
  vmAfterEvaluate: ['ctx', () => {
    const context = vm.createContext({ log: hit }, { microtaskMode: 'afterEvaluate' });
    const script = new vm.Script('Promise.resolve().then(() => ({ then(done) { log(); done(); } })); 0');
    storage.run('ctx', () => setTimeout(script.runInContext.bind(script, context)));
  }],
  pipelinedThrow: ['user/b', () => {
    send(throwingServer((res) => res.end('x')), [get('/a') + get('/b')]);
  }],
  pipelinedThrowAsync: ['user/b', () => {
    send(throwingServer((res) => setTimeout(() => res.end('x'), 5)), [get('/a') + get('/b')]);
  }],
  pipelinedBodyEvents: ['clean', () => {
    const events = [];
    const server = http.createServer((req, res) => {
      storage.enterWith('user' + req.url);
      if (req.url === '/a') return res.end('x');
      req.on('readable', () => {
        events.push(store());
        while (req.read());
      });
      req.on('end', () => {
        events.push(store());
        seen.push(events.includes('user/a') ? 'leaked' : 'clean');
        res.end('x');
      });
    });
    send(server, [get('/a') + post('/b') + 'abcd']);
  }],
  requestAfterBody: ['undefined undefined undefined', () => {
    const server = http.createServer((req, res) => {
      seen.push(store());
      if (req.url !== '/1') return res.end('x');
      req.on('data', () => {
        storage.enterWith('leak');
        res.end('x');
      });
    });
    send(server, [post('/1'), 'abcd' + get('/2') + get('/3')]);
  }],
  clientErrorAfterRequest: ['undefined', () => {
    const server = http.createServer((req, res) => {
      storage.enterWith('leak');
      res.end('x');
    });
    server.on('clientError', (error, socket) => {
      seen.push(store());
      socket.destroy();
    });
    send(server, [get('/1') + 'BAD\x00\r\n\r\n']);
  }],
  upgradeAfterRequest: ['undefined', () => {
    const server = http.createServer((req, res) => {
      storage.enterWith('leak');
      res.end('x');
    });
    server.on('upgrade', (req, socket) => {
      seen.push(store());
      socket.destroy();
    });
    send(server, [get('/1') + upgrade]);
  }],
};

for (const [name, start] of Object.entries(startup)) {
  cases['startup:' + name] = [name === 'repeatedMessages' ? 'root root root' : 'root', () => {
    storage.enterWith('root');
    start();
  }];
}

function runCase(name) {
  return new Promise((resolve) => {
    const child = spawn(process.execPath, [__filename, name], { stdio: ['pipe', 'pipe', 'pipe'] });
    let stdout = '';
    let stderr = '';
    child.stdin.on('error', () => {});
    child.stdin.end('line\n');
    child.stdout.on('data', (chunk) => { stdout += chunk; });
    child.stderr.on('data', (chunk) => { stderr += chunk; });
    child.on('close', () => resolve({ name, actual: stdout.trim() || stderr.trim() }));
  });
}

async function main() {
  const names = Object.keys(cases);
  const results = [];
  for (let i = 0; i < names.length; i += 6) results.push(...await Promise.all(names.slice(i, i + 6).map(runCase)));
  const actual = Object.fromEntries(results.map((result) => [result.name, result.actual]));
  const expected = Object.fromEntries(names.map((name) => [name, cases[name][0]]));
  assert.deepStrictEqual(actual, expected);
  console.log('ok');
}

if (process.argv[2]) {
  setTimeout(() => {
    seen.push('timeout');
    finish();
  }, 5000);
  cases[process.argv[2]][1]();
} else main();
