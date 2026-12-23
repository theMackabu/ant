const { fork } = require('node:child_process');
const net = require('node:net');
const path = require('node:path');

const [execPath, serialization] = process.argv.slice(2);
const childPath = path.join(__dirname, 'fork_ipc_lifecycle_child.cjs');
const start = () => fork(childPath, [], { execPath, execArgv: [], serialization });
const once = (emitter, event) => new Promise(resolve => emitter.once(event, resolve));
const count = server => new Promise(resolve => server.getConnections((error, n) => resolve(error ? error.code : n)));

async function share(...children) {
  let next = 0;
  const server = net.createServer({ pauseOnConnect: true }, socket => children[next++].send('socket', socket));
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const clients = [];
  for (const child of children) {
    const held = once(child, 'message');
    clients.push(net.connect(server.address().port, '127.0.0.1').on('error', () => {}).resume());
    await held;
  }
  return { server, clients };
}

async function release(child, client) {
  const released = once(child, 'message');
  client.write('x');
  await released;
}

async function late() {
  const child = start();
  await once(child, 'message');
  for (const value of [1, 2, 3]) child.send(value);
  const received = await once(child, 'message');
  child.send('exit');
  await once(child, 'exit');
  return received;
}

async function tracked() {
  const child = start();
  await once(child, 'message');
  const { server, clients } = await share(child, child);
  const replies = [];
  await Promise.all([0, 1, 2].map(i => count(server).then(n => replies.push([i, n]))));
  const connections = [replies[0][1]];
  await release(child, clients[0]);
  connections.push(await count(server));

  const order = [];
  const closed = new Promise(resolve => server.close(() => { order.push('closed'); resolve(); }));
  await new Promise(resolve => setTimeout(resolve, 150));
  order.push('release');
  await release(child, clients[1]);
  await closed;
  connections.push(await count(server));
  child.send('exit');
  await once(child, 'exit');
  return { connections, order, replies };
}

async function disconnected() {
  const child = start(), other = start();
  await Promise.all([once(child, 'message'), once(other, 'message')]);
  const { server, clients } = await share(child, other);
  const exited = once(child, 'exit');
  const first = new Promise(resolve => child.once('disconnect', () => resolve(count(server))));
  child.send('exit');
  const result = [await first];
  await new Promise(resolve => setImmediate(resolve));
  result.push(await count(server));
  clients[0].write('x');
  await exited;
  result.push(await count(server));
  await release(other, clients[1]);
  await new Promise(resolve => server.close(resolve));
  other.send('exit');
  await once(other, 'exit');
  return result;
}

async function crash() {
  const child = start();
  await once(child, 'message');
  const { server } = await share(child);
  child.send('stall');
  await once(child, 'message');
  await new Promise(resolve => setTimeout(resolve, 150));
  const result = [];
  const counted = count(server).then(value => result.push(value));
  child.kill('SIGKILL');
  await counted;
  await new Promise(resolve => server.close(resolve));
  result.push('closed');
  return result;
}

(async () => {
  const [lateValues, trackedValues, crashValues, disconnectedValues] =
    await Promise.all([late(), tracked(), crash(), disconnected()]);
  console.log(JSON.stringify({ late: lateValues, ...trackedValues, crash: crashValues, disconnected: disconnectedValues }));
})();
