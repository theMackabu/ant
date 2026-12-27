import net from 'node:net';
import tls from 'node:tls';

import httpParser from 'ant:internal/http_parser';
import httpWriter from 'ant:internal/http_writer';
import socketReader from 'ant:internal/socket';

import { Buffer } from 'node:buffer';
import { Readable } from 'node:stream';
import { EventEmitter } from 'node:events';
import { STATUS_CODES } from 'ant:internal/http_metadata';

import {
  concatChunks,
  createSocketBodyReader,
  exchangeUpgrade,
  hasUpgradeHeader
} from 'ant:internal/websocket';

const EMPTY_BUFFER = Buffer.alloc(0);
const MAX_JOINED_WRITE = 64 * 1024;
const CONTINUE_EXPRESSION = /(?:^|\W)100-continue(?:$|\W)/i;
const INVALID_PATH_CHAR = /[^\u0021-\u00ff]/;

export const maxHeaderSize = 16 * 1024;
const { headerKey, isFieldValue, isToken } = httpWriter;

const MAX_DEFERRED_UPGRADE_BODY = 1024 * 1024;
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
    inputOffset: 0,
    incoming: null,
    activeResponse: null,
    handlerErrorOffset: null,
    paused: false,
    closed: false,
    eof: false,
    rawAttached: false,
    upgradeEvent: null,
    declinedUpgrade: false,
    keepAliveTimer: null,
    active: false,
    awaitingHead: true,
    requestSeq: 0,
    watchSeq: -1,
    watchSince: 0
  };
}

function clearKeepAlive(state) {
  if (state.keepAliveTimer === null) return;
  clearTimeout(state.keepAliveTimer);
  state.keepAliveTimer = null;
}

function releaseState(state) {
  const { server, socket } = state;
  clearKeepAlive(state);

  state.closed = true;
  state.pending.length = 0;
  if (state.incoming) state.incoming._socketState = null;
  state.incoming = null;
  state.activeResponse = null;

  server._socketStates.delete(state);
  if (server._socketStates.size === 0) stopConnectionsCheck(server);
  httpParser.freeRequestParser(state.parser);
  if (socket._httpState === state) socket._httpState = null;
}

function releaseUpgradeGuards(state) {
  clearKeepAlive(state);
  state.socket.removeListener('error', onSocketError);
  state.socket.removeListener('timeout', onSocketTimeout);
}

function detachSocket(state, extra) {
  const { socket } = state;
  if (!state.rawAttached) releaseUpgradeGuards(state);

  socket.removeListener('data', onSocketData);
  socket.removeListener('end', onSocketEnd);
  socket.removeListener('close', onSocketClose);
  releaseState(state);

  if (state.rawAttached) {
    socketReader.detachRawReader(socket, extra);
    return;
  }

  if (state.paused) socket.resume();
  if (socket.listenerCount('data') === 0) socket.readableFlowing = null;
}

function discardUnreadBody(req) {
  if (req.readableFlowing === null && req.listenerCount('readable') === 0) req.resume();
}

function hasProtocolReader(socket) {
  return socket.readableFlowing === true || socket.listenerCount('readable') > 0;
}

function onUpgradeRead(socket) {
  const state = socket._httpState;
  if (state?.rawAttached && !socket.destroyed) discardUnreadBody(state.incoming);
}

function attachRawReader(state) {
  const { socket } = state;
  if (!socketReader.attachRawReader(socket, onSocketData, onUpgradeRead)) return;

  state.rawAttached = true;
  releaseUpgradeGuards(state);
  socket.removeListener('data', onSocketData);

  while (socket.readableLength > 0) {
    const buffered = socket.read();
    if (buffered === null) break;
    state.pending.push(bufferFrom(buffered));
  }

  if (state.paused) {
    socket.resume();
    socketReader.setRawPaused(socket, true);
  }

  if (socket.listenerCount('data') === 0) socket.readableFlowing = null;
}

function finishUpgrade(state, req) {
  const { socket, server, upgradeEvent, rawAttached } = state;
  const head = state.pending.length ? concatChunks(state.pending) : EMPTY_BUFFER;

  req._finishBody();
  detachSocket(state, rawAttached && head.length ? head : undefined);

  if (!rawAttached) server.emit(upgradeEvent, req, socket, head);
  return false;
}

