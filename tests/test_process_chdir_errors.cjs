const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const previous = process.cwd();
const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-chdir-'));
const current = fs.realpathSync(directory);

function checkError(dest, code, description) {
  assert.throws(() => process.chdir(dest), error =>
    error instanceof Error && error.name === 'Error' && error.code === code &&
    (process.platform === 'win32' ? error.errno < 0 : error.errno === -os.constants.errno[code]) &&
    error.syscall === 'chdir' &&
    error.path === current && error.dest === dest &&
    error.message === `${code}: ${description}, chdir '${current}' -> '${dest}'`
  );
  assert.strictEqual(process.cwd(), current);
}

try {
  process.chdir(directory);
  checkError('./missing', 'ENOENT', 'no such file or directory');
  if (process.platform !== 'win32') {
    fs.writeFileSync('file', '');
    checkError('./file', 'ENOTDIR', 'not a directory');
    if (process.geteuid() !== 0) {
      const blocked = path.join(directory, 'blocked');
      fs.mkdirSync(blocked);
      fs.chmodSync(blocked, 0o000);
      try {
        checkError(blocked, 'EACCES', 'permission denied');
      } finally {
        fs.chmodSync(blocked, 0o700);
      }
    }

    const gone = path.join(directory, 'gone');
    const file = path.join(directory, 'file');
    fs.mkdirSync(gone);
    process.chdir(gone);
    fs.rmdirSync(gone);
    assert.throws(() => process.chdir(file), error =>
      error.code === 'ENOTDIR' && error.syscall === 'chdir' && error.dest === file
    );
  }
} finally {
  process.chdir(previous);
  fs.rmSync(directory, { recursive: true, force: true });
}

console.log('process.chdir error codes, paths and messages ok');
