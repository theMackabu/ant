const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const fs = require('node:fs');
const http = require('node:http');
const https = require('node:https');
const net = require('node:net');
const path = require('node:path');
const { Duplex } = require('node:stream');
const tls = require('node:tls');

const once = (emitter, event) => new Promise(resolve => emitter.once(event, resolve));
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const tlsFixture = name => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));

function listen(server) {
  return new Promise(resolve => server.listen(0, '127.0.0.1', () => resolve(server.address().port)));
}

function closeServer(server) {
  return new Promise(resolve => server.close(() => resolve()));
}

async function testBasicWebsocketUpgrade() {
  let sawRequest = false;
  let sawUpgrade = false;

  const server = http.createServer((req, res) => {
    sawRequest = true;
    res.end('plain');
  });

  server.on('upgrade', (req, socket, head) => {
    sawUpgrade = true;
    assert.strictEqual(req.method, 'GET');
    assert.strictEqual(req.url, '/');
    assert.strictEqual(req.upgrade, true);
    assert.strictEqual(req.complete, true);
    assert.strictEqual(req.headers.upgrade, 'websocket');
    assert.ok(Buffer.isBuffer(head));
    assert.strictEqual(head.length, 0);
    socket.end('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      const chunks = [];
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(
          'GET / HTTP/1.1\r\n' +
          'Host: x\r\n' +
          'Connection: Upgrade\r\n' +
          'Upgrade: websocket\r\n' +
          'Sec-WebSocket-Version: 13\r\n' +
          'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n'
        );
      });
      c.on('data', d => chunks.push(d));
      c.on('error', reject);
      c.on('close', () => resolve(Buffer.concat(chunks).toString('utf8')));
    });

    assert.strictEqual(sawRequest, false);
    assert.strictEqual(sawUpgrade, true);
    assert.strictEqual(response.split('\r\n')[0], 'HTTP/1.1 101 Switching Protocols');
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeHeadSplitAndBidirectional() {
  let receivedHead = null;

  const server = http.createServer(() => {
    assert.fail('request listener must not fire for upgrade');
  });

  server.on('upgrade', (req, socket, head) => {
    assert.strictEqual(req.url, '/ws?v=1');
    assert.strictEqual(req.upgrade, true);
    assert.ok(Buffer.isBuffer(head));
    receivedHead = head.toString('utf8');

    socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n');
    socket.on('data', chunk => {
      const text = chunk.toString('utf8');
      if (text === 'bye') socket.end('DONE');
      else socket.write('echo:' + text);
    });
  });

  const port = await listen(server);
  try {
    const result = await new Promise((resolve, reject) => {
      const received = [];
      let stage = 0;
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /ws?v=1 HTTP/1.1\r\nHost: x\r\nConnection: keep-alive, ');
        setTimeout(() => {
          c.write('Upgrade\r\nUpgrade: websocket\r\n\r\nINITIAL_HEAD');
        }, 15);
      });
      c.on('data', chunk => {
        const text = chunk.toString('utf8');
        received.push(text);
        if (stage === 0) {
          stage = 1;
          c.write('ping');
        } else if (stage === 1) {
          stage = 2;
          c.write('bye');
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(received));
    });

    assert.strictEqual(receivedHead, 'INITIAL_HEAD');
    assert.ok(result[0].startsWith('HTTP/1.1 101 Switching Protocols\r\n'));
    assert.strictEqual(result.slice(1).join(''), 'echo:pingDONE');
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeFallbackWithoutConnectionOrListener() {
  const seen = [];
  const server = http.createServer((req, res) => {
    seen.push({ url: req.url, upgrade: req.upgrade });
    res.end('plain:' + req.url);
  });

  const port = await listen(server);
  try {
    // 1. Upgrade header + Connection: Upgrade, but NO 'upgrade' listener -> normal request + keep-alive works
    const body1 = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /no-listener HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\n');
      });
      let sentSecond = false;
      c.on('data', chunk => {
        data += chunk.toString('utf8');
        if (!sentSecond && data.includes('plain:/no-listener')) {
          sentSecond = true;
          c.write('GET /after HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n');
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.ok(body1.includes('plain:/no-listener'));
    assert.ok(body1.includes('plain:/after'));

    // 2. Upgrade header WITHOUT Connection: Upgrade, even WITH an 'upgrade' listener -> normal request
    server.on('upgrade', () => {
      assert.fail('upgrade must not emit without Connection: Upgrade');
    });

    const body2 = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /missing-conn HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: close\r\n\r\n');
      });
      c.on('data', chunk => { data += chunk.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.ok(body2.includes('plain:/missing-conn'));
    assert.deepStrictEqual(seen, [
      { url: '/no-listener', upgrade: false },
      { url: '/after', upgrade: false },
      { url: '/missing-conn', upgrade: false }
    ]);
  } finally {
    await closeServer(server);
  }
}

async function testDeclinedUpgradePipelining(options) {
  const server = http.createServer(options, (req, res) => {
    assert.strictEqual(req.upgrade, false);
    let body = '';
    req.on('data', chunk => { body += chunk; });
    req.on('end', () => res.end(req.url + ':' + body + '\n'));
  });

  if (options.shouldUpgradeCallback) {
    server.on('upgrade', () => assert.fail('declined upgrade must not emit'));
  }

  let responses = '';
  const socket = new Duplex({
    read() {},
    write(chunk, encoding, callback) {
      responses += chunk;
      callback();
    }
  });
  server.emit('connection', socket);

  const get = url => 'GET ' + url + ' HTTP/1.1\r\nHost: x\r\n\r\n';
  const send = async data => {
    socket.push(Buffer.from(data));
    await new Promise(resolve => setImmediate(resolve));
  };

  try {
    await send('GET /no HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n' + get('/buffered'));
    await send(get('/next') + get('/last'));
    await send(upgradePost(4) + 'ab');
    await send('cd' + get('/buffered'));
    await send(get('/after'));

    assert.deepStrictEqual(responses.match(/^\/.*$/gm), ['/no:', '/next:', '/last:', '/u:abcd', '/after:']);
  } finally {
    socket.destroy();
  }
}

async function testUpgradeWithoutHostHeader() {
  let upgraded = false;
  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });
  server.on('upgrade', (req, socket) => {
    upgraded = true;
    assert.strictEqual(req.url, '/no-host');
    socket.end('HTTP/1.1 101 Switching Protocols\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /no-host HTTP/1.1\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\n');
      });
      c.on('data', chunk => { data += chunk.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(upgraded, true);
    assert.strictEqual(response.split('\r\n')[0], 'HTTP/1.1 101 Switching Protocols');
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeDetachesTimeoutsListenersAndCloseHelpers() {
  const server = http.createServer(
    {
      keepAliveTimeout: 40,
      headersTimeout: 40,
      requestTimeout: 40,
      connectionsCheckingInterval: 15
    },
    () => {
      assert.fail('request must not fire');
    }
  );
  server.setTimeout(40, () => {
    assert.fail('server timeout must not fire on upgraded socket');
  });

  let delayedData = '';
  let serverSocket = null;
  let listenerCheck = null;

  server.on('upgrade', (req, socket, head) => {
    serverSocket = socket;
    listenerCheck = {
      data: socket.listenerCount('data'),
      error: socket.listenerCount('error'),
      close: socket.listenerCount('close'),
      timeout: socket.listenerCount('timeout'),
      flowing: socket.readableFlowing,
      paused: socket.isPaused(),
      head: head.toString('utf8')
    };

    socket.write('HTTP/1.1 101 Switching Protocols\r\n\r\n');

    // Wait longer than all HTTP timeouts before attaching data listener and test closeIdle/closeAll
    setTimeout(() => {
      assert.strictEqual(socket.destroyed, false, 'upgraded socket survived HTTP timeouts');
      server.closeIdleConnections();
      assert.strictEqual(socket.destroyed, false, 'upgraded socket survived closeIdleConnections');
      server.closeAllConnections();
      assert.strictEqual(socket.destroyed, false, 'upgraded socket survived closeAllConnections');

      socket.on('data', chunk => {
        delayedData += chunk.toString('utf8');
      });
      socket.on('end', () => {
        socket.end('ACK:' + delayedData);
      });
    }, 120);
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      let sentEarly = false;
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /detach HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\nH');
      });
      c.on('data', chunk => {
        data += chunk.toString('utf8');
        if (!sentEarly && data.includes('101 Switching Protocols')) {
          sentEarly = true;
          c.write('EARLY_PAYLOAD');
          c.end();
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.deepStrictEqual(listenerCheck, {
      data: 0,
      error: 0,
      close: 0,
      timeout: 0,
      flowing: null,
      paused: false,
      head: 'H'
    });
    assert.strictEqual(delayedData, 'EARLY_PAYLOAD');
    assert.ok(response.endsWith('ACK:EARLY_PAYLOAD'));
    assert.ok(serverSocket);
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeWithBody() {
  const results = [];
  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });

  server.on('upgrade', (req, socket, head) => {
    const chunks = [];
    req.on('data', c => chunks.push(c));
    req.on('end', () => {
      results.push({
        url: req.url,
        body: Buffer.concat(chunks).toString('utf8'),
        head: head.toString('utf8')
      });
      socket.end('HTTP/1.1 101 Switching Protocols\r\n\r\n');
    });
  });

  const port = await listen(server);
  try {
    for (const raw of [
      'POST /cl HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: proto\r\nContent-Length: 5\r\n\r\nhelloWORLD',
      'POST /chunked HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: proto\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\nAFTER'
    ]) {
      const resp = await new Promise((resolve, reject) => {
        let data = '';
        const c = net.connect(port, '127.0.0.1', () => c.write(raw));
        c.on('data', chunk => { data += chunk.toString('utf8'); });
        c.on('error', reject);
        c.on('close', () => resolve(data));
      });
      assert.strictEqual(resp.split('\r\n')[0], 'HTTP/1.1 101 Switching Protocols');
    }

    assert.deepStrictEqual(results, [
      { url: '/cl', body: 'hello', head: 'WORLD' },
      { url: '/chunked', body: 'hello', head: 'AFTER' }
    ]);
  } finally {
    await closeServer(server);
  }
}

async function testConnectEventAndFallback() {
  // With 'connect' listener
  {
    const server = http.createServer(() => {
      assert.fail('request must not fire for CONNECT');
    });
    let connectInfo = null;
    server.on('connect', (req, socket, head) => {
      connectInfo = {
        method: req.method,
        url: req.url,
        upgrade: req.upgrade,
        complete: req.complete,
        head: head.toString('utf8'),
        dataListeners: socket.listenerCount('data')
      };
      socket.write('HTTP/1.1 200 Connection Established\r\n\r\n');
      let tunnel = head.toString('utf8');
      socket.on('data', chunk => {
        tunnel += chunk.toString('utf8');
      });
      socket.on('end', () => {
        socket.end(tunnel);
      });
    });

    const port = await listen(server);
    try {
      const response = await new Promise((resolve, reject) => {
        let data = '';
        let sentBody = false;
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\nHead');
        });
        c.on('data', chunk => {
          data += chunk.toString('utf8');
          if (!sentBody && data.includes('200 Connection Established')) {
            sentBody = true;
            c.end('Body');
          }
        });
        c.on('error', reject);
        c.on('close', () => resolve(data));
      });

      assert.deepStrictEqual(connectInfo, {
        method: 'CONNECT',
        url: 'example.com:443',
        upgrade: true,
        complete: true,
        head: 'Head',
        dataListeners: 0
      });
      assert.strictEqual(response, 'HTTP/1.1 200 Connection Established\r\n\r\nHeadBody');
    } finally {
      await closeServer(server);
    }
  }

  // Without 'connect' listener -> socket closed, no 'request' event
  {
    let sawRequest = false;
    const server = http.createServer((req, res) => {
      sawRequest = true;
      res.end('should not happen');
    });

    const port = await listen(server);
    try {
      const response = await new Promise((resolve, reject) => {
        let data = '';
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\n');
        });
        c.on('data', chunk => { data += chunk.toString('utf8'); });
        c.on('error', () => {});
        c.on('close', () => resolve(data));
      });

      assert.strictEqual(sawRequest, false);
      assert.strictEqual(response, '');
    } finally {
      await closeServer(server);
    }
  }
}

async function testPipelinedRequestThenUpgrade() {
  const events = [];
  const server = http.createServer((req, res) => {
    events.push(['request', req.url]);
    res.end('first');
  });

  server.on('upgrade', (req, socket, head) => {
    events.push(['upgrade', req.url, head.toString('utf8')]);
    socket.end('HTTP/1.1 101 Switching Protocols\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(
          'GET /1 HTTP/1.1\r\nHost: x\r\n\r\n' +
          'GET /2 HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\nFRAME'
        );
      });
      c.on('data', chunk => { data += chunk.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.ok(response.includes('HTTP/1.1 200 OK'));
    assert.ok(response.includes('first'));
    assert.ok(response.includes('HTTP/1.1 101 Switching Protocols'));
    assert.deepStrictEqual(events, [
      ['request', '/1'],
      ['upgrade', '/2', 'FRAME']
    ]);
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeHeadersBeforeBodyAndTrailingData() {
  let upgradeFiredBeforeBody = false;
  let bodySent = false;
  let gotBody = '';
  let gotPostUpgrade = '';

  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });

  server.on('upgrade', (req, socket, head) => {
    upgradeFiredBeforeBody = !bodySent;
    assert.strictEqual(req.complete, false);
    assert.strictEqual(req.upgrade, true);
    assert.ok(Buffer.isBuffer(head));
    assert.strictEqual(head.length, 0);

    socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: custom\r\nConnection: Upgrade\r\n\r\n');
    req.on('data', chunk => { gotBody += chunk.toString('utf8'); });
    req.on('end', () => {
      assert.strictEqual(req.complete, true);
      socket.on('data', chunk => {
        gotPostUpgrade += chunk.toString('utf8');
        if (gotPostUpgrade === 'TAIL+MORE') socket.end('DONE:' + gotBody + ':' + gotPostUpgrade);
      });
    });
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      let sentBody = false;
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(
          'POST /stream HTTP/1.1\r\n' +
          'Host: x\r\n' +
          'Connection: Upgrade\r\n' +
          'Upgrade: custom\r\n' +
          'Content-Length: 10\r\n\r\n'
        );
      });
      c.on('data', chunk => {
        data += chunk.toString('utf8');
        if (!sentBody && data.includes('101 Switching Protocols')) {
          sentBody = true;
          bodySent = true;
          c.write('hello');
          setTimeout(() => {
            c.write('worldTAIL');
            setTimeout(() => c.write('+MORE'), 20);
          }, 20);
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(upgradeFiredBeforeBody, true);
    assert.strictEqual(gotBody, 'helloworld');
    assert.strictEqual(gotPostUpgrade, 'TAIL+MORE');
    assert.ok(response.endsWith('DONE:helloworld:TAIL+MORE'));
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeExpect100Continue() {
  let sawCheckContinue = false;
  let sawUpgrade = false;
  let gotBody = '';

  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });
  server.on('checkContinue', () => {
    sawCheckContinue = true;
  });
  server.on('upgrade', (req, socket, head) => {
    sawUpgrade = true;
    assert.strictEqual(req.complete, false);
    assert.strictEqual(head.length, 0);
    socket.write('HTTP/1.1 100 Continue\r\n\r\n');
    req.on('data', chunk => { gotBody += chunk.toString('utf8'); });
    req.on('end', () => {
      socket.end('HTTP/1.1 101 Switching Protocols\r\n\r\n');
    });
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      let sentBody = false;
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(
          'POST /expect HTTP/1.1\r\n' +
          'Host: x\r\n' +
          'Connection: Upgrade\r\n' +
          'Upgrade: custom\r\n' +
          'Expect: 100-continue\r\n' +
          'Content-Length: 5\r\n\r\n'
        );
      });
      c.on('data', chunk => {
        data += chunk.toString('utf8');
        if (!sentBody && data.includes('100 Continue')) {
          sentBody = true;
          c.write('hello');
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(sawCheckContinue, false);
    assert.strictEqual(sawUpgrade, true);
    assert.strictEqual(gotBody, 'hello');
    assert.ok(response.includes('HTTP/1.1 100 Continue\r\n\r\n'));
    assert.ok(response.includes('HTTP/1.1 101 Switching Protocols\r\n\r\n'));
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeLargeUnreadBodyBackpressure() {
  let serverSocket = null;
  let upgradeFired = false;

  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });
  server.on('connection', socket => {
    serverSocket = socket;
  });
  server.on('upgrade', (req, socket) => {
    upgradeFired = true;
    assert.strictEqual(req.complete, false);
  });

  const port = await listen(server);
  let client = null;
  try {
    const total = 128 * 1024 * 1024;
    client = net.connect(port, '127.0.0.1');
    client.on('error', () => {});
    await once(client, 'connect');

    client.write(
      'POST /big HTTP/1.1\r\n' +
      'Host: x\r\n' +
      'Connection: Upgrade\r\n' +
      'Upgrade: custom\r\n' +
      `Content-Length: ${total}\r\n\r\n`
    );

    const chunk = Buffer.alloc(1024 * 1024, 0x61);
    for (let i = 0; i < 32; i++) {
      if (!client.write(chunk)) {
        await new Promise(resolve => {
          const onDrain = () => { clearTimeout(timer); resolve(); };
          const timer = setTimeout(() => { client.removeListener('drain', onDrain); resolve(); }, 150);
          client.once('drain', onDrain);
        });
      }
      if (client.writableLength > 2 * 1024 * 1024) break;
    }

    await sleep(100);
    assert.strictEqual(upgradeFired, true, 'upgrade must fire immediately on headers');
    assert.ok(serverSocket, 'server socket captured');
    assert.ok(
      serverSocket.bytesRead < 4 * 1024 * 1024,
      `expected bounded bytesRead under backpressure, got ${serverSocket.bytesRead}`
    );
  } finally {
    if (client && !client.destroyed) client.destroy();
    if (serverSocket && !serverSocket.destroyed) serverSocket.destroy();
    await closeServer(server);
  }
}

async function testUpgradeHalfOpenAndPlainRequestFin() {
  const server = http.createServer((req, res) => {
    res.end('plain-ok');
  });
  server.on('upgrade', (req, socket) => {
    socket.on('data', () => {});
    socket.write('101;');
    socket.on('end', () => {
      assert.strictEqual(socket.writable, true);
      setTimeout(() => socket.end('LATE'), 60);
    });
  });

  const port = await listen(server);
  try {
    // 1. Upgraded socket remains half-open after client FIN
    const upgradedResult = await new Promise((resolve, reject) => {
      let got = '';
      const c = net.connect({ port, host: '127.0.0.1', allowHalfOpen: true }, () => {
        c.write('GET /up HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
        setTimeout(() => c.end(), 30);
      });
      c.on('data', d => { got += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(got));
    });
    assert.strictEqual(upgradedResult, '101;LATE');

    // 2. Plain HTTP/1.1 request still closes promptly when client sends FIN (no 5s keep-alive hang)
    const start = Date.now();
    const plainResult = await new Promise((resolve, reject) => {
      let got = '';
      const c = net.connect({ port, host: '127.0.0.1', allowHalfOpen: true }, () => {
        c.end('GET /plain HTTP/1.1\r\nHost: x\r\n\r\n');
      });
      c.on('data', d => { got += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(got));
    });
    assert.ok(plainResult.includes('plain-ok'));
    assert.ok(Date.now() - start < 2000, 'plain request must close promptly after client FIN');
  } finally {
    await closeServer(server);
  }
}

async function testUserTimeoutSurvivesDetach() {
  let userTimeoutFired = false;
  let serverTimeoutFired = false;

  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });
  server.setTimeout(5000, () => {
    serverTimeoutFired = true;
  });
  server.on('connection', socket => {
    socket.setTimeout(60, () => {
      userTimeoutFired = true;
      socket.end('TIMED_OUT');
    });
  });
  server.on('upgrade', (req, socket) => {
    // User's timeout listener should remain; HTTP server's timeout listener should be removed
    assert.strictEqual(socket.listenerCount('timeout'), 1);
    socket.write('HTTP/1.1 101 Switching Protocols\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const response = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /t HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
      });
      c.on('data', chunk => { data += chunk.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(userTimeoutFired, true);
    assert.strictEqual(serverTimeoutFired, false);
    assert.ok(response.endsWith('TIMED_OUT'));
  } finally {
    await closeServer(server);
  }
}

async function testShouldUpgradeCallback() {
  assert.throws(
    () => http.createServer({ shouldUpgradeCallback: 123 }),
    err => err instanceof TypeError && err.code === 'ERR_INVALID_ARG_TYPE'
  );

  const events = [];
  const server = http.createServer(
    {
      shouldUpgradeCallback(req) {
        events.push(['cb', req.url, req.upgrade]);
        return req.url === '/yes';
      }
    },
    (req, res) => {
      events.push(['request', req.url, req.upgrade]);
      res.end('plain:' + req.url);
    }
  );
  server.on('upgrade', (req, socket) => {
    events.push(['upgrade', req.url, req.upgrade]);
    socket.end('HTTP/1.1 101 Switching Protocols\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const rNo = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /no HTTP/1.1\r\nHost: x\r\nConnection: close, Upgrade\r\nUpgrade: ws\r\n\r\n');
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });
    assert.ok(rNo.includes('plain:/no'));

    const rYes = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('GET /yes HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });
    assert.strictEqual(rYes.split('\r\n')[0], 'HTTP/1.1 101 Switching Protocols');

    assert.deepStrictEqual(events, [
      ['cb', '/no', true],
      ['request', '/no', false],
      ['cb', '/yes', true],
      ['upgrade', '/yes', true]
    ]);
  } finally {
    await closeServer(server);
  }

  // shouldUpgradeCallback returns true but no 'upgrade' listener -> socket closed, no 'request'
  let sawRequest = false;
  const server2 = http.createServer(
    { shouldUpgradeCallback: () => true },
    (req, res) => {
      sawRequest = true;
      res.end('nope');
    }
  );
  const port2 = await listen(server2);
  try {
    const resp = await new Promise(resolve => {
      let data = '';
      const c = net.connect(port2, '127.0.0.1', () => {
        c.write('GET / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', () => {});
      c.on('close', () => resolve(data));
    });
    assert.strictEqual(sawRequest, false);
    assert.strictEqual(resp, '');
  } finally {
    await closeServer(server2);
  }
}

async function testHttpsServerUpgrade() {
  const key = tlsFixture('server-key.pem');
  const cert = tlsFixture('server-cert.pem');
  const ca = tlsFixture('ca-cert.pem');

  let receivedHead = null;
  const server = https.createServer({ key, cert }, () => {
    assert.fail('https request must not fire for upgrade');
  });
  server.on('upgrade', (req, socket, head) => {
    assert.strictEqual(req.url, '/wss');
    assert.strictEqual(req.upgrade, true);
    receivedHead = head.toString('utf8');
    socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n');
    socket.on('data', chunk => {
      const text = chunk.toString('utf8');
      if (text === 'bye') socket.end('TLS_DONE');
      else socket.write('tls-echo:' + text);
    });
  });

  const port = await listen(server);
  try {
    const received = await new Promise((resolve, reject) => {
      const out = [];
      let stage = 0;
      const c = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca }, () => {
        c.write('GET /wss HTTP/1.1\r\nHost: localhost\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\nTLS_HEAD');
      });
      c.on('data', chunk => {
        const text = chunk.toString('utf8');
        out.push(text);
        if (stage === 0) {
          stage = 1;
          c.write('ping');
        } else if (stage === 1) {
          stage = 2;
          c.write('bye');
        }
      });
      c.on('error', reject);
      c.on('close', () => resolve(out));
    });

    assert.strictEqual(receivedHead, 'TLS_HEAD');
    assert.ok(received[0].startsWith('HTTP/1.1 101 Switching Protocols\r\n'));
    assert.strictEqual(received.slice(1).join(''), 'tls-echo:pingTLS_DONE');
  } finally {
    await closeServer(server);
  }
}

async function testSocketIsolationDuringUpgradeBody() {
  // 1. Immediate socket.on('data') during Content-Length body
  {
    let body = '';
    let sockData = '';
    const server = http.createServer(() => assert.fail('request must not fire'));
    server.on('upgrade', (req, socket, head) => {
      assert.strictEqual(req.complete, false);
      assert.strictEqual(head.length, 0);
      socket.write('HTTP/1.1 101 S\r\n\r\n');
      socket.on('data', d => {
        sockData += d.toString('utf8');
        if (sockData === 'TAILMORE') socket.end();
      });
      req.on('data', d => { body += d.toString('utf8'); });
    });
    const port = await listen(server);
    try {
      await new Promise((resolve, reject) => {
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 10\r\n\r\n');
        });
        let step = 0;
        c.on('data', () => {
          if (step === 0) {
            step = 1;
            c.write('hello');
            setTimeout(() => {
              c.write('worldTAIL');
              setTimeout(() => c.write('MORE'), 20);
            }, 20);
          }
        });
        c.on('error', reject);
        c.on('close', resolve);
      });
      assert.strictEqual(body, 'helloworld');
      assert.strictEqual(sockData, 'TAILMORE');
    } finally {
      await closeServer(server);
    }
  }

  // 2. Immediate socket.pipe(socket) during body
  {
    const server = http.createServer(() => assert.fail('request must not fire'));
    server.on('upgrade', (req, socket) => {
      socket.pipe(socket);
    });
    const port = await listen(server);
    try {
      const echoed = await new Promise((resolve, reject) => {
        let got = '';
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 5\r\n\r\n');
          setTimeout(() => {
            c.write('helloTAIL');
            setTimeout(() => c.end('MORE'), 25);
          }, 25);
        });
        c.on('data', d => { got += d.toString('utf8'); });
        c.on('error', reject);
        c.on('close', () => resolve(got));
      });
      assert.strictEqual(echoed, 'TAILMORE');
    } finally {
      await closeServer(server);
    }
  }

  // 3. Immediate socket.on('readable') + socket.read() during body
  {
    let body = '';
    let sockRead = '';
    const server = http.createServer(() => assert.fail('request must not fire'));
    server.on('upgrade', (req, socket) => {
      socket.on('readable', () => {
        let d;
        while ((d = socket.read()) !== null) {
          sockRead += d.toString('utf8');
          if (sockRead === 'TAILMORE') socket.end();
        }
      });
      req.on('data', d => { body += d.toString('utf8'); });
    });
    const port = await listen(server);
    try {
      await new Promise((resolve, reject) => {
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 5\r\n\r\n');
          setTimeout(() => {
            c.write('helloTAIL');
            setTimeout(() => c.write('MORE'), 25);
          }, 25);
        });
        c.on('data', () => {});
        c.on('error', reject);
        c.on('close', resolve);
      });
      assert.strictEqual(body, 'hello');
      assert.strictEqual(sockRead, 'TAILMORE');
    } finally {
      await closeServer(server);
    }
  }

  // 4. Immediate socket.on('data') during chunked body (no chunk framing leaked)
  {
    let body = '';
    let sockData = '';
    const server = http.createServer(() => assert.fail('request must not fire'));
    server.on('upgrade', (req, socket) => {
      socket.on('data', d => {
        sockData += d.toString('utf8');
        if (sockData === 'TAIL') socket.end();
      });
      req.on('data', d => { body += d.toString('utf8'); });
    });
    const port = await listen(server);
    try {
      await new Promise((resolve, reject) => {
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nTransfer-Encoding: chunked\r\n\r\n');
          setTimeout(() => {
            c.write('5\r\nhello\r\n');
            setTimeout(() => c.write('0\r\n\r\nTAIL'), 25);
          }, 25);
        });
        c.on('data', () => {});
        c.on('error', reject);
        c.on('close', resolve);
      });
      assert.strictEqual(body, 'hello');
      assert.strictEqual(sockData, 'TAIL');
    } finally {
      await closeServer(server);
    }
  }
}

async function testHttpsSocketIsolationDuringUpgradeBody() {
  const key = tlsFixture('server-key.pem');
  const cert = tlsFixture('server-cert.pem');
  const ca = tlsFixture('ca-cert.pem');

  let body = '';
  let sockData = '';
  const server = https.createServer({ key, cert }, () => assert.fail('https request must not fire'));
  server.on('upgrade', (req, socket, head) => {
    assert.strictEqual(req.complete, false);
    assert.strictEqual(head.length, 0);
    socket.write('HTTP/1.1 101 S\r\n\r\n');
    socket.on('data', d => {
      sockData += d.toString('utf8');
      if (sockData === 'TAILMORE') socket.end();
    });
    req.on('data', d => { body += d.toString('utf8'); });
  });

  const port = await listen(server);
  try {
    await new Promise((resolve, reject) => {
      const c = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca }, () => {
        c.write('POST /wss HTTP/1.1\r\nHost: localhost\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 10\r\n\r\n');
      });
      let step = 0;
      c.on('data', () => {
        if (step === 0) {
          step = 1;
          c.write('hello');
          setTimeout(() => {
            c.write('worldTAIL');
            setTimeout(() => c.write('MORE'), 25);
          }, 25);
        }
      });
      c.on('error', reject);
      c.on('close', resolve);
    });

    assert.strictEqual(body, 'helloworld');
    assert.strictEqual(sockData, 'TAILMORE');
  } finally {
    await closeServer(server);
  }
}