function bufferUpgrade(state, body, result) {
  const req = state.incoming;
  const deferred = !result.head || !result.complete;
  const size = req.readableLength + (body?.length ?? 0);

  if (deferred && size > MAX_DEFERRED_UPGRADE_BODY) {
    state.closed = true;
    state.pending.length = 0;
    state.socket.end(plainResponse(413));
    return false;
  }

  if (body) req._pushBody(body);
  if (state.closed || state.socket.destroyed) return false;
  if (result.complete) return finishUpgrade(state, req);
  return state.pending.length > 0;
}

function drainUpgrade(state, body, result) {
  const { incoming: req, socket } = state;
  if (result.head && !result.complete) attachRawReader(state);
  if (!state.rawAttached) return bufferUpgrade(state, body, result);

  if (body && !req._pushBody(body) && !result.complete) pauseSocket(state);
  if (state.closed || socket.destroyed) return false;

  if (result.head) state.server.emit(state.upgradeEvent, req, socket, EMPTY_BUFFER);
  if ((state.paused || result.complete) && hasProtocolReader(socket)) discardUnreadBody(req);

  if (result.complete) return finishUpgrade(state, req);
  return !state.paused && !socket.destroyed && !state.closed && state.pending.length > 0;
}

function parsedHeaderBytes(chunk, result) {
  const limit = result.bodyStart ?? result.consumed;
  let prefix = 0;
  while (prefix < limit && (chunk[prefix] === 13 || chunk[prefix] === 10)) prefix++;

  const method = result.head.method + ' ';
  if (prefix && chunk.toString('latin1', prefix, prefix + method.length) !== method) return prefix;

  const end = chunk.indexOf('\r\n\r\n', prefix);
  return end < 0 ? limit : end + 4;
}

function dispatchRequest(state, chunk, result) {
  try {
    state.server._startRequest(state.socket, state, result.head);
  } catch (error) {
    state.handlerErrorOffset = state.inputOffset + parsedHeaderBytes(chunk, result);
    state.pending.length = 0;
    if (!state.activeResponse) state.incoming = null;
    throw error;
  }
}

function drainNext(state) {
  const { server, socket } = state;
  if (!state.incoming && state.activeResponse && !state.activeResponse.writableEnded) {
    pauseSocket(state);
    return false;
  }

  const chunk = state.pending[0];
  let result = null;

  try {
    result = httpParser.feedRequestParser(state.parser, chunk);
  } catch (error) {
    if (state.rawAttached) {
      detachSocket(state);
      closeSocket(socket);
      return false;
    }
    state.closed = true;
    state.pending.length = 0;
    handleClientError(server, socket, error);
    return false;
  }

  const hasRemainder = result.consumed < chunk.length;
  if (hasRemainder) state.pending[0] = chunk.subarray(result.consumed);
  else state.pending.shift();

  if (result.head) dispatchRequest(state, chunk, result);
  else if (result.begun) state.awaitingHead = true;

  state.inputOffset = hasRemainder ? state.inputOffset + result.consumed : 0;

  const req = state.incoming;
  if (state.closed || socket.destroyed) return false;
  if (!req) return state.pending.length > 0;

  let body = result.body;
  if (!body && result.bodyEnd > result.bodyStart) body = chunk.subarray(result.bodyStart, result.bodyEnd);

  if (state.upgradeEvent !== null) return drainUpgrade(state, body, result);

  if (result.complete && state.declinedUpgrade) {
    state.declinedUpgrade = false;
    state.inputOffset = 0;
    if (hasRemainder) state.pending.shift();
  }

  if (body && !req._pushBody(body)) pauseSocket(state);
  if (state.closed || socket.destroyed) return false;

  if (result.complete) {
    state.incoming = null;
    state.requestSeq++;
    req._finishBody();
    if (!state.activeResponse) resumeSocket(state);
  }

  return !state.paused && !state.closed && state.pending.length > 0;
}

function rejectAfterHandlerError(state, chunk) {
  const { server, socket, activeResponse } = state;
  state.closed = true;
  clearKeepAlive(state);

  if (server.listenerCount('clientError') > 0) {
    const error = httpError(Error, 'HPE_CB_HEADERS_COMPLETE', 'Parse Error: User callback error');
    error.reason = 'User callback error';
    error.bytesParsed = state.handlerErrorOffset;
    error.rawPacket = bufferFrom(chunk);
    server.emit('clientError', error, socket);
    return;
  }

  if (!socket.writable || (activeResponse?.headersSent && activeResponse._pendingHead === null)) {
    return closeSocket(socket);
  }

  socket.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n', () => closeSocket(socket));
}

