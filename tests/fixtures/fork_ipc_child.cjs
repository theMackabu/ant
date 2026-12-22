const mode = process.argv[2];

if (mode === 'echo') {
  process.on('message', message => {
    if (message === 'burst') {
      for (let i = 0; i < 1000; i++) process.send(i);
      process.send('burst-done');
    } else if (message === 'bye') process.disconnect();
    else process.send({ echo: message });
  });
  process.on('internalMessage', message => process.send({ internal: message }));
}

if (mode === 'info') {
  process.send({
    argv: process.argv.slice(3),
    env: process.env.FORK_IPC_TEST,
    cwd: process.cwd(),
    channelFd: process.env.NODE_CHANNEL_FD ?? null,
    connected: process.connected,
    channelRef: typeof process.channel.ref,
  });
}

if (mode === 'listen') process.on('message', () => {});

if (mode === 'plain') console.log(JSON.stringify({ send: typeof process.send, connected: process.connected ?? null }));

if (mode === 'advanced') {
  process.on('message', message => {
    if (message === 'bye') process.disconnect();
    else process.send({ tag: Object.prototype.toString.call(message), buffer: Buffer.isBuffer(message), back: message });
  });
}

if (mode === 'handles') {
  const net = require('node:net');
  let server;
  const sockets = [];
  process.on('message', (message, handle) => {
    if (message === 'server') {
      server = handle;
      server.on('connection', socket => socket.end('from-child'));
      process.send({ got: 'server', server: handle instanceof net.Server, port: handle.address().port });
    } else if (message && message.kind === 'socket') {
      sockets.push(handle);
      let data = '';
      handle.on('data', chunk => {
        data += chunk;
        if (data.includes('\n')) handle.end(`echo:${data.trim()}:${message.id}`);
      });
      process.send({ got: 'socket', socket: handle instanceof net.Socket, id: message.id });
    } else if (message === 'plain') process.send({ got: 'plain', handle: handle === undefined });
    else if (message === 'drop') sockets.shift().destroy();
    else if (message === 'bye') {
      if (server) server.close();
      process.disconnect();
    }
  });
}

if (mode === 'plain-argv') console.log('plain-argv', JSON.stringify(process.execArgv));

if (mode === 'late') {
  process.send('ready');
  const seen = [];
  setTimeout(async () => {
    while (seen.length < 3) seen.push(await new Promise(resolve => process.once('message', resolve)));
    process.send(seen);
  }, 150);
}

if (mode === 'early') {
  for (let i = 0; i < 3; i++) process.send(i);
  process.on('message', () => process.disconnect());
}

if (mode === 'leak-channel') {
  const { spawn } = require('node:child_process');
  process.on('message', message => {
    if (message === 'exit') {
      spawn('sleep', ['1'], { detached: true, stdio: ['ignore', 'ignore', 'ignore', process.channel.fd] });
      process.exit(0);
    } else process.send('held');
  });
}

if (mode === 'many-stdio') {
  const net = require('node:net');
  let text = '';
  const socket = new net.Socket({ fd: 100 });
  socket.on('data', chunk => { text += chunk; });
  socket.on('end', () => {
    process.send(text);
    process.disconnect();
    socket.destroy();
  });
}