async function testThrowingUpgradeListenerPreservesBody() {
  const caught = [];
  let body = '';
  let reqEnded = false;
  const onUncaught = err => caught.push(err.message);
  process.on('uncaughtException', onUncaught);

  const server = http.createServer(() => assert.fail('request must not fire'));
  server.on('upgrade', (req, socket) => {
    req.on('data', d => { body += d.toString('utf8'); });
    req.on('end', () => {
      reqEnded = true;
      socket.end('HTTP/1.1 101 S\r\n\r\n');
    });
    throw new Error('upgrade-listener-throw');
  });

  const port = await listen(server);
  try {
    await new Promise((resolve, reject) => {
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 10\r\n\r\nhello');
        setTimeout(() => c.write('world'), 40);
      });
      c.on('data', () => {});
      c.on('error', reject);
      c.on('close', resolve);
    });

    assert.deepStrictEqual(caught, ['upgrade-listener-throw']);
    assert.strictEqual(body, 'helloworld');
    assert.strictEqual(reqEnded, true);
  } finally {
    process.removeListener('uncaughtException', onUncaught);
    await closeServer(server);
  }
}

async function testMalformedChunkAfterUpgradeNoHttp400() {
  const server = http.createServer(() => assert.fail('request must not fire'));
  server.on('upgrade', (req, socket) => {
    socket.write('HTTP/1.1 101 Switching Protocols\r\n\r\n');
  });

  const port = await listen(server);
  try {
    const got = await new Promise(resolve => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nTransfer-Encoding: chunked\r\n\r\n');
        setTimeout(() => c.write('ZZ\r\n'), 40);
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', () => {});
      c.on('close', () => resolve(data));
      setTimeout(() => c.destroy(), 200);
    });

    assert.strictEqual(got, 'HTTP/1.1 101 Switching Protocols\r\n\r\n');
  } finally {
    await closeServer(server);
  }
}

