import net from 'node:net';
import tls from 'node:tls';

import httpParser from 'ant:internal/http_parser';
import httpWriter from 'ant:internal/http_writer';

import { Buffer } from 'node:buffer';
import { Readable } from 'node:stream';
import { EventEmitter } from 'node:events';
import { STATUS_CODES } from 'ant:internal/http_metadata';

const EMPTY_BUFFER = Buffer.alloc(0);
const MAX_JOINED_WRITE = 64 * 1024;
const CONTINUE_EXPRESSION = /(?:^|\W)100-continue(?:$|\W)/i;
const INVALID_PATH_CHAR = /[^\u0021-\u00ff]/;

export const maxHeaderSize = 16 * 1024;
const { headerKey, isFieldValue, isToken } = httpWriter;

const DEFAULT_HEADERS_TIMEOUT = 60000;
const DEFAULT_REQUEST_TIMEOUT = 300000;
const DEFAULT_KEEP_ALIVE_TIMEOUT = 5000;
const DEFAULT_CONNECTIONS_CHECKING_INTERVAL = 30000;
const DEFAULT_MAX_HEADERS_COUNT = 2000;

let cachedDate = '';
let cachedDateExpires = 0;

function utcDate() {
  const now = Date.now();
  if (now >= cachedDateExpires) {
    cachedDate = new Date(now).toUTCString();
    cachedDateExpires = now - (now % 1000) + 1000;
  }
  return cachedDate;
}

function createHeadersObject() {
  return Object.create(null);
}

function normalizeHeaderName(name) {
  return String(name).toLowerCase();
}

function httpError(Ctor, code, message) {
  const error = new Ctor(message);
  error.code = code;
  return error;
}

function invalidToken(label, name) {
  return httpError(TypeError, 'ERR_INVALID_HTTP_TOKEN', `${label} must be a valid HTTP token ["${name}"]`);
}

function validatedHeaderKey(name, value) {
  const key = headerKey(name, value);
  if (typeof key === 'string') return key;
  
  if (key === 1) throw invalidToken('Header name', name);
  if (key === 2) throw httpError(TypeError, 'ERR_HTTP_INVALID_HEADER_VALUE', `Invalid value "undefined" for header "${name}"`);
  
  throw httpError(TypeError, 'ERR_INVALID_CHAR', `Invalid character in header content ["${name}"]`);
}

function appendHeaderValue(headers, key, value) {
  if (key === 'set-cookie') {
    if (!headers[key]) headers[key] = [];
    headers[key].push(value);
    return;
  }

  if (headers[key] === undefined) {
    headers[key] = value;
    return;
  }

  if (key === 'cookie') headers[key] += '; ' + value;
  else headers[key] += ', ' + value;
}

function buildHeaders(rawHeaders) {
  const headers = createHeadersObject();
  let i = 0;

  for (i = 0; i + 1 < rawHeaders.length; i += 2) {
    appendHeaderValue(headers, normalizeHeaderName(rawHeaders[i]), rawHeaders[i + 1]);
  }

  return headers;
}

function bufferFrom(value, encoding) {
  if (value === undefined || value === null) return EMPTY_BUFFER;
  if (Buffer.isBuffer(value)) return value;
  if (value && typeof value === 'object' && typeof value.byteLength === 'number') return Buffer.from(value);
  if (typeof value === 'string') return Buffer.from(value, encoding || 'utf8');
  return Buffer.from(String(value), encoding || 'utf8');
}

function appendRawHeader(rawHeaders, name, value) {
  if (Array.isArray(value)) {
    for (let i = 0; i < value.length; i++) rawHeaders.push(name, String(value[i]));
    return;
  }

  rawHeaders.push(name, String(value));
}

function hasResponseBody(method, statusCode) {
  if (method === 'HEAD') return false;
  if (statusCode === 204 || statusCode === 304) return false;
  return true;
}

function applyHeaderObject(target, headers) {
  if (!headers) return;

  if (Array.isArray(headers)) {
    for (let i = 0; i + 1 < headers.length; i += 2) {
      target.setHeader(headers[i], headers[i + 1]);
    }
    return;
  }

  Object.keys(headers).forEach(name => {
    target.setHeader(name, headers[name]);
  });
}

function makeSocketState(server, socket) {
  return {
    server, socket,
    parser: httpParser.createRequestParser(server.maxHeaderSize, server.maxHeadersCount ?? DEFAULT_MAX_HEADERS_COUNT),
    pending: [],
    incoming: null,
    activeResponse: null,
    draining: false,
    paused: false,
    closed: false,
    upgrading: false,
    keepAliveTimer: null,
    active: false,
    awaitingHead: true,
    requestSeq: 0,
    watchSeq: -1,
    watchSince: 0,
    onData: null,
    onError: null,
    onClose: null,
    onTimeout: null
  };
}

function takePendingBuffer(state) {
  const pending = state.pending;
  state.pending = [];
  if (pending.length === 0) return Buffer.alloc(0);
  if (pending.length === 1) return pending[0];
  return Buffer.concat(pending);
}

function detachSocket(server, socket, state) {
  if (state.keepAliveTimer !== null) {
    clearTimeout(state.keepAliveTimer);
    state.keepAliveTimer = null;
  }
  state.closed = true;
  state.upgrading = false;
  state.incoming = null;
  state.activeResponse = null;
  server._socketStates.delete(state);
  if (server._socketStates.size === 0) stopConnectionsCheck(server);
  httpParser.freeRequestParser(state.parser);

  if (state.onData) socket.removeListener('data', state.onData);
  if (state.onError) socket.removeListener('error', state.onError);
  if (state.onClose) socket.removeListener('close', state.onClose);
  if (state.onTimeout) {
    socket.removeListener('timeout', state.onTimeout);
    if (socket.setTimeout) socket.setTimeout(0);
  }
  state.onData = null;
  state.onError = null;
  state.onClose = null;
  state.onTimeout = null;

  if (state.paused) resumeSocket(state);
  if (socket.listenerCount('data') === 0) socket.readableFlowing = null;
}

function expireRequest(server, state) {
  if (state.incoming || state.activeResponse) {
    closeSocket(state.socket);
    return;
  }

  const error = new Error('Request timeout');
  error.code = 'ERR_HTTP_REQUEST_TIMEOUT';
  state.closed = true;
  state.pending = [];
  handleClientError(server, state.socket, error);
}

