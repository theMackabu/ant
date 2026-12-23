const assert = require('node:assert/strict');
const http = require('node:http');

const watchdog = setTimeout(() => {
  console.error('timed out');
  process.exit(1);
}, 15000);

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

function listen(handler) {
  const server = http.createServer(handler);
  return new Promise(resolve => server.listen(0, '127.0.0.1', () => resolve(server)));
}

async function writesReachServerBeforeEnd() {
  const seen = [];
  let onChunk = null;
  const server = await listen((req, res) => {
    seen.push(`request ${req.headers['transfer-encoding']}`);
    req.on('data', chunk => {
      seen.push(`data ${chunk}`);
      if (onChunk) onChunk();
    });
    req.on('end', () => {
      seen.push('end');
      res.end('ok');
    });
  });
  const nextChunk = () => new Promise(resolve => (onChunk = resolve));

  const body = await new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port: server.address().port, method: 'POST' }, res => {
      let text = '';
      res.on('data', chunk => (text += chunk));
      res.on('end', () => resolve(text));
    });
    req.on('error', reject);

    (async () => {
      for (const chunk of ['one', 'two', 'three']) {
        const arrived = nextChunk();
        req.write(chunk);
        await arrived;
        assert.equal(seen.at(-1), `data ${chunk}`);
        assert.ok(!seen.includes('end'));
      }
      req.end();
    })().catch(reject);
  });

  assert.equal(body, 'ok');
  assert.deepEqual(seen, ['request chunked', 'data one', 'data two', 'data three', 'end']);
  await new Promise(resolve => server.close(resolve));
}

async function destroyAfterWriteResetsServer() {
  const seen = [];
  let onData = null;
  let onServerClose = null;
  const gotData = new Promise(resolve => (onData = resolve));
  const serverClosed = new Promise(resolve => (onServerClose = resolve));
  const server = await listen(req => {
    req.on('data', chunk => {
      seen.push(`S data ${chunk}`);
      onData();
    });
    req.on('end', () => seen.push('S end'));
    req.on('aborted', () => seen.push('S aborted'));
    req.on('error', error => seen.push(`S error ${error.code}`));
    req.on('close', () => {
      seen.push('S close');
      onServerClose();
    });
  });

  const client = [];
  const req = http.request({ host: '127.0.0.1', port: server.address().port, method: 'POST' });
  const clientClosed = new Promise(resolve => {
    req.on('error', error => client.push(`error ${error.code} ${error.message}`));
    req.on('close', () => {
      client.push('close');
      resolve();
    });
  });

  req.write('one');
  await gotData;
  req.destroy();
  await Promise.all([clientClosed, serverClosed]);

  assert.deepEqual(seen, ['S data one', 'S aborted', 'S error ECONNRESET', 'S close']);
  assert.deepEqual(client, ['error ECONNRESET socket hang up', 'close']);
  await new Promise(resolve => server.close(resolve));
}

async function sameTickWriteAndEndSendOneBody() {
  const server = await listen((req, res) => {
    const chunks = [];
    req.on('data', chunk => chunks.push(chunk));
    req.on('end', () => res.end(Buffer.concat(chunks)));
  });

  const body = await new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port: server.address().port, method: 'POST' }, res => {
      let text = '';
      res.on('data', chunk => (text += chunk));
      res.on('end', () => resolve(text));
    });
    req.on('error', reject);
    req.write('a');
    req.write('b');
    req.end('c');
  });

  assert.equal(body, 'abc');
  await new Promise(resolve => server.close(resolve));
}

async function destroyBeforeAnythingIsSent() {
  let requests = 0;
  const server = await listen(() => requests++);
  const events = [];
  const req = http.request({ host: '127.0.0.1', port: server.address().port, method: 'POST' });
  const closed = new Promise(resolve => {
    req.on('error', error => events.push(`error ${error.code}`));
    req.on('close', () => {
      events.push('close');
      resolve();
    });
  });

  req.write('one');
  req.destroy();
  await closed;
  await sleep(50);

  assert.deepEqual(events, ['error ECONNRESET', 'close']);
  assert.equal(requests, 0);
  await new Promise(resolve => server.close(resolve));
}

(async () => {
  await writesReachServerBeforeEnd();
  await destroyAfterWriteResetsServer();
  await sameTickWriteAndEndSendOneBody();
  await destroyBeforeAnythingIsSent();
  clearTimeout(watchdog);
  console.log('http client streaming body test passed');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