async function testUpgradeBodyRequestTimeout() {
  let clientErrorCode = null;
  const server = http.createServer(
    { requestTimeout: 80, headersTimeout: 80, connectionsCheckingInterval: 20 },
    () => assert.fail('request must not fire')
  );
  server.on('clientError', (err, socket) => {
    clientErrorCode = err.code;
    socket.destroy();
  });
  server.on('upgrade', () => {});

  const port = await listen(server);
  try {
    await new Promise(resolve => {
      const c = net.connect(port, '127.0.0.1', () => {
        c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 10\r\n\r\nabc');
      });
      c.on('error', () => {});
      c.on('close', resolve);
    });

    assert.strictEqual(clientErrorCode, 'ERR_HTTP_REQUEST_TIMEOUT');
  } finally {
    await closeServer(server);
  }
}

async function testAllowHalfOpenFalseOptionStillHalfOpen() {
  let writableAfterFin = false;
  const server = http.createServer({ allowHalfOpen: false }, () => assert.fail('request must not fire'));
  server.on('upgrade', (req, socket) => {
    socket.resume();
    socket.write('101;');
    socket.on('end', () => {
      setTimeout(() => {
        writableAfterFin = socket.writable;
        socket.end('AFTER');
      }, 40);
    });
  });

  const port = await listen(server);
  try {
    const got = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect({ port, host: '127.0.0.1', allowHalfOpen: true }, () => {
        c.write('GET / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
        setTimeout(() => c.end(), 30);
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(writableAfterFin, true);
    assert.strictEqual(got, '101;AFTER');
  } finally {
    await closeServer(server);
  }
}

async function testProtocolSniffUnshiftHandoff() {
  // Plain GET via pause + unshift + emit('connection') + resume
  {
    const seen = [];
    const httpServer = http.createServer((req, res) => {
      seen.push(req.url);
      res.end('ok:' + req.url);
    });
    const front = net.createServer(socket => {
      socket.once('data', chunk => {
        socket.pause();
        socket.unshift(chunk);
        httpServer.emit('connection', socket);
        socket.resume();
      });
    });
    const port = await listen(front);
    try {
      const response = await new Promise((resolve, reject) => {
        let got = '';
        let sentSecond = false;
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('GET /sniff HTTP/1.1\r\nHost: x\r\n\r\n');
        });
        c.on('data', d => {
          got += d.toString('utf8');
          if (!sentSecond && got.includes('ok:/sniff')) {
            sentSecond = true;
            c.write('GET /second HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n');
          }
        });
        c.on('error', reject);
        c.on('close', () => resolve(got));
      });
      assert.ok(response.includes('ok:/sniff'));
      assert.ok(response.includes('ok:/second'));
      assert.deepStrictEqual(seen, ['/sniff', '/second']);
    } finally {
      await closeServer(front);
    }
  }

  // Upgrade via pause + unshift + emit('connection') + resume
  {
    let upgraded = false;
    let postData = '';
    const httpServer = http.createServer(() => assert.fail('request must not fire'));
    httpServer.on('upgrade', (req, socket, head) => {
      upgraded = true;
      assert.strictEqual(req.url, '/sniff-up');
      assert.strictEqual(head.length, 0);
      socket.write('HTTP/1.1 101 Switching Protocols\r\n\r\n');
      socket.on('data', d => {
        postData += d.toString('utf8');
        if (postData === 'abc') socket.end('DONE');
      });
    });
    const front = net.createServer(socket => {
      socket.once('data', chunk => {
        socket.pause();
        socket.unshift(chunk);
        httpServer.emit('connection', socket);
        socket.resume();
      });
    });
    const port = await listen(front);
    try {
      const response = await new Promise((resolve, reject) => {
        let got = '';
        let sent = false;
        const c = net.connect(port, '127.0.0.1', () => {
          c.write('GET /sniff-up HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\n\r\n');
        });
        c.on('data', d => {
          got += d.toString('utf8');
          if (!sent && got.includes('101 Switching Protocols')) {
            sent = true;
            c.write('abc');
          }
        });
        c.on('error', reject);
        c.on('close', () => resolve(got));
      });
      assert.strictEqual(upgraded, true);
      assert.strictEqual(postData, 'abc');
      assert.ok(response.endsWith('DONE'));
    } finally {
      await closeServer(front);
    }
  }
}

async function testConnectionDataListenerByteCount() {
  const reqText = 'GET /bytes HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n';
  let observedBytes = 0;

  const server = http.createServer((req, res) => {
    res.end('ok');
  });
  server.on('connection', socket => {
    socket.on('data', chunk => {
      observedBytes += chunk.length;
    });
  });

  const port = await listen(server);
  try {
    await new Promise((resolve, reject) => {
      const c = net.connect(port, '127.0.0.1', () => c.write(reqText));
      c.on('data', () => {});
      c.on('error', reject);
      c.on('close', resolve);
    });
    assert.strictEqual(observedBytes, Buffer.byteLength(reqText));
  } finally {
    await closeServer(server);
  }
}

async function testAsyncLocalStorageIsolationAcrossKeepAlive() {
  const als = new AsyncLocalStorage();
  const seenBefore = Object.create(null);

  const server = http.createServer((req, res) => {
    seenBefore[req.url] = als.getStore();
    als.enterWith(req.url);
    setTimeout(() => {
      assert.strictEqual(als.getStore(), req.url);
      res.end(req.url);
    }, 15);
  });

  const port = await listen(server);
  let c1 = null;
  let c2 = null;
  try {
    const waitResp = (sock, marker) => new Promise(resolve => {
      let buf = '';
      const onData = d => {
        buf += d.toString('utf8');
        if (buf.includes(marker)) {
          sock.removeListener('data', onData);
          resolve();
        }
      };
      sock.on('data', onData);
    });

    c1 = net.connect(port, '127.0.0.1');
    c1.on('error', () => {});
    await once(c1, 'connect');

    let p = waitResp(c1, '/1');
    c1.write('GET /1 HTTP/1.1\r\nHost: x\r\n\r\n');
    await p;

    c2 = net.connect(port, '127.0.0.1');
    c2.on('error', () => {});
    await once(c2, 'connect');

    p = waitResp(c2, '/2');
    c2.write('GET /2 HTTP/1.1\r\nHost: x\r\n\r\n');
    await p;

    p = waitResp(c1, '/3');
    c1.write('GET /3 HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n');
    await p;

    assert.notStrictEqual(seenBefore['/3'], '/2', 'conn 1 must never see conn 2 ALS store');
  } finally {
    if (c1 && !c1.destroyed) c1.destroy();
    if (c2 && !c2.destroyed) c2.destroy();
    await closeServer(server);
  }
}

async function testCloseAllConnectionsMidBodyUpgrade() {
  let srvSockClosed = false;
  const server = http.createServer(() => assert.fail('request must not fire'));
  server.on('upgrade', (req, socket) => {
    socket.on('close', () => { srvSockClosed = true; });
  });

  const port = await listen(server);
  try {
    let cliClosed = false;
    const c = net.connect(port, '127.0.0.1', () => {
      c.write('POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: 10\r\n\r\nabc');
    });
    c.on('error', () => {});
    c.on('close', () => { cliClosed = true; });
    c.resume();

    await sleep(60);
    server.closeAllConnections();
    await sleep(150);

    assert.strictEqual(srvSockClosed, true, 'mid-body upgrade socket closed by closeAllConnections');
    assert.strictEqual(cliClosed, true, 'client socket closed by closeAllConnections');
    if (!c.destroyed) c.destroy();
  } finally {
    await closeServer(server);
  }
}

async function testBufferedHandoffUpgradeBody() {
  const bodySize = 200000;
  let bodyBytes = 0;
  let reqEnded = false;
  let tail = '';

  const httpServer = http.createServer(() => assert.fail('request must not fire'));
  httpServer.on('upgrade', (req, socket) => {
    socket.on('data', d => {
      tail += d.toString('utf8');
      if (tail === 'TAIL' && reqEnded) socket.end('OK');
    });
    // an explicit pause keeps the body; otherwise reading only the socket discards it
    req.pause();
    setTimeout(() => {
      req.on('data', d => { bodyBytes += d.length; });
      req.resume();
      req.on('end', () => {
        reqEnded = true;
        if (tail === 'TAIL') socket.end('OK');
      });
    }, 30);
  });

  const front = net.createServer(socket => {
    const got = [];
    const onData = d => got.push(d);
    socket.on('data', onData);
    setTimeout(() => {
      socket.pause();
      socket.removeListener('data', onData);
      const all = Buffer.concat(got);
      const cut = all.indexOf('\r\n\r\n') + 4;
      const parts = [
        all.subarray(0, cut + 70000),
        all.subarray(cut + 70000, cut + 140000),
        all.subarray(cut + 140000)
      ];
      for (const part of parts.reverse()) socket.unshift(part);
      httpServer.emit('connection', socket);
      socket.resume();
    }, 80);
  });

  const port = await listen(front);
  try {
    const resp = await new Promise((resolve, reject) => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(
          'POST /buf HTTP/1.1\r\n' +
          'Host: x\r\n' +
          'Connection: Upgrade\r\n' +
          'Upgrade: ws\r\n' +
          `Content-Length: ${bodySize}\r\n\r\n`
        );
        c.write(Buffer.alloc(bodySize, 0x61));
        c.write('TAIL');
      });
      c.on('data', d => { data += d.toString('utf8'); });
      c.on('error', reject);
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(bodyBytes, bodySize);
    assert.strictEqual(reqEnded, true);
    assert.strictEqual(tail, 'TAIL');
    assert.strictEqual(resp, 'OK');
  } finally {
    await closeServer(front);
  }
}