function onSocketData(chunk) {
  const state = this._httpState;
  if (!state || state.closed) return;
  if (state.handlerErrorOffset !== null) return rejectAfterHandlerError(state, chunk);

  state.active = true;
  state.pending.push(bufferFrom(chunk));
  httpParser.drainRequestParser(state.parser, drainNext, state);
}

function onSocketEnd() {
  const state = this._httpState;
  if (!state || state.closed) return;

  state.eof = true;
  if (state.upgradeEvent !== null) {
    closeSocket(this);
    return;
  }

  const response = state.activeResponse;
  if (state.server.httpAllowHalfOpen && !state.incoming && response && !response.writableEnded) return;
  if (this.writable) this.end();
}

function onSocketError(error) {
  const state = this._httpState;
  if (state) handleClientError(state.server, this, error);
}

function onSocketTimeout() {
  this._httpState?.server.emit('timeout', this);
}

function onSocketClose() {
  const state = this._httpState;
  if (!state) return;

  const res = state.activeResponse;
  releaseState(state);
  if (state.rawAttached) socketReader.detachRawReader(this);

  if (res) {
    if (!res.req.destroyed) res.req.destroy(connResetError('aborted'));
    res.destroyed = true;
    res._emitClose();
  }
}

function expireRequest(server, state) {
  if (!state.rawAttached && (state.incoming || state.activeResponse)) {
    closeSocket(state.socket);
    return;
  }

  const error = new Error('Request timeout');
  error.code = 'ERR_HTTP_REQUEST_TIMEOUT';

  if (state.rawAttached) {
    const { socket } = state;
    detachSocket(state);
    if (server.emit('clientError', error, socket)) return;

    if (socket.listenerCount('error') > 0) socket.destroy(error);
    else closeSocket(socket);
    return;
  }

  state.closed = true;
  state.pending.length = 0;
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
  state.keepAliveTimer = httpParser.runInParserContext(state.parser, setTimeout, checkKeepAlive, timeout, state);
  state.keepAliveTimer.unref?.();
}

function pauseSocket(state) {
  if (state.paused) return;
  state.paused = true;
  if (state.rawAttached) socketReader.setRawPaused(state.socket, true);
  else state.socket.pause();
}

function resumeStateSocket(state) {
  state.socket.resume();
}

function resumeSocket(state) {
  if (!state.paused) return;
  state.paused = false;
  if (state.rawAttached) socketReader.setRawPaused(state.socket, false);
  else httpParser.runInParserContext(state.parser, resumeStateSocket, state);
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
  return chunks && chunks.length > 0 ? concatChunks(chunks) : undefined;
}

