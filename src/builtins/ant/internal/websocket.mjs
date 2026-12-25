import { Buffer } from 'node:buffer';
import { STATUS_CODES } from 'ant:internal/http_metadata';

const HEAD_END = '\r\n\r\n';

function toBuffer(chunk) {
  return Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
}

export function concatChunks(chunks) {
  return chunks.length === 1 ? chunks[0] : Buffer.concat(chunks);
}

export function hasUpgradeHeader(headers) {
  const value = headers && headers.upgrade;
  return value !== undefined && value !== null;
}

export function upgradeEventName(head) {
  return head.method === 'CONNECT' ? 'connect' : 'upgrade';
}

export function handOffUpgrade(state, req, listeners) {
  const { server, socket } = state;
  const head = concatChunks(state.pending);
  state.pending = [];

  socket.removeListener('data', listeners.data);
  socket.removeListener('error', listeners.error);
  socket.removeListener('close', listeners.close);
  socket.removeListener('timeout', listeners.timeout);
  if (server.timeout > 0 && socket.setTimeout) socket.setTimeout(0);

  if (state.paused) {
    state.paused = false;
    socket.resume();
  }
  if (socket.listenerCount('data') === 0) socket.readableFlowing = null;

  server.emit(state.upgradeEvent, req, socket, head);
}

function parseResponseHead(text) {
  const lines = text.split('\r\n');
  const match = /^HTTP\/([0-9]+)\.([0-9]+)\s+(\d{3})(?:\s+(.*))?$/.exec(lines[0]);
  if (!match) throw new Error('Invalid HTTP response');

  const rawHeaders = [];
  for (let i = 1; i < lines.length; i++) {
    const line = lines[i];
    const sep = line.indexOf(':');
    if (sep !== -1) rawHeaders.push(line.slice(0, sep), line.slice(sep + 1).trimStart());
  }

  return {
    statusCode: Number(match[3]),
    statusMessage: match[4] || STATUS_CODES[Number(match[3])] || '',
    httpVersion: `${match[1]}.${match[2]}`,
    httpVersionMajor: Number(match[1]),
    httpVersionMinor: Number(match[2]),
    rawHeaders
  };
}

export function exchangeUpgrade(socket, { request, head, connectEvent, maxHeaderSize, onError, onResponse }) {
  let buffered = null;

  const detach = () => {
    socket.removeListener('data', onData);
    socket.removeListener('error', fail);
    socket.removeListener('end', hangUp);
    socket.removeListener('close', hangUp);
    socket.removeListener(connectEvent, onConnect);
  };

  const fail = error => {
    if (!request.destroyed) detach();
    onError(error);
  };

  const hangUp = () => fail(new Error('socket hang up'));

  const onConnect = () => {
    if (!request.destroyed) socket.write(head);
  };

  const onData = chunk => {
    if (request.destroyed) return;

    buffered = buffered ? Buffer.concat([buffered, toBuffer(chunk)]) : toBuffer(chunk);
    const end = buffered.indexOf(HEAD_END);
    if ((end === -1 ? buffered.length : end + HEAD_END.length) > maxHeaderSize) {
      fail(new Error('HTTP response header exceeded maxHeaderSize'));
      return;
    }
    if (end === -1) return;

    detach();

    let response;
    try {
      response = parseResponseHead(buffered.subarray(0, end).toString('latin1'));
    } catch (error) {
      onError(error);
      return;
    }
    onResponse(response, buffered.subarray(end + HEAD_END.length));
  };

  socket.on('data', onData);
  socket.on('error', fail);
  socket.on('end', hangUp);
  socket.on('close', hangUp);
  socket.on(connectEvent, onConnect);
}

export function createSocketBodyReader(socket, initialBody, expectedLength, onDone) {
  const queue = [];
  let pending = null;
  let received = 0;
  let ended = false;
  let failure = null;

  const settlePending = () => {
    if (!pending) return;
    const { resolve, reject } = pending;

    if (queue.length > 0) resolve({ done: false, value: queue.shift() });
    else if (failure) reject(failure);
    else if (ended) resolve({ done: true, value: undefined });
    else return;
    pending = null;
  };

  const finish = error => {
    if (ended) return;
    failure = error ?? null;
    ended = true;
    socket.removeListener('data', push);
    socket.removeListener('end', onEnd);
    socket.removeListener('close', onEnd);
    socket.removeListener('error', finish);
    onDone();
    settlePending();
  };

  const push = chunk => {
    if (ended) return;
    let body = toBuffer(chunk);
    if (body.length === 0) return;

    if (expectedLength !== null && body.length > expectedLength - received) body = body.subarray(0, expectedLength - received);
    received += body.length;
    queue.push(body);
    if (received === expectedLength) finish();
    else settlePending();
  };

  const onEnd = () => finish();

  socket.on('data', push);
  socket.on('end', onEnd);
  socket.on('close', onEnd);
  socket.on('error', finish);
  if (expectedLength === 0) finish();
  else push(initialBody);

  return {
    read() {
      if (queue.length > 0) return Promise.resolve({ done: false, value: queue.shift() });
      if (failure) return Promise.reject(failure);
      if (ended) return Promise.resolve({ done: true, value: undefined });
      return new Promise((resolve, reject) => {
        pending = { resolve, reject };
      });
    },
    cancel(reason) {
      finish(reason instanceof Error ? reason : new Error('socket body reader cancelled'));
      return Promise.resolve();
    }
  };
}