const upgradePost = length =>
  'POST /u HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: ws\r\nContent-Length: ' + length + '\r\n\r\n';

async function testUnreadUpgradeBodyDoesNotBlockSocket() {
  // the socket reader may attach before or after the body fills the request
  for (const attachDelay of [0, 150]) {
    const server = http.createServer();
    const got = new Promise(resolve => {
      server.on('upgrade', (req, socket) => {
        socket.on('error', () => {});
        setTimeout(() => {
          let data = '';
          socket.on('data', d => {
            if ((data += d) !== 'TAIL') return;
            socket.destroy();
            resolve(data);
          });
        }, attachDelay);
      });
    });
    const port = await listen(server);
    const c = net.connect(port, '127.0.0.1');
    c.on('error', () => {});
    c.write(upgradePost(300000) + 'a'.repeat(100));
    await sleep(30);
    c.write('a'.repeat(300000 - 100));
    await sleep(60);
    c.write('TAIL');
    assert.strictEqual(await got, 'TAIL');
    c.destroy();
    await closeServer(server);
  }
}

async function testUpgradeOverCustomDuplex() {
  const server = http.createServer();
  let body = '';
  let protocol = '';
  server.on('upgrade', (req, socket, head) => {
    protocol += head;
    socket.on('data', d => { protocol += d; });
    req.on('data', d => { body += d; });
  });
  const socket = new Duplex({ read() {}, write(chunk, encoding, cb) { cb(); } });
  server.emit('connection', socket);
  socket.push(upgradePost(6) + 'abc');
  await sleep(20);
  socket.push('defTAIL');
  await sleep(20);
  socket.push('MORE');
  await sleep(50);
  assert.strictEqual(body, 'abcdef');
  assert.strictEqual(protocol, 'TAILMORE');
  socket.destroy();
}