function bodyLengthFromHeaders(headers) {
  const value = headers && headers['content-length'];
  if (value === undefined || value === null) return null;
  const length = Number(value);
  return Number.isFinite(length) && length >= 0 ? Math.trunc(length) : null;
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

    exchangeUpgrade(socket, {
      request: this,
      head: this._upgradeHead(),
      connectEvent: this.protocol === 'https:' ? 'secureConnect' : 'connect',
      maxHeaderSize,
      onError: error => this._failUpgrade(socket, error),
      onResponse: (response, rest) => this._finishUpgrade(socket, response, rest)
    });
  }

  _upgradeHead() {
    const rawHeaders = buildRawRequestHeaders(this, this._headers);
    let head = `${this.method} ${this.path || '/'} HTTP/1.1\r\n`;
    for (let i = 0; i + 1 < rawHeaders.length; i += 2) {
      head += `${rawHeaders[i]}: ${rawHeaders[i + 1]}\r\n`;
    }
    return head + '\r\n';
  }

  _failUpgrade(socket, error) {
    this._clearTimeoutTimer();
    if (this.destroyed) return;
    this.destroyed = true;
    closeSocket(socket);
    this.emit('error', error);
    this._emitClose();
  }

  _finishUpgrade(socket, response, rest) {
    this._clearTimeoutTimer();
    this._responded = true;
    response.headers = buildHeaders(response.rawHeaders);
    if (response.statusCode === 101) {
      this.emit('upgrade', response, socket, rest);
      return;
    }

    const incoming = new FetchIncomingMessage({
      status: response.statusCode,
      statusText: response.statusMessage,
      headers: new Map(Object.entries(response.headers)),
      body: {
        getReader: () => createSocketBodyReader(socket, rest, bodyLengthFromHeaders(response.headers), () => closeSocket(socket))
      },
      url: this._requestUrl
    });
    incoming.rawHeaders = response.rawHeaders;
    incoming.httpVersion = response.httpVersion;
    incoming.httpVersionMajor = response.httpVersionMajor;
    incoming.httpVersionMinor = response.httpVersionMinor;
    this.emit('response', incoming);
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
    this.requests = Object.create(null);
    this.sockets = Object.create(null);
    this.freeSockets = Object.create(null);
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
  }

  _read() {
    this._consuming = true;
    const state = this._socketState;
    if (state?.incoming !== this) return;

    resumeSocket(state);
    if (state.pending.length > 0) httpParser.drainRequestParser(state.parser, drainNext, state);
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
IncomingMessage.prototype.upgrade = false;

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

  if (!keepAlive || state.closed) return;

  if (!state.incoming) resumeSocket(state);
  if (state.pending.length > 0) httpParser.drainRequestParser(state.parser, drainNext, state);
  if (state.closed || state.upgradeEvent !== null) return;

  if (state.eof && !state.activeResponse) {
    if (res.socket.writable) res.socket.end();
    return;
  }

  if (state.keepAliveTimer === null) armKeepAlive(state);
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
    const ended = state.eof && !(state.server.httpAllowHalfOpen && state.pending.length > 0);
    keepAlive = !state.server._closing && !ended && this._keepAlive;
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

function defaultShouldUpgrade() {
  return this.listenerCount('upgrade') > 0;
}

function startUpgrade(state, req) {
  const { server, socket } = state;
  const event = req.method === 'CONNECT' ? 'connect' : 'upgrade';

  req.upgrade = true;
  const accepted = event === 'connect' || server.shouldUpgradeCallback(req);
  if (state.closed || socket.destroyed) return true;

  if (!accepted) {
    req.upgrade = false;
    state.declinedUpgrade = true;
    return false;
  }

  if (server.listenerCount(event) === 0) {
    detachSocket(state);
    closeSocket(socket);
    return true;
  }

  state.upgradeEvent = event;
  return true;
}

export class Server extends net.Server {
  constructor(options, requestListener) {
    const onRequest = typeof options === 'function' ? options : requestListener;
    const serverOptions = typeof options === 'object' ? { ...options } : {};

    serverOptions.allowHalfOpen = true;
    super(serverOptions);
    this._initHttpServer(serverOptions);

    this.on('connection', socket => {
      this._attachSocket(socket);
    });

    if (typeof onRequest === 'function') this.on('request', onRequest);
  }

  _initHttpServer(options) {
    const callback = options?.shouldUpgradeCallback;
    if (callback !== undefined && typeof callback !== 'function') {
      throw httpError(TypeError, 'ERR_INVALID_ARG_TYPE', 'The "options.shouldUpgradeCallback" property must be of type function');
    }

    this.allowHalfOpen = !!options?.allowHalfOpen;
    this.timeout = 0;
    this.headersTimeout = options?.headersTimeout ?? DEFAULT_HEADERS_TIMEOUT;
    this.requestTimeout = options?.requestTimeout ?? DEFAULT_REQUEST_TIMEOUT;
    this.keepAliveTimeout = options?.keepAliveTimeout ?? DEFAULT_KEEP_ALIVE_TIMEOUT;
    this.connectionsCheckingInterval = options?.connectionsCheckingInterval ?? DEFAULT_CONNECTIONS_CHECKING_INTERVAL;
    this.maxHeadersCount = null;
    this.maxHeaderSize = options?.maxHeaderSize > 0 ? options.maxHeaderSize : maxHeaderSize;
    this.requireHostHeader = options?.requireHostHeader !== false;
    this.httpAllowHalfOpen = false;
    this.shouldUpgradeCallback = callback ?? defaultShouldUpgrade;
    this._socketStates = new Set();
    this._closing = false;
  }

  _attachSocket(socket) {
    const state = makeSocketState(this, socket);
    this._socketStates.add(state);
    startConnectionsCheck(this);

    socket._httpState = state;
    if (this.timeout > 0 && socket.setTimeout) socket.setTimeout(this.timeout, onSocketTimeout);

    socket.on('data', onSocketData);
    socket.on('end', onSocketEnd);
    socket.on('error', onSocketError);
    socket.on('close', onSocketClose);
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
      if (state.closed || state.upgradeEvent !== null) continue;
      if (state.activeResponse && !state.activeResponse.writableEnded) continue;
      closeSocket(state.socket);
    }
    return this;
  }

  _startRequest(socket, state, head) {
    const req = new IncomingMessage(socket, head, state);
    state.incoming = req;
    state.awaitingHead = false;
    if (head.upgrade && startUpgrade(state, req)) return;

    const res = new ServerResponse(req, socket, state);
    state.activeResponse = res;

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
