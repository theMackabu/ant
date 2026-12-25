const assert = require('node:assert');
const http = require('node:http');
const net = require('node:net');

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

async function testUpgradeBodyIsBounded() {
  const server = http.createServer(() => {
    assert.fail('request must not fire');
  });
  server.on('upgrade', () => {
    assert.fail('upgrade must not fire for a body that never completes');
  });

  const port = await listen(server);
  const chunk = Buffer.alloc(64 * 1024, 97);
  const limit = 64 * 1024 * 1024;
  let sent = 0;
  try {
    const response = await new Promise(resolve => {
      let data = '';
      const c = net.connect(port, '127.0.0.1', () => {
        c.write(`POST / HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: proto\r\nContent-Length: ${limit * 2}\r\n\r\n`);
        const pump = () => {
          if (c.destroyed || data || sent >= limit) return;
          sent += chunk.length;
          c.write(chunk, () => setImmediate(pump));
        };
        pump();
      });
      c.on('data', d => {
        data += d.toString('utf8');
        c.destroy();
      });
      c.on('error', () => {});
      c.on('close', () => resolve(data));
    });

    assert.strictEqual(response.split('\r\n')[0], 'HTTP/1.1 413 Payload Too Large');
    assert.ok(sent < limit, 'server must reject before the client sends everything');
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

(async () => {
  await testBasicWebsocketUpgrade();
  await testUpgradeHeadSplitAndBidirectional();
  await testUpgradeFallbackWithoutConnectionOrListener();
  await testUpgradeWithoutHostHeader();
  await testUpgradeDetachesTimeoutsListenersAndCloseHelpers();
  await testUpgradeWithBody();
  await testUpgradeBodyIsBounded();
  await testConnectEventAndFallback();
  await testPipelinedRequestThenUpgrade();
  console.log('node-http:server-upgrade:ok');
})();