function checkConnections(server) {
  const now = Date.now();
  const headersTimeout = server.headersTimeout;
  const requestTimeout = server.requestTimeout;

  for (const state of server._socketStates) {
    const receivingHeaders = !state.incoming && !state.activeResponse && state.awaitingHead;
    if (state.closed || (!receivingHeaders && !state.incoming)) {
      state.watchSeq = -1;
      continue;
    }

    if (state.watchSeq !== state.requestSeq) {
      state.watchSeq = state.requestSeq;
      state.watchSince = now;
      continue;
    }

    const waited = now - state.watchSince;
    if (receivingHeaders && headersTimeout > 0 && waited >= headersTimeout) expireRequest(server, state);
    else if (requestTimeout > 0 && waited >= requestTimeout) expireRequest(server, state);
  }
}

function startConnectionsCheck(server) {
  if (server._connectionsCheck) return;
  const interval = server.connectionsCheckingInterval;
  if (!(interval > 0)) return;
  server._connectionsCheck = setInterval(checkConnections, interval, server);
  server._connectionsCheck.unref?.();
}

function stopConnectionsCheck(server) {
  if (!server._connectionsCheck) return;
  clearInterval(server._connectionsCheck);
  server._connectionsCheck = null;
}

function checkKeepAlive(state) {
  state.keepAliveTimer = null;
  if (state.closed || state.incoming || state.activeResponse) return;

  if (state.active) {
    state.active = false;
    armKeepAlive(state);
  } else closeSocket(state.socket);
}

function armKeepAlive(state) {
  const timeout = state.server.keepAliveTimeout;
  if (!(timeout > 0)) return;
  state.active = false;
  state.keepAliveTimer = setTimeout(checkKeepAlive, timeout, state);
  state.keepAliveTimer.unref?.();
}

function pauseSocket(state) {
  if (state.paused) return;
  state.paused = true;
  state.socket.pause();
}

function resumeSocket(state) {
  if (!state.paused) return;
  state.paused = false;
  state.socket.resume();
}

function connResetError(message) {
  const error = new Error(message);
  error.code = 'ECONNRESET';
  return error;
}

function closeSocket(socket) {
  if (!socket || socket.destroyed) return;
  if (typeof socket.destroy === 'function') socket.destroy();
  else if (typeof socket.end === 'function') socket.end();
}

function appendSocketChunk(buffered, chunk) {
  const next = bufferFrom(chunk);
  if (buffered.length === 0) return next;
  return Buffer.concat([buffered, next]);
}

function plainResponse(status) {
  const text = STATUS_CODES[status];
  return httpWriter.writeBasicResponse(status, text, 'text/plain;charset=UTF-8', text, false);
}

function clientErrorResponse(code) {
  if (code === 'HPE_HEADER_OVERFLOW') return plainResponse(431);
  if (code === 'HPE_CHUNK_EXTENSIONS_OVERFLOW') return plainResponse(413);
  if (code === 'ERR_HTTP_REQUEST_TIMEOUT') return plainResponse(408);
  return plainResponse(400);
}

function handleClientError(server, socket, error) {
  if (server.listenerCount('clientError') > 0) {
    server.emit('clientError', error, socket);
    return;
  }

  if (socket && !socket.destroyed) socket.end(clientErrorResponse(error?.code));
}

function clientNotImplemented() {
  throw new Error('node:http client transport is not implemented yet');
}

function isURLLike(value) {
  return !!value && typeof value === 'object' && typeof value.href === 'string';
}

function cloneOptionObject(value) {
  return value && typeof value === 'object' ? { ...value } : {};
}

function normalizeRequestArgs(input, options, callback) {
  let resolvedInput = input;
  let resolvedOptions = options;
  let resolvedCallback = callback;

  if (typeof resolvedOptions === 'function') {
    resolvedCallback = resolvedOptions;
    resolvedOptions = undefined;
  }

  if (typeof resolvedInput === 'function' || resolvedInput === undefined || resolvedInput === null) {
    resolvedCallback = typeof resolvedInput === 'function' ? resolvedInput : resolvedCallback;
    resolvedInput = undefined;
  }

  return {
    input: resolvedInput,
    options: cloneOptionObject(resolvedOptions),
    callback: resolvedCallback
  };
}

function defaultPortForProtocol(protocol) {
  return protocol === 'https:' ? 443 : 80;
}

function hostIncludesExplicitPort(host) {
  if (host === undefined || host === null) return false;
  const value = String(host);
  const bracketEnd = value.lastIndexOf(']');
  const colonIndex = value.lastIndexOf(':');
  if (!value.startsWith('[') && value.indexOf(':') !== colonIndex) return false;
  return colonIndex > bracketEnd;
}

function buildRequestOptions(input, options) {
  const requestOptions = cloneOptionObject(options);

  if (typeof input === 'string' || isURLLike(input)) {
    const url = new URL(String(input));
    if (requestOptions.protocol === undefined) requestOptions.protocol = url.protocol;
    if (requestOptions.hostname === undefined && requestOptions.host === undefined) {
      requestOptions.hostname = url.hostname;
    }
    if (requestOptions.port === undefined && url.port) requestOptions.port = url.port;
    if (requestOptions.path === undefined) requestOptions.path = `${url.pathname}${url.search}`;
    if (requestOptions.auth === undefined && url.username) {
      requestOptions.auth = url.password ? `${url.username}:${url.password}` : url.username;
    }
  } else if (input && typeof input === 'object') {
    Object.assign(requestOptions, input);
  }

  if (!requestOptions.protocol) requestOptions.protocol = 'http:';
  if (!requestOptions.method) requestOptions.method = 'GET';
  if (!requestOptions.path) requestOptions.path = '/';
  if (
    (requestOptions.port === undefined || requestOptions.port === null || requestOptions.port === '') &&
    !hostIncludesExplicitPort(requestOptions.host)
  ) {
    requestOptions.port = defaultPortForProtocol(requestOptions.protocol);
  }

  return requestOptions;
}

