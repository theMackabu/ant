const seen = [];

function onMessage(message, socket) {
  if (message === 'exit') process.disconnect();
  else if (message === 'stall') {
    process.send('stalling');
    setTimeout(() => { for (;;); }, 20);
  } else if (message === 'socket') {
    socket.on('close', () => { if (process.connected) process.send('released'); });
    socket.on('data', () => socket.destroy());
    process.send('held');
  } else {
    seen.push(message);
    if (seen.length === 3) process.send(seen);
  }
}

process.send('ready');
setTimeout(() => process.on('message', onMessage), 150);
