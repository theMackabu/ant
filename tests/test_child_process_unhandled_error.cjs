const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');

const forked = `const child = require('node:child_process').fork('/dev/null', { silent: true }); child.disconnect();`;
const missing = `require('node:child_process').spawn('/no/such/binary')`;

function run(source) {
  const { status, stdout, stderr } = spawnSync(process.execPath, ['-e', source], { encoding: 'utf8' });
  return { status, stdout: stdout.trim(), stderr };
}

function crashes(source, message) {
  const { status, stdout, stderr } = run(`${source}; setTimeout(() => console.log('survived'), 200);`);
  assert.equal(status, 1, source);
  assert.equal(stdout, '', source);
  assert.match(stderr, message, source);
}

function prints(source, expected) {
  const { status, stdout, stderr } = run(source);
  assert.equal(stderr, '', source);
  assert.equal(status, 0, source);
  assert.equal(stdout, expected, source);
}

crashes(missing, /ENOENT/);
crashes(`${forked} child.disconnect()`, /already disconnected/);
crashes(`${forked} child.send(1)`, /Channel closed/);

prints(`${missing}.on('error', error => console.log(error.code))`, 'ENOENT');
prints(`${forked} try { child.disconnect(); } catch (error) { console.log(error.code); }`, 'ERR_IPC_DISCONNECTED');
prints(`${forked} child.send(1, error => console.log(error.code))`, 'ERR_IPC_CHANNEL_CLOSED');
prints(`process.on('uncaughtException', error => console.log(error.code)); ${missing}`, 'ENOENT');

const exec = `require('node:child_process').exec`;
const execFile = `require('node:child_process').execFile`;
prints(`${execFile}('/no/such/binary')`, '');
prints(`Promise.resolve(${exec}('true', { cwd: '/no/such/dir' })).then(() => {}, () => {})`, '');
prints(`${execFile}('/no/such/binary', error => console.log(error.code))`, 'ENOENT');
prints(`${exec}('true', { cwd: '/no/such/dir' }, error => console.log(error.code))`, 'ENOENT');
prints(`require('node:util').promisify(${execFile})('/no/such/binary').catch(error => console.log(error.code))`, 'ENOENT');

console.log('child_process unhandled error ok');