const SIMPLE_HOSTNAME = /^[A-Za-z0-9.-]+$/;
const SIMPLE_PORT = /^[0-9]{1,5}$/;
const INVALID_HOST_CHAR = /[\x00-\x20\x7f\/\\?#@]/;

function validateRequestHost(host) {
  if (!host || INVALID_HOST_CHAR.test(host) || !isFieldValue(host))
    throw httpError(TypeError, 'ERR_INVALID_CHAR', 'Invalid character in header content ["Host"]');
}

function buildRequestUrl(options, host) {
  const protocol = options.protocol || 'http:';
  const port = options.port;
  const path = options.path === undefined || options.path === null ? '/' : String(options.path);
  const simpleHost = SIMPLE_HOSTNAME.test(host);
  if (!simpleHost) validateRequestHost(host);

  if (
    !options.auth && simpleHost &&
    (port === undefined || port === null || port === '' || (SIMPLE_PORT.test(String(port)) && Number(port) <= 65535)) &&
    path.charCodeAt(0) === 47 && path.charCodeAt(1) !== 47 && path.charCodeAt(1) !== 92 &&
    (protocol === 'http:' || protocol === 'https:')
  ) {
    const authority = port === undefined || port === null || port === '' ? host : `${host}:${port}`;
    return new URL(`${protocol}//${authority}${path}`).toString();
  }

  const authority = net.isIPv6(host) ? `[${host}]` : host;
  const base = new URL(`${protocol}//${authority}/`);

  if (port !== undefined && port !== null && port !== '') base.port = String(port);

  if (options.auth) {
    const auth = String(options.auth);
    const sep = auth.indexOf(':');
    if (sep === -1) base.username = auth;
    else {
      base.username = auth.slice(0, sep);
      base.password = auth.slice(sep + 1);
    }
  }

  return new URL(String(options.path || '/'), base).toString();
}

function createAbortError(message) {
  const error = new Error(message || 'The operation was aborted');
  error.name = 'AbortError';
  return error;
}

function isFetchFramingHeader(name) {
  return name === 'connection' || name === 'content-length' || name === 'keep-alive' || name === 'transfer-encoding';
}

function buildRequestHeadersObject(headers) {
  const normalized = createHeadersObject();

  if (!headers) return normalized;
  Object.keys(headers).forEach(name => {
    if (isFetchFramingHeader(name)) return;
    const value = headers[name];
    normalized[name] = Array.isArray(value) ? value.join(', ') : String(value);
  });
  return normalized;
}

function buildHeadersFromFetch(response) {
  const headers = createHeadersObject();
  const rawHeaders = [];

  for (const [name, value] of response.headers.entries()) {
    rawHeaders.push(name, value);
    appendHeaderValue(headers, normalizeHeaderName(name), value);
  }
  
  return { headers, rawHeaders };
}

function getFetchBody(chunks) {
  if (!chunks || chunks.length === 0) return undefined;
  if (chunks.length === 1) return chunks[0];
  return Buffer.concat(chunks);
}

function bodyLengthFromHeaders(headers) {
  const value = headers && headers['content-length'];
  if (value === undefined || value === null) return null;
  const length = Number(value);
  return Number.isFinite(length) && length >= 0 ? Math.trunc(length) : null;
}

function createSocketBodyReader(socket, initialBody, expectedLength, onDone) {
  const queue = [];
  let pending = null;
  let received = 0;
  let ended = false;
  let failure = null;

  const cleanup = () => {
    socket.removeListener('data', onData);
    socket.removeListener('end', onEnd);
    socket.removeListener('close', onEnd);
    socket.removeListener('error', onError);
  };

  const finish = () => {
    if (ended) return;
    ended = true;
    cleanup();
    if (typeof onDone === 'function') onDone();
    settlePending();
  };

  const fail = error => {
    if (ended) return;
    failure = error;
    ended = true;
    cleanup();
    if (typeof onDone === 'function') onDone();
    settlePending();
  };

  const push = chunk => {
    if (ended) return;
    let bodyChunk = bufferFrom(chunk);
    if (bodyChunk.length === 0) return;

    if (expectedLength !== null) {
      const remaining = expectedLength - received;
      if (remaining <= 0) return finish();
      if (bodyChunk.length > remaining) bodyChunk = bodyChunk.subarray(0, remaining);
    }

    received += bodyChunk.length;
    queue.push(bodyChunk);
    if (expectedLength !== null && received >= expectedLength) finish();
    else settlePending();
  };

  function settlePending() {
    if (!pending) return;
    const { resolve, reject } = pending;
    pending = null;

    if (queue.length > 0) {
      resolve({ done: false, value: queue.shift() });
      return;
    }
    if (failure) reject(failure);
    else if (ended) resolve({ done: true, value: undefined });
    else pending = { resolve, reject };
  }

  const onData = chunk => push(chunk);
  const onEnd = () => finish();
  const onError = error => fail(error);

  socket.on('data', onData);
  socket.on('end', onEnd);
  socket.on('close', onEnd);
  socket.on('error', onError);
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
      fail(reason instanceof Error ? reason : new Error('socket body reader cancelled'));
      return Promise.resolve();
    }
  };
}

function hasUpgradeHeader(headers) {
  const value = headers && headers.upgrade;
  return value !== undefined && value !== null;
}

function formatHostHeader(options) {
  const host = options.host || options.hostname || 'localhost';
  const port = options.port;
  const protocol = options.protocol || 'http:';
  const defaultPort = defaultPortForProtocol(protocol);
  const hostText = String(host);
  const hasExplicitPort = hostIncludesExplicitPort(hostText);
  const isUnbracketedIpv6Literal = hostText.includes(':') && !hostText.startsWith('[') && !hasExplicitPort;

  if (hasExplicitPort || port === undefined || port === null || port === '' || Number(port) === defaultPort) {
    return hostText;
  }

  return isUnbracketedIpv6Literal ? `[${hostText}]:${port}` : `${hostText}:${port}`;
}

function buildRawRequestHeaders(options, headers) {
  const rawHeaders = [];
  const seen = Object.create(null);

  Object.keys(headers).forEach(name => {
    seen[normalizeHeaderName(name)] = true;
    appendRawHeader(rawHeaders, name, headers[name]);
  });

  if (!seen.host) {
    const host = formatHostHeader(options);
    validatedHeaderKey('Host', host);
    appendRawHeader(rawHeaders, 'Host', host);
  }

  return rawHeaders;
}

