const assert = require('node:assert');
const net = require('node:net');

const big = Buffer.alloc(8 << 20, 97);
const server = net.createServer((socket) => {
  socket.pause();
  socket.on('error', () => {});
  setTimeout(() => socket.destroy(), 20);
});

function run(start) {
  return new Promise((resolve) => {
    const log = [];
    const socket = net.connect(server.address().port, '127.0.0.1');
    socket.on('error', () => log.push('error'));
    socket.on('close', (failed) => {
      log.push(`close ${failed}`);
      setTimeout(() => resolve(log), 5);
    });
    start(socket, log);
  });
}

const cases = [
  [(socket) => socket.write(big), ['error', 'close true']],
  [(socket, log) => socket.write(big, (error) => log.push(`written ${!error}`)), ['written false', 'error', 'close true']],
  [(socket, log) => socket.end(big, (error) => log.push(`ended ${!error}`)), ['ended false', 'error', 'close true']],
  [(socket, log) => {
    for (let i = 0; i < 3; i++) socket.write(big, () => log.push(i));
  }, [0, 1, 2, 'error', 'close true']],
  [(socket, log) => {
    socket.write(big);
    socket.on('error', () => { socket.destroy(); log.push('destroyed'); });
  }, ['error', 'destroyed', 'close true']],
  [(socket, log) => {
    socket.write(big);
    socket.on('error', () => socket.write('x', () => log.push('late')));
  }, ['error', 'late', 'close true']],
];

server.listen(0, '127.0.0.1', async () => {
  for (let round = 0; round < 5; round++) {
    for (const [start, expected] of cases) assert.deepStrictEqual(await run(start), expected);
  }
  server.close();
  console.log('ok');
});
