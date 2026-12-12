const assert = require('node:assert');
const { spawn } = require('node:child_process');

const watchdog = setTimeout(() => {
  console.error('child process events did not complete');
  process.exit(1);
}, 5000);

function testSpawn(code) {
  return new Promise((resolve, reject) => {
    const events = [];
    let returned = false;
    let output = '';
    const child = spawn(process.execPath, ['-e', `console.log('ready'); process.exit(${code})`]);
    child.on('spawn', () => {
      assert.strictEqual(returned, true);
      assert.strictEqual(typeof child.pid, 'number');
      events.push('spawn');
    });
    child.stdout.on('data', chunk => {
      assert.strictEqual(events[0], 'spawn');
      output += String(chunk);
    });
    child.on('error', reject);
    child.on('exit', status => {
      assert.strictEqual(status, code);
      events.push('exit');
    });
    child.on('close', status => {
      assert.strictEqual(status, code);
      assert.strictEqual(output, 'ready\n');
      events.push('close');
      assert.deepStrictEqual(events, ['spawn', 'exit', 'close']);
      resolve();
    });
    returned = true;
  });
}

function testSpawnFailure() {
  return new Promise(resolve => {
    const events = [];
    const child = spawn('ant-definitely-missing-spawn-binary');
    child.on('spawn', () => events.push('spawn'));
    child.on('error', error => {
      assert.strictEqual(error.code, 'ENOENT');
      events.push('error');
    });
    child.on('exit', () => events.push('exit'));
    child.on('close', () => {
      events.push('close');
      assert.deepStrictEqual(events, ['error', 'close']);
      resolve();
    });
  });
}

(async () => {
  await testSpawn(0);
  await testSpawn(7);
  await testSpawnFailure();
  clearTimeout(watchdog);
  console.log('ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