function parseHttpResponseHead(head) {
  const lines = String(head).split('\r\n');
  const statusLine = lines.shift() || '';
  const match = /^HTTP\/([0-9]+)\.([0-9]+)\s+(\d{3})(?:\s+(.*))?$/.exec(statusLine);
  if (!match) throw new Error('Invalid HTTP response');

  const rawHeaders = [];
  for (const line of lines) {
    if (!line) continue;
    const sep = line.indexOf(':');
    if (sep === -1) continue;
    rawHeaders.push(line.slice(0, sep), line.slice(sep + 1).trimStart());
  }

  return {
    statusCode: Number(match[3]),
    statusMessage: match[4] || STATUS_CODES[Number(match[3])] || '',
    httpVersion: `${match[1]}.${match[2]}`,
    httpVersionMajor: Number(match[1]),
    httpVersionMinor: Number(match[2]),
    rawHeaders,
    headers: buildHeaders(rawHeaders)
  };
}

// compatibility stub only
function createAgentState() {
  return Object.create(null);
}

export class OutgoingMessage extends EventEmitter {}

class FetchIncomingMessage extends Readable {
  constructor(response) {
    super();
    const { headers, rawHeaders } = buildHeadersFromFetch(response);

    this.socket = null;
    this.connection = null;
    this.statusCode = response.status;
    this.statusMessage = response.statusText || STATUS_CODES[response.status] || '';
    this.headers = headers;
    this.rawHeaders = rawHeaders;
    this.httpVersion = '1.1';
    this.httpVersionMajor = 1;
    this.httpVersionMinor = 1;
    this.complete = false;
    this.aborted = false;
    
    this.url = response.url;
    this._reader = response.body && typeof response.body.getReader === 'function' ? response.body.getReader() : null;
  }

  _read() {
    const reader = this._reader;
    if (!reader) {
      this.complete = true;
      this.push(null);
      return;
    }

    reader.read().then(({ done, value }) => {
      if (this.destroyed) return;
      if (done) {
        this.complete = true;
        this.push(null);
        return;
      }
      if (value && value.byteLength > 0) this.push(Buffer.from(value));
      else this._read();
    }, error => {
      if (this.destroyed) return;
      this.aborted = true;
      this.destroy(error);
    });
  }

  _destroy(error, callback) {
    if (!this.complete) {
      this.aborted = true;
      if (this._reader && typeof this._reader.cancel === 'function') {
        Promise.resolve(this._reader.cancel(error)).catch(() => {});
      }
    }
    callback(error);
  }
}

export class ClientRequest extends OutgoingMessage {
  constructor(options = {}, callback) {
    super();

    this.agent = options.agent ?? globalAgent;
    this.method = String(options.method || 'GET').toUpperCase();
    if (!isToken(this.method)) throw invalidToken('Method', this.method);
    
    this.protocol = options.protocol || 'http:';
    const host = options.host;
    const hostname = options.hostname;
    
    this.hostname = String(hostname || host || 'localhost');
    this.host = !host || !hostname ? this.hostname : String(host);
    if (this.host !== this.hostname) validateRequestHost(this.host);

    this.port = options.port ?? defaultPortForProtocol(this.protocol);
    this.path = options.path || '/';
    
    if (INVALID_PATH_CHAR.test(String(this.path)))
      throw httpError(TypeError, 'ERR_UNESCAPED_CHARACTERS', 'Request path contains unescaped characters');
    
    this.servername = options.servername;
    this.ALPNProtocols = options.ALPNProtocols;
    this.createConnection = options.createConnection;
    this.socket = null;
    this.connection = null;
    this.destroyed = false;
    this.aborted = false;
    this.finished = false;
    this.reusedSocket = false;
    this._headers = createHeadersObject();
    this._bodyChunks = [];
    this._bodyStream = null;
    this._flushScheduled = false;
    this._responded = false;
    this._controller = typeof AbortController === 'function' ? new AbortController() : null;
    this._timeout = 0;
    this._timeoutHandle = null;
    this._dispatchStarted = false;
    this._requestUrl = buildRequestUrl(options, this.hostname);
    this._closeEmitted = false;
    this._timedOut = false;
    this._socket = null;
    this._upgradeBuffer = Buffer.alloc(0);

    if (options.headers) {
      Object.keys(options.headers).forEach(name => {
        this.setHeader(name, options.headers[name]);
      });
    }

    if (typeof callback === 'function') this.once('response', callback);
    if (options.timeout !== undefined) this.setTimeout(options.timeout);
  }

  _emitClose() {
    if (this._closeEmitted) return;
    this._closeEmitted = true;
    this.emit('close');
  }

  _clearTimeoutTimer() {
    if (!this._timeoutHandle) return;
    clearTimeout(this._timeoutHandle);
    this._timeoutHandle = null;
  }

  _armTimeoutTimer() {
    this._clearTimeoutTimer();
    if (!(this._timeout > 0)) return;

    this._timeoutHandle = setTimeout(() => {
      if (this.destroyed) return;
      this._timedOut = true;
      this.emit('timeout');
      if (this._controller) this._controller.abort(createAbortError('Request timed out'));
    }, this._timeout);
  }

  _dispatch(streaming) {
    if (this._dispatchStarted || this.destroyed) return;
    this._dispatchStarted = true;
    this._armTimeoutTimer();

    if (hasUpgradeHeader(this._headers)) {
      this._dispatchUpgrade();
      return;
    }

    const init = {
      method: this.method,
      headers: buildRequestHeadersObject(this._headers),
      signal: this._controller ? this._controller.signal : undefined
    };

    if (streaming) {
      init.body = new ReadableStream({ start: controller => (this._bodyStream = controller) });
      init.duplex = 'half';
    } else init.body = getFetchBody(this._bodyChunks);

    Promise.resolve()
      .then(async () => {
        const response = await fetch(this._requestUrl, init);

        if (this.destroyed) return;
        this._clearTimeoutTimer();
        this._responded = true;

        const incoming = new FetchIncomingMessage(response);
        incoming.on('close', () => {
          this._emitClose();
        });

        this.emit('response', incoming);
      })
      .catch(error => {
        this._clearTimeoutTimer();
        if (this.destroyed) return;
        if (this._timedOut) {
          this._emitClose();
          return;
        }
        this.emit('error', error);
        this._emitClose();
      });
  }

