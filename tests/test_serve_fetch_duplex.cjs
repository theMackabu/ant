const assert = require('node:assert/strict');
const net = require('node:net');

const watchdog = setTimeout(() => {
  console.error('timed out');
  process.exit(1);
}, 15000);

const encoder = new TextEncoder();
const decoder = new TextDecoder();
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

let bodyError = null;
let onBodyError = null;
const bodyErrored = new Promise(resolve => (onBodyError = resolve));
let lateBody = null;
let onLateBody = null;
const lateBodyRead = new Promise(resolve => (onLateBody = resolve));

const server = Ant.serve({
  hostname: '127.0.0.1',
  port: 0,
  maxRequestBodySize: 64,
  async fetch(request) {
    const { pathname } = new URL(request.url);

    if (pathname === '/echo') {
      const reader = request.body.getReader();
      return new Response(
        new ReadableStream({
          async pull(controller) {
            const { done, value } = await reader.read();
            if (done) return controller.close();
            controller.enqueue(encoder.encode(`echo:${decoder.decode(value)}`));
          },
        }),
      );
    }

    if (pathname === '/pipe') return new Response(request.body);
    if (pathname === '/early') return new Response('early');
    if (pathname === '/text') return new Response(`text:${await request.text()}`);
    if (pathname === '/seq') return new Response('seq');

    if (pathname === '/late') {
      request.text().then(onLateBody, onLateBody);
      return new Response('accepted', { status: 202 });
    }

    if (pathname === '/drop') {
      request.text().then(
        () => onBodyError(null),
        error => onBodyError(error),
      );
      return new Promise(() => {});
    }

    if (pathname === '/limit') {
      try {
        return new Response(`read:${await request.text()}`);
      } catch (error) {
        bodyError = error;
        return new Response('unreachable');
      }
    }

    return new Response('not found', { status: 404 });
  },
});

function connect() {
  return net.connect({ host: '127.0.0.1', port: server.port });
}

function collect(socket) {
  const state = { data: '', closed: false };
  socket.on('data', chunk => (state.data += chunk.toString('latin1')));
  socket.on('close', () => (state.closed = true));
  socket.on('error', () => {});
  return state;
}

async function until(predicate, label) {
  for (let i = 0; i < 400; i++) {
    if (predicate()) return;
    await sleep(5);
  }
  assert.fail(`timed out waiting for ${label}`);
}

const chunk = text => `${Buffer.byteLength(text).toString(16)}\r\n${text}\r\n`;
const chunkedHead = path => `POST ${path} HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n`;

async function serveEchoesBeforeRequestEnds() {
  const socket = connect();
  const state = collect(socket);
  socket.write(chunkedHead('/echo'));
  await until(() => state.data.includes('\r\n\r\n'), 'response head before any request body');

  for (let i = 0; i < 3; i++) {
    socket.write(chunk(`c${i}`));
    await until(() => state.data.includes(`echo:c${i}`), `echo of chunk ${i}`);
  }

  socket.write('0\r\n\r\n');
  await until(() => state.data.endsWith('0\r\n\r\n'), 'end of echo response');

  socket.write('GET /seq HTTP/1.1\r\nHost: x\r\n\r\n');
  await until(() => state.data.endsWith('seq'), 'keep-alive request after a streamed body');
  socket.destroy();
}

async function serveRespondsEarlyAndDrainsUnreadBody() {
  const socket = connect();
  const state = collect(socket);
  socket.write(chunkedHead('/early'));
  await until(() => state.data.endsWith('early'), 'early response');

  socket.write(chunk('ignored'));
  socket.write('0\r\n\r\nGET /seq HTTP/1.1\r\nHost: x\r\n\r\n');
  await until(() => state.data.endsWith('seq'), 'next request after an unread body');
  assert.equal(state.closed, false);
  socket.destroy();
}

async function serveKeepsReadingBodyAfterResponse() {
  const socket = connect();
  const state = collect(socket);
  socket.write(chunkedHead('/late'));
  await until(() => state.data.endsWith('accepted'), '202 response');

  socket.write(chunk('after'));
  socket.write(chunk('-response'));
  socket.write('0\r\n\r\n');
  assert.equal(await lateBodyRead, 'after-response');
  socket.destroy();
}

async function serveReadsSplitContentLengthBody() {
  const socket = connect();
  const state = collect(socket);
  socket.write('POST /text HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n\r\nhello');
  await sleep(30);
  assert.equal(state.data, '');
  socket.write('world');
  await until(() => state.data.endsWith('text:helloworld'), 'split content-length body');

  socket.write('POST /text HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabcGET /seq HTTP/1.1\r\nHost: x\r\n\r\n');
  await until(() => state.data.endsWith('text:abc') || state.data.endsWith('seq'), 'buffered body');
  await until(() => state.data.endsWith('seq'), 'pipelined request after a buffered body');
  socket.destroy();
}

