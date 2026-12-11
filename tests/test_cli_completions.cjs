const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-cli-completions-'));
const ant = path.resolve(process.execPath);

function run(args, options = {}) {
  const result = spawnSync(ant, ['--no-color', ...args], { cwd: tmp, encoding: 'utf8', ...options });
  if (result.error) throw result.error;
  return result;
}

function hasShell(shell) {
  const probe = spawnSync(shell, ['-c', 'exit 0']);
  return !probe.error && probe.status === 0;
}

try {
  for (const shell of ['zsh', 'bash', 'fish']) {
    const script = run(['completions', shell]);
    assert.strictEqual(script.status, 0, `completions ${shell} failed\n${script.stderr}`);
    assert.match(script.stdout, /\bwatch\b/);
    assert.match(script.stdout, /\bupgrade\b/);

    if (!hasShell(shell)) continue;
    const file = path.join(tmp, `ant.${shell}`);
    fs.writeFileSync(file, script.stdout);
    const check = spawnSync(shell, ['-n', file], { encoding: 'utf8' });
    assert.strictEqual(check.status, 0, `${shell} rejected its completion script\n${check.stderr}`);
  }

  const help = run(['completions', '--help']);
  assert.strictEqual(help.status, 0);
  assert.match(help.stdout, /Usage:/);

  const missing = run(['completions']);
  assert.strictEqual(missing.status, 1);
  assert.strictEqual(missing.stdout, '');
  assert.match(missing.stderr, /Usage:/);

  const unknown = run(['completions', 'tcsh']);
  assert.strictEqual(unknown.status, 1);
  assert.strictEqual(unknown.stdout, '');
  assert.match(unknown.stderr, /tcsh/);

  const noPackage = run(['completions', '--scripts']);
  assert.strictEqual(noPackage.status, 0);
  assert.strictEqual(noPackage.stdout, '');

  fs.writeFileSync(
    path.join(tmp, 'package.json'),
    JSON.stringify({ scripts: { build: 'true', 'test:unit': 'true', empty: '', count: 1 } })
  );
  const scripts = run(['completions', '--scripts']);
  assert.strictEqual(scripts.status, 0);
  assert.deepStrictEqual(scripts.stdout.trim().split('\n'), ['build', 'test:unit']);

  if (hasShell('bash')) {
    const driver = [
      'source "$1"',
      'COMP_LINE="$2"',
      'COMP_POINT=${#COMP_LINE}',
      '_ant',
      'printf "%s\\n" "${COMPREPLY[@]}"',
    ].join('\n');

    const complete = line => {
      const env = { ...process.env, PATH: `${path.dirname(ant)}${path.delimiter}${process.env.PATH}` };
      const result = spawnSync('bash', ['-c', driver, 'bash', path.join(tmp, 'ant.bash'), line], {
        cwd: tmp,
        encoding: 'utf8',
        env,
      });
      return result.stdout.split('\n').filter(Boolean);
    };

    const supported = spawnSync('bash', ['-c', 'type compgen']).status === 0;
    if (supported && path.basename(ant).replace(/\.exe$/, '') === 'ant') {
      assert.deepStrictEqual(complete('ant run '), ['build', 'test:unit']);
      assert.deepStrictEqual(complete('ant upgrade --c'), ['--canary']);
      assert.deepStrictEqual(complete('ant --input-type m'), ['module']);
      assert.ok(complete('ant comp').includes('completions'));
      assert.ok(complete('ant pack').includes('package.json'));
    }
  }

  console.log('cli completions ok');
} finally {
  fs.rmSync(tmp, { recursive: true, force: true });
}