  _dispatchUpgrade() {
    const connectOptions = {
      ...this.agent?.options,
      host: this.hostname || this.host,
      hostname: this.hostname || this.host,
      port: this.port,
      servername: this.servername,
      ALPNProtocols: this.ALPNProtocols
    };
    const createConnection =
      typeof this.createConnection === 'function' ? this.createConnection : this.protocol === 'https:' ? tls.connect : net.connect;

    let socket;
    try {
      socket = createConnection(connectOptions);
    } catch (error) {
      this._clearTimeoutTimer();
      this.emit('error', error);
      this._emitClose();
      return;
    }

    this._socket = socket;
    this.socket = socket;
    this.connection = socket;
    this.emit('socket', socket);

    const onConnect = () => {
      if (this.destroyed) return;

      const rawHeaders = buildRawRequestHeaders(this, this._headers);
      let head = `${this.method} ${this.path || '/'} HTTP/1.1\r\n`;
      for (let i = 0; i + 1 < rawHeaders.length; i += 2) {
        head += `${rawHeaders[i]}: ${rawHeaders[i + 1]}\r\n`;
      }
      head += '\r\n';
      socket.write(head);
    };

    const cleanup = () => {
      socket.removeListener('data', onData);
      socket.removeListener('error', onError);
      socket.removeListener('end', onEnd);
      socket.removeListener('close', onClose);
      socket.removeListener('connect', onConnect);
      socket.removeListener('secureConnect', onConnect);
    };

    const fail = error => {
      this._clearTimeoutTimer();
      if (this.destroyed) return;
      this.destroyed = true;
      cleanup();
      this._upgradeBuffer = Buffer.alloc(0);
      closeSocket(socket);
      this.emit('error', error);
      this._emitClose();
    };

    const onError = error => fail(error);
    const onEnd = () => fail(new Error('socket hang up'));
    const onClose = () => {
      if (!this.destroyed) fail(new Error('socket hang up'));
    };

    const onData = chunk => {
      if (this.destroyed) return;

      this._upgradeBuffer = appendSocketChunk(this._upgradeBuffer, chunk);
      const headerEnd = this._upgradeBuffer.indexOf('\r\n\r\n');
      if (headerEnd === -1 && this._upgradeBuffer.length > maxHeaderSize) {
        fail(new Error('HTTP response header exceeded maxHeaderSize'));
        return;
      }
      if (headerEnd === -1) return;
      if (headerEnd + 4 > maxHeaderSize) {
        fail(new Error('HTTP response header exceeded maxHeaderSize'));
        return;
      }

      const headText = this._upgradeBuffer.subarray(0, headerEnd).toString('latin1');
      const rest = this._upgradeBuffer.subarray(headerEnd + 4);
      this._upgradeBuffer = Buffer.alloc(0);
      this._clearTimeoutTimer();
      cleanup();

      let response;
      try {
        response = parseHttpResponseHead(headText);
      } catch (error) {
        fail(error);
        return;
      }

      this._responded = true;
      if (response.statusCode === 101) {
        this.emit('upgrade', response, socket, rest);
      } else {
        const bodyLength = bodyLengthFromHeaders(response.headers);
        const incoming = new FetchIncomingMessage({
          status: response.statusCode,
          statusText: response.statusMessage,
          headers: new Map(Object.entries(response.headers)),
          body: {
            getReader: () => createSocketBodyReader(socket, rest, bodyLength, () => closeSocket(socket))
          },
          url: this._requestUrl
        });
        incoming.rawHeaders = response.rawHeaders;
        incoming.httpVersion = response.httpVersion;
        incoming.httpVersionMajor = response.httpVersionMajor;
        incoming.httpVersionMinor = response.httpVersionMinor;
        this.emit('response', incoming);
      }
    };

    socket.on('data', onData);
    socket.on('error', onError);
    socket.on('end', onEnd);
    socket.on('close', onClose);

    if (this.protocol === 'https:') socket.once('secureConnect', onConnect);
    else socket.once('connect', onConnect);
  }

  _drainBody() {
    const body = getFetchBody(this._bodyChunks);
    this._bodyChunks = [];
    if (body && body.length > 0) this._bodyStream.enqueue(body);
  }

  _flushBody() {
    this._flushScheduled = false;
    if (this.destroyed || this.finished) return;
    this._dispatch(true);
    if (this._bodyStream) this._drainBody();
  }

  setHeader(name, value) {
    this._headers[validatedHeaderKey(name, value)] = value;
    return this;
  }

  getHeader(name) {
    return this._headers[normalizeHeaderName(name)];
  }

  getHeaders() {
    return { ...this._headers };
  }

  removeHeader(name) {
    delete this._headers[normalizeHeaderName(name)];
    return this;
  }

  setTimeout(msecs, callback) {
    this._timeout = Number(msecs) || 0;
    if (typeof callback === 'function') this.on('timeout', callback);
    if (this._dispatchStarted && !this.destroyed) this._armTimeoutTimer();
    return this;
  }

  setNoDelay() {
    return this;
  }

  setSocketKeepAlive() {
    return this;
  }

  write(chunk, encoding, callback) {
    if (this.finished) throw new Error('write after end');
    if (this.destroyed) return false;
    this._bodyChunks.push(bufferFrom(chunk, typeof encoding === 'string' ? encoding : undefined));
    if (!this._flushScheduled && !hasUpgradeHeader(this._headers)) {
      this._flushScheduled = true;
      queueMicrotask(() => this._flushBody());
    }
    if (typeof encoding === 'function') callback = encoding;
    if (typeof callback === 'function') callback();
    return true;
  }

  end(chunk, encoding, callback) {
    if (this.finished) return this;
    if (typeof chunk === 'function') {
      callback = chunk;
      chunk = undefined;
      encoding = undefined;
    } else if (typeof encoding === 'function') {
      callback = encoding;
      encoding = undefined;
    }

    if (chunk !== undefined && chunk !== null) {
      if (this.destroyed) return this;
      this._bodyChunks.push(bufferFrom(chunk, encoding));
    }

    if (this._bodyStream && !this.destroyed) {
      this._drainBody();
      this._bodyStream.close();
    }
    this.finished = true;
    this.emit('finish');
    if (typeof callback === 'function') callback();
    this._dispatch(false);
    return this;
  }

  abort() {
    return this.destroy(createAbortError('Request aborted'));
  }

  destroy(error) {
    if (this.destroyed) return this;
    this.destroyed = true;
    this.aborted = true;
    this._clearTimeoutTimer();
    if (this._socket && typeof this._socket.destroy === 'function') this._socket.destroy();
    if (this._controller) this._controller.abort(error || createAbortError('Request destroyed'));
    if (!error && !this._responded) error = connResetError('socket hang up');
    setImmediate(() => {
      if (error) this.emit('error', error);
      this._emitClose();
    });
    return this;
  }
}

