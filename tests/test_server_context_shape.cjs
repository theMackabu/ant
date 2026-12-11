const assert = require('node:assert/strict');

const options = extra => ({ hostname: '127.0.0.1', port: 0, fetch: () => new Response('ok'), ...extra });

async function contextShape() {
  const server = Ant.serve(options());

  assert.equal(Object.getPrototypeOf(server), Object.prototype);
  assert.deepEqual(Object.keys(server).sort(), [
    'eventSource', 'hostname', 'port', 'reload', 'requestIP',
    'stop', 'timeout', 'upgradeWebSocket', 'url',
  ]);

  for (const name of ['requestIP', 'timeout', 'stop', 'reload', 'upgradeWebSocket'])
    assert.equal(server[name].name, name);

  assert.equal(server.requestIP({}), null);
  assert.equal(server.timeout({}, 5), undefined);
  assert.throws(() => server.upgradeWebSocket(), TypeError);
  assert.throws(() => server.upgradeWebSocket(new Request('http://localhost/')), TypeError);

  await server.stop();
}

async function stopPromise() {
  const server = Ant.serve(options());
  const { stop } = server;

  const first = stop();
  const second = stop(true);
  assert.equal(first, second);
  assert.equal(await first, undefined);

  assert.equal(await stop(), undefined);
  assert.throws(() => server.reload(options()), /not running/);
}

async function eventSourceShape() {
  let source;
  const server = Ant.serve(options({
    fetch(request, ctx) {
      source = ctx.eventSource();
      const { send, comment, close } = source;

      comment('ready');
      send({ event: 'greeting', id: 7, data: 'hello\nworld' });
      send('plain');
      close();
      send('dropped');
      close();

      return source.response;
    },
  }));

  const response = await fetch(`${server.url}/events`);
  assert.equal(response.headers.get('content-type'), 'text/event-stream');
  assert.equal(
    await response.text(),
    ': ready\n\nevent: greeting\nid: 7\ndata: hello\ndata: world\n\ndata: plain\n\n'
  );

  assert.equal(Object.getPrototypeOf(source), Object.prototype);
  assert.deepEqual(Object.keys(source).sort(), ['close', 'comment', 'response', 'send']);
  assert.equal(source.send.name, 'send');

  await server.stop();
}

function configValidation() {
  const rejects = (extra, type, pattern) => assert.throws(() => Ant.serve(options(extra)), error => {
    assert(error instanceof type, `threw ${error}`);
    assert.match(error.message, pattern);
    return true;
  });

  rejects({ port: '80' }, TypeError, /port must be a number/);
  rejects({ port: 65536 }, RangeError, /port must be between 0 and 65535/);
  rejects({ port: NaN }, RangeError, /port must be between 0 and 65535/);
  rejects({ hostname: 1 }, TypeError, /hostname must be a string/);
  rejects({ unix: 1 }, TypeError, /unix must be a string/);
  rejects({ fd: -1 }, TypeError, /fd must be a non-negative integer/);
  rejects({ tls: {} }, TypeError, /tls server config is not implemented/);

  for (const key of ['idleTimeout', 'requestTimeout']) {
    rejects({ [key]: '1' }, TypeError, new RegExp(`${key} must be a number`));
    rejects({ [key]: -1 }, RangeError, new RegExp(`${key} must be >= 0`));
    rejects({ [key]: NaN }, RangeError, new RegExp(`${key} must be >= 0`));
    rejects({ [key]: Infinity }, RangeError, new RegExp(`${key} must be >= 0`));
  }

  rejects({ maxRequestBodySize: 0 }, RangeError, /maxRequestBodySize must be a number > 0/);
  rejects({ websocket: 1 }, TypeError, /websocket must be an object/);
  rejects({ websocket: { idleTimeout: Infinity } }, RangeError, /websocket\.idleTimeout must be >= 0/);
  rejects({ websocket: { maxPayloadLength: 0 } }, RangeError, /websocket\.maxPayloadLength must be > 0/);
  rejects({ websocket: { perMessageDeflate: 1 } }, TypeError, /perMessageDeflate must be a boolean or object/);

  const throwing = { fetch: () => new Response('ok'), get port() { throw new SyntaxError('getter'); } };
  assert.throws(() => Ant.serve(throwing), SyntaxError);
}

(async () => {
  await contextShape();
  await stopPromise();
  await eventSourceShape();
  configValidation();
  console.log('server-context-shape:ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