async function testNoUpgradeOnDestroyedSocket() {
  const server = http.createServer({
    shouldUpgradeCallback(req) {
      req.socket.destroy();
      return true;
    }
  });
  server.on('upgrade', () => assert.fail('upgrade must not fire for a destroyed socket'));
  const port = await listen(server);
  const c = net.connect(port, '127.0.0.1');
  c.on('error', () => {});
  c.resume();
  c.write(upgradePost(0) + 'TAIL');
  await once(c, 'close');
  await closeServer(server);
}

async function testHalfOpenServerAnswersPipelinedRequests() {
  const server = http.createServer((req, res) => setTimeout(() => res.end('R' + req.url), 20));
  server.httpAllowHalfOpen = true;
  const port = await listen(server);
  const c = net.connect({ port, host: '127.0.0.1', allowHalfOpen: true });
  let got = '';
  c.on('data', d => { got += d; });
  const get = url => 'GET ' + url + ' HTTP/1.1\r\nHost: x\r\n\r\n';
  c.end(get('/1') + get('/2') + get('/3'));
  await once(c, 'close');
  assert.deepStrictEqual(got.match(/R\/\d/g), ['R/1', 'R/2', 'R/3']);
  await closeServer(server);
}

let finished = false;
process.on('exit', () => assert.strictEqual(finished, true, 'test stalled before finishing'));