export class Agent extends EventEmitter {
  constructor(options = {}) {
    super();
    this.options = options && typeof options === 'object' ? options : {};
    this.requests = createAgentState();
    this.sockets = createAgentState();
    this.freeSockets = createAgentState();
    this.keepAlive = !!this.options.keepAlive;
    this.keepAliveMsecs = this.options.keepAliveMsecs ?? 1000;
    this.maxSockets = this.options.maxSockets ?? Infinity;
    this.maxFreeSockets = this.options.maxFreeSockets ?? 256;
    this.maxTotalSockets = this.options.maxTotalSockets ?? Infinity;
    this.totalSocketCount = 0;
    this.defaultPort = 80;
    this.protocol = 'http:';
    this.scheduling = this.options.scheduling ?? 'lifo';
  }

  createConnection() {
    clientNotImplemented();
  }

  createSocket(_options, callback) {
    const error = new Error('node:http Agent client transport is not implemented yet');
    if (typeof callback === 'function') callback(error);
    else throw error;
  }

  addRequest() {
    clientNotImplemented();
  }

  removeSocket() {}

  keepSocketAlive() {
    return false;
  }

  reuseSocket() {}

  destroy() {
    return this;
  }

  getName(options = {}) {
    if (options.socketPath) return String(options.socketPath);
    const host = options.host ?? 'localhost';
    const port = options.port ?? this.defaultPort;
    const localAddress = options.localAddress ? `:${options.localAddress}` : '';
    const family = options.family ? `:${options.family}` : '';
    return `${host}:${port}${localAddress}${family}`;
  }
}

export const globalAgent = new Agent();

export class IncomingMessage extends Readable {
  constructor(socket, parsed, socketState) {
    super();
    this.socket = socket;
    this.connection = socket;
    this.method = parsed.method;
    this.url = parsed.target;
    this.rawHeaders = parsed.rawHeaders || [];
    this.headers = buildHeaders(this.rawHeaders);
    this.httpVersion = parsed.httpVersion;
    this.httpVersionMajor = parsed.httpVersionMajor;
    this.httpVersionMinor = parsed.httpVersionMinor;
    this._keepAlive = !!parsed.keepAlive;
    this._socketState = socketState;
    this._consuming = false;
    this._dumped = false;
    this.complete = false;
    this.aborted = false;
    this.upgrade = false;
  }

  _read() {
    this._consuming = true;
    const state = this._socketState;
    if (state && state.incoming === this) resumeSocket(state);
  }

  _pushBody(chunk) {
    this._bodyPushed = true;
    return this.destroyed || this.push(chunk);
  }

  _finishBody() {
    this.complete = true;
    if (!this.destroyed) this.push(null);
  }

  _dump() {
    if (this._dumped) return;
    this._dumped = true;
    this.removeAllListeners('data');
    this.resume();
  }

  _destroy(error, callback) {
    const res = this._responseToClose;
    this._responseToClose = false;
    if (!this.readableEnded || !this.complete) {
      this.aborted = true;
      this.emit('aborted');
    }
    if (this.aborted && this.socket && !this.socket.destroyed) this.socket.destroy(error);
    if (res) res._emitClose();
    callback(error && this.listenerCount('error') > 0 ? error : null);
  }

  setTimeout(msecs, callback) {
    if (this.socket && this.socket.setTimeout) this.socket.setTimeout(msecs, callback);
    return this;
  }
}

IncomingMessage.prototype._responseToClose = null;
IncomingMessage.prototype._bodyPushed = false;

function emitResponseClose(res) {
  res._emitClose();
}

function finishResponse(res, req, state, keepAlive, callback) {
  if (typeof callback === 'function') callback();
  res.writableFinished = true;
  res.emit('finish');

  const drained = !req._consuming;
  if (drained) req._dump();

  if (drained && req.complete && req._responseToClose === null && (!req._bodyPushed || req.readableLength === 0)) {
    req._responseToClose = res;
  } else process.nextTick(emitResponseClose, res);

  if (keepAlive && !state.closed) {
    if (!state.incoming) resumeSocket(state);
    state.server._drainSocket(res.socket, state);
    if (state.keepAliveTimer === null) armKeepAlive(state);
  }
}

export class ServerResponse extends EventEmitter {
  constructor(req, socket, socketState) {
    super();
    this.req = req;
    this.socket = socket;
    this.connection = socket;
    this.statusCode = 200;
    this.statusMessage = undefined;
    this.sendDate = true;
    this.strictContentLength = false;
    this.headersSent = false;
    this.writableEnded = false;
    this.writableFinished = false;
    this.finished = false;
    this._headerData = null;
    this._pendingHead = null;
    this._headers = createHeadersObject();
    this._headerNames = createHeadersObject();
    this._socketState = socketState;
    this._streaming = false;
    this._chunked = false;
    this._keepAlive = false;
    this._expectContinue = false;
    this._sent100 = false;
  }

  _emitClose() {
    if (this.closed) return;
    this.closed = true;
    this.emit('close');
  }

  destroy(error) {
    if (this.destroyed) return this;
    this.destroyed = true;
    if (this.socket && !this.socket.destroyed) this.socket.destroy(error);
    return this;
  }

  get _header() {
    const header = this._headerData;
    if (header === null || typeof header === 'string') return header;
    return (this._headerData = header.toString('latin1'));
  }

  set _header(value) {
    this._headerData = value;
  }

  setHeader(name, value) {
    const key = validatedHeaderKey(name, value);
    this._headers[key] = value;
    this._headerNames[key] = name;
    return this;
  }

  getHeader(name) {
    return this._headers[normalizeHeaderName(name)];
  }

  getHeaders() {
    const copy = createHeadersObject();
    Object.keys(this._headers).forEach(key => {
      copy[key] = this._headers[key];
    });
    return copy;
  }

  getHeaderNames() {
    return Object.keys(this._headers);
  }

  hasHeader(name) {
    return this._headers[normalizeHeaderName(name)] !== undefined;
  }

  appendHeader(name, value) {
    const key = validatedHeaderKey(name, value);
    const existing = this._headers[key];
    if (existing === undefined) {
      this._headers[key] = value;
    } else if (Array.isArray(existing)) {
      if (Array.isArray(value)) existing.push(...value);
      else existing.push(value);
    } else {
      this._headers[key] = Array.isArray(value) ? [existing, ...value] : [existing, value];
    }
    if (!this._headerNames[key]) this._headerNames[key] = String(name);
    return this;
  }