async function servePipelinesAfterStreamedBody() {
  const socket = connect();
  const state = collect(socket);
  socket.write('POST /text HTTP/1.1\r\nHost: x\r\nContent-Length: 6\r\n\r\nabc');
  await sleep(30);
  socket.write('defGET /seq HTTP/1.1\r\nHost: x\r\n\r\n');
  await until(() => state.data.includes('text:abcdef'), 'streamed body');
  await until(() => state.data.endsWith('seq'), 'pipelined request after a streamed body');
  socket.destroy();
}

async function serveSendsContinue() {
  const socket = connect();
  const state = collect(socket);
  socket.write('POST /text HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\nExpect: 100-continue\r\n\r\n');
  await until(() => state.data.startsWith('HTTP/1.1 100 Continue\r\n\r\n'), '100 Continue');
  socket.write('ok');
  await until(() => state.data.endsWith('text:ok'), 'response after 100 Continue');
  socket.destroy();
}

async function serveRejectsOversizedStreamedBody() {
  const socket = connect();
  const state = collect(socket);
  socket.write(chunkedHead('/limit'));
  await sleep(30);
  socket.write(chunk('x'.repeat(40)));
  socket.write(chunk('y'.repeat(40)));
  await until(() => state.closed, 'connection close after an oversized body');
  assert.match(state.data, /^HTTP\/1\.1 413 /);
  await until(() => bodyError !== null, 'body read rejection');
  assert.equal(bodyError.name, 'AbortError');
}

async function serveErrorsBodyOnDisconnect() {
  const socket = connect();
  collect(socket);
  socket.write(chunkedHead('/drop'));
  socket.write(chunk('partial'));
  await sleep(30);
  socket.destroy();
  const error = await bodyErrored;
  assert.equal(error?.name, 'AbortError');
}

function slowBody(parts, onPull) {
  let index = 0;
  return new ReadableStream({
    async pull(controller) {
      await onPull(index);
      if (index >= parts.length) return controller.close();
      controller.enqueue(encoder.encode(parts[index++]));
    },
  });
}

async function fetchStreamsBothDirections() {
  const base = `http://127.0.0.1:${server.port}`;
  const received = [];
  let onReader = null;
  const readerReady = new Promise(resolve => (onReader = resolve));

  const body = slowBody(['a', 'b', 'c'], async index => {
    if (index === 0) return;
    const reader = await readerReady;
    const { value } = await reader.read();
    received.push(decoder.decode(value));
  });

  const response = await fetch(`${base}/echo`, { method: 'POST', body, duplex: 'half' });
  const reader = response.body.getReader();
  assert.equal(response.status, 200);
  onReader(reader);

  await until(() => received.length === 3, 'echoes interleaved with request chunks');
  assert.deepEqual(received, ['echo:a', 'echo:b', 'echo:c']);
  assert.equal((await reader.read()).done, true);
}

async function fetchSurvivesEarlyResponse() {
  const base = `http://127.0.0.1:${server.port}`;
  let pulls = 0;

  const body = slowBody(['a', 'b', 'c', 'd'], async () => {
    pulls++;
    await sleep(20);
  });

  const response = await fetch(`${base}/early`, { method: 'POST', body, duplex: 'half' });
  assert.equal(await response.text(), 'early');
  assert.ok(pulls < 4, 'response arrived before the request body finished');

  for (let i = 0; i < 3; i++) {
    const next = await fetch(`${base}/text`, { method: 'POST', body: `n${i}` });
    assert.equal(await next.text(), `text:n${i}`);
  }
}

async function fetchPipesThroughServer() {
  const base = `http://127.0.0.1:${server.port}`;
  const body = slowBody(['one', 'two', 'three'], () => sleep(5));
  const response = await fetch(`${base}/pipe`, { method: 'POST', body, duplex: 'half' });
  assert.equal(await response.text(), 'onetwothree');
}

(async () => {
  await serveEchoesBeforeRequestEnds();
  await serveRespondsEarlyAndDrainsUnreadBody();
  await serveKeepsReadingBodyAfterResponse();
  await serveReadsSplitContentLengthBody();
  await servePipelinesAfterStreamedBody();
  await serveSendsContinue();
  await serveRejectsOversizedStreamedBody();
  await serveErrorsBodyOnDisconnect();
  await fetchStreamsBothDirections();
  await fetchSurvivesEarlyResponse();
  await fetchPipesThroughServer();

  clearTimeout(watchdog);
  server.stop(true);
  console.log('ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