(async () => {
  await testUnreadUpgradeBodyDoesNotBlockSocket();
  await testUpgradeOverCustomDuplex();
  await testNoUpgradeOnDestroyedSocket();
  await testHalfOpenServerAnswersPipelinedRequests();
  await testBasicWebsocketUpgrade();
  await testUpgradeHeadSplitAndBidirectional();
  await testUpgradeFallbackWithoutConnectionOrListener();
  await testDeclinedUpgradePipelining({});
  await testDeclinedUpgradePipelining({ shouldUpgradeCallback: () => false });
  await testUpgradeWithoutHostHeader();
  await testUpgradeDetachesTimeoutsListenersAndCloseHelpers();
  await testUpgradeWithBody();
  await testConnectEventAndFallback();
  await testPipelinedRequestThenUpgrade();
  await testUpgradeHeadersBeforeBodyAndTrailingData();
  await testUpgradeExpect100Continue();
  await testUpgradeLargeUnreadBodyBackpressure();
  await testUpgradeHalfOpenAndPlainRequestFin();
  await testUserTimeoutSurvivesDetach();
  await testShouldUpgradeCallback();
  await testHttpsServerUpgrade();
  await testSocketIsolationDuringUpgradeBody();
  await testHttpsSocketIsolationDuringUpgradeBody();
  await testThrowingUpgradeListenerPreservesBody();
  await testMalformedChunkAfterUpgradeNoHttp400();
  await testUpgradeBodyRequestTimeout();
  await testAllowHalfOpenFalseOptionStillHalfOpen();
  await testProtocolSniffUnshiftHandoff();
  await testConnectionDataListenerByteCount();
  await testAsyncLocalStorageIsolationAcrossKeepAlive();
  await testCloseAllConnectionsMidBodyUpgrade();
  if (typeof Ant !== 'undefined') await testBufferedHandoffUpgradeBody();
  finished = true;
  console.log('node-http:server-upgrade:ok');
})();