  removeHeader(name) {
    const key = normalizeHeaderName(name);
    delete this._headers[key];
    delete this._headerNames[key];
    return this;
  }

  writeHead(statusCode, statusMessage, headers, bodySize) {
    if (this.headersSent) return this;

    if (typeof statusMessage === 'object' && statusMessage !== null) {
      headers = statusMessage;
      statusMessage = undefined;
    }

    this.statusCode = statusCode | 0;

    if (typeof statusMessage === 'string') {
      this.statusMessage = statusMessage;
    }

    if (this.statusMessage !== undefined && !isFieldValue(String(this.statusMessage)))
      throw httpError(TypeError, 'ERR_INVALID_CHAR', 'Invalid character in statusMessage');

    if (headers) {
      applyHeaderObject(this, headers);
    }

    let chunked = this._streaming;
    let size = 0;

    if (!chunked) {
      if (bodySize !== undefined) size = bodySize;
      else {
        const length = this.getHeader('content-length');
        if (length !== undefined) size = Number(length) || 0;
        else chunked = hasResponseBody(this.req && this.req.method, this.statusCode);
      }
    }

    this._writeHead(chunked, size);

    return this;
  }

  _rawHeaders() {
    const rawHeaders = [];
    const headers = this._headers;
    const headerNames = this._headerNames;

    for (const key in headers) appendRawHeader(rawHeaders, headerNames[key] || key, headers[key]);
    if (this.sendDate && headers.date === undefined) rawHeaders.push('Date', utcDate());

    return rawHeaders;
  }

  _implicitHeader() {
    this.writeHead(this.statusCode);
  }

  writeContinue(callback) {
    this.socket.write('HTTP/1.1 100 Continue\r\n\r\n', 'latin1', callback);
    this._sent100 = true;
  }

  _shouldKeepAlive() {
    if (this._expectContinue && !this._sent100) return false;
    const connection = this.getHeader('connection');
    if (typeof connection === 'string') {
      if (connection.toLowerCase() === 'close') return false;
      if (connection.toLowerCase() === 'keep-alive') return true;
    }

    return !!(this.req && this.req._keepAlive);
  }

  _writeHead(bodyIsStream, bodySize) {
    if (this.headersSent) return;

    const statusText = this.statusMessage || STATUS_CODES[this.statusCode] || httpWriter.defaultStatusText(this.statusCode);
    const keepAlive = this._shouldKeepAlive();
    const head = httpWriter.writeHead(this.statusCode, statusText, this._rawHeaders(), bodyIsStream, bodySize, keepAlive);

    this.headersSent = true;
    this._chunked = !!bodyIsStream;
    this._keepAlive = keepAlive;
    this._headerData = head;
    this._pendingHead = head;
  }

  _send(...parts) {
    if (this._pendingHead !== null) {
      parts.unshift(this._pendingHead);
      this._pendingHead = null;
    }

    const length = parts.reduce((total, part) => total + part.length, 0);
    if (length === 0) return;
    if (parts.length > 1 && length <= MAX_JOINED_WRITE) this.socket.write(Buffer.concat(parts, length));
    else for (const part of parts) if (part.length > 0) this.socket.write(part);
  }

  flushHeaders() {
    if (!this.headersSent) this._implicitHeader();
    this._send();
  }

  write(chunk, encoding, callback) {
    if (this.destroyed) {
      const done = typeof encoding === 'function' ? encoding : callback;
      if (typeof done === 'function') process.nextTick(done, httpError(Error, 'ERR_STREAM_DESTROYED', 'Cannot call write after a stream was destroyed'));
      return false;
    }

    const body = hasResponseBody(this.req && this.req.method, this.statusCode)
      ? bufferFrom(chunk, typeof encoding === 'string' ? encoding : undefined)
      : EMPTY_BUFFER;

    this._streaming = true;

    if (typeof encoding === 'function') callback = encoding;
    if (!this.headersSent) this.writeHead(this.statusCode, this.statusMessage, null, 0);

    this._send(this._chunked && body.length > 0 ? httpWriter.writeChunk(body) : body);
    if (typeof callback === 'function') callback();
    return true;
  }

  end(chunk, encoding, callback) {
    let body = EMPTY_BUFFER;
    let keepAlive = false;

    if (this.writableEnded) return this;
    if (typeof chunk === 'function') {
      callback = chunk;
      chunk = undefined;
      encoding = undefined;
    }
    if (typeof encoding === 'function') {
      callback = encoding;
      encoding = undefined;
    }

    if (this.destroyed || this.socket.readyState === 'closed') {
      this.writableEnded = true;
      this.finished = true;
      return this;
    }

    if (hasResponseBody(this.req && this.req.method, this.statusCode)) {
      body = bufferFrom(chunk, typeof encoding === 'string' ? encoding : undefined);
    }

    if (!this.headersSent) this.writeHead(this.statusCode, this.statusMessage, null, body.length);

    if (!this._chunked) this._send(body);
    else if (body.length > 0) this._send(httpWriter.writeChunk(body), httpWriter.writeFinalChunk());
    else this._send(httpWriter.writeFinalChunk());

    this.writableEnded = true;
    this.finished = true;

    const state = this._socketState;
    keepAlive = !state.server._closing && this._keepAlive;
    state.activeResponse = null;
    const req = this.req;
    if (!keepAlive) this.socket.end();

    process.nextTick(finishResponse, this, req, state, keepAlive, callback);
    return this;
  }

  setTimeout(msecs, callback) {
    if (this.socket && this.socket.setTimeout) this.socket.setTimeout(msecs, callback);
    return this;
  }
}

ServerResponse.prototype.destroyed = false;
ServerResponse.prototype.closed = false;

export class Server extends net.Server {
  constructor(options, requestListener) {
    const serverOptions = typeof options === 'function' ? undefined : options;
    const onRequest = typeof options === 'function' ? options : requestListener;

    super(serverOptions);
    this._initHttpServer(serverOptions);

    this.on('connection', socket => {
      this._attachSocket(socket);
    });

    if (typeof onRequest === 'function') this.on('request', onRequest);
  }

