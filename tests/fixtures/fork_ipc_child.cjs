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