  _initHttpServer(options) {
    this.timeout = 0;
    this.headersTimeout = options?.headersTimeout ?? DEFAULT_HEADERS_TIMEOUT;
    this.requestTimeout = options?.requestTimeout ?? DEFAULT_REQUEST_TIMEOUT;
    this.keepAliveTimeout = options?.keepAliveTimeout ?? DEFAULT_KEEP_ALIVE_TIMEOUT;
    this.connectionsCheckingInterval = options?.connectionsCheckingInterval ?? DEFAULT_CONNECTIONS_CHECKING_INTERVAL;
    this.maxHeadersCount = null;
    this.maxHeaderSize = options?.maxHeaderSize > 0 ? options.maxHeaderSize : maxHeaderSize;
    this.requireHostHeader = options?.requireHostHeader !== false;
    this._socketStates = new Set();
    this._closing = false;
  }

  _attachSocket(socket) {
    const state = makeSocketState(this, socket);
    this._socketStates.add(state);
    startConnectionsCheck(this);

    if (this.timeout > 0 && socket.setTimeout) {
      state.onTimeout = () => {
        this.emit('timeout', socket);
      };
      socket.setTimeout(this.timeout, state.onTimeout);
    }

    state.onData = chunk => {
      state.active = true;
      state.pending.push(bufferFrom(chunk));
      this._drainSocket(socket, state);
    };

    state.onError = error => {
      handleClientError(this, socket, error);
    };

    state.onClose = () => {
      const res = state.activeResponse;
      if (state.keepAliveTimer !== null) {
        clearTimeout(state.keepAliveTimer);
        state.keepAliveTimer = null;
      }
      state.closed = true;
      state.upgrading = false;
      state.pending = [];
      state.incoming = null;
      state.activeResponse = null;
      this._socketStates.delete(state);
      if (this._socketStates.size === 0) stopConnectionsCheck(this);
      httpParser.freeRequestParser(state.parser);
      if (res) {
        if (!res.req.destroyed) res.req.destroy(connResetError('aborted'));
        res.destroyed = true;
        res._emitClose();
      }
    };

    socket.on('data', state.onData);
    socket.on('error', state.onError);
    socket.on('close', state.onClose);
  }

  listen(...args) {
    this._closing = false;
    return super.listen(...args);
  }

  close(callback) {
    this._closing = true;
    this.closeIdleConnections();
    return super.close(callback);
  }

  async [Symbol.asyncDispose]() {
    await new Promise((resolve, reject) => this.close(err => (err ? reject(err) : resolve())));
  }

  closeAllConnections() {
    for (const state of [...this._socketStates]) {
      closeSocket(state.socket);
    }
    return this;
  }

  closeIdleConnections() {
    for (const state of [...this._socketStates]) {
      if (state.closed || state.upgrading) continue;
      if (state.activeResponse && !state.activeResponse.writableEnded) continue;
      closeSocket(state.socket);
    }
    return this;
  }

  _drainSocket(socket, state) {
    if (state.draining) return;
    state.draining = true;

    try {
      while (!state.closed && state.pending.length > 0) {
        if (!state.incoming && state.activeResponse && !state.activeResponse.writableEnded) {
          pauseSocket(state);
          return;
        }

        const chunk = state.pending[0];
        let result = null;

        try {
          result = httpParser.feedRequestParser(state.parser, chunk);
        } catch (error) {
          state.closed = true;
          state.pending = [];
          handleClientError(this, socket, error);
          return;
        }

        if (result.consumed < chunk.length) state.pending[0] = chunk.subarray(result.consumed);
        else state.pending.shift();

        if (result.head) this._startRequest(socket, state, result.head);
        else if (result.begun) state.awaitingHead = true;

        if (state.closed) return;

        const req = state.incoming;
        if (!req) continue;

        const body = result.body ?? (result.bodyEnd > result.bodyStart ? chunk.subarray(result.bodyStart, result.bodyEnd) : null);
        if (body && !req._pushBody(body) && !state.upgrading) pauseSocket(state);

        if (result.complete) {
          state.incoming = null;
          state.requestSeq++;
          req._finishBody();
          if (state.upgrading) {
            req._socketState = null;
            const upgradeHead = takePendingBuffer(state);
            detachSocket(this, socket, state);
            this.emit(req.method === 'CONNECT' ? 'connect' : 'upgrade', req, socket, upgradeHead);
            return;
          }
          if (!state.activeResponse) resumeSocket(state);
        }
      }
    } finally {
      state.draining = false;
    }
  }

  _startRequest(socket, state, head) {
    if (head.upgrade) {
      const eventName = head.method === 'CONNECT' ? 'connect' : 'upgrade';
      if (this.listenerCount(eventName) > 0) {
        const req = new IncomingMessage(socket, head, state);
        req.upgrade = true;
        state.incoming = req;
        state.upgrading = true;
        state.awaitingHead = false;
        return;
      }
      if (head.method === 'CONNECT') {
        state.pending = [];
        detachSocket(this, socket, state);
        closeSocket(socket);
        return;
      }
    }

    const req = new IncomingMessage(socket, head, state);
    const res = new ServerResponse(req, socket, state);
    state.incoming = req;
    state.activeResponse = res;
    state.awaitingHead = false;

    if (head.host === null && this.requireHostHeader && head.httpVersionMajor === 1 && head.httpVersionMinor === 1) {
      res.writeHead(400, { Connection: 'close' });
      res.end();
      return;
    }

    if (req.headers.expect !== undefined && req.httpVersionMajor === 1 && req.httpVersionMinor === 1) {
      if (CONTINUE_EXPRESSION.test(req.headers.expect)) {
        res._expectContinue = true;
        if (this.listenerCount('checkContinue') > 0) {
          this.emit('checkContinue', req, res);
          return;
        }
        res.writeContinue();
      } else if (this.listenerCount('checkExpectation') > 0) {
        this.emit('checkExpectation', req, res);
        return;
      } else {
        res.writeHead(417);
        res.end();
        return;
      }
    }

    this.emit('request', req, res);
  }

  setTimeout(msecs, callback) {
    this.timeout = msecs | 0;
    if (typeof callback === 'function') this.on('timeout', callback);
    return this;
  }
}

export function createServer(options, requestListener) {
  return new Server(options, requestListener);
}

export function request(input, options, callback) {
  const normalized = normalizeRequestArgs(input, options, callback);
  const requestOptions = buildRequestOptions(normalized.input, normalized.options);
  return new ClientRequest(requestOptions, normalized.callback);
}

export function get(input, options, callback) {
  const req = request(input, options, callback);
  req.end();
  return req;
}

export { METHODS, STATUS_CODES } from 'ant:internal/http_metadata';
