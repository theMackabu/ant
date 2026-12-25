import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { parseArgs } from 'node:util';

const { values: args } = parseArgs({
  options: {
    crate: { type: 'string' },
    silverfir: { type: 'string' },
    'temporal-capi': { type: 'string' },
    cache: { type: 'string' },
    'rustup-host': { type: 'string', default: '' },
    target: { type: 'string' },
    out: { type: 'string' },
    depfile: { type: 'string' },
    features: { type: 'string', default: '' },
    'silverfir-header-out': { type: 'string' },
    'sandbox-header-out': { type: 'string' },
    test: { type: 'string' },
  },
});

function fail(message) {
  console.error(`rust.mjs: ${message}`);
  process.exit(1);
}

const testing = args.test !== undefined;
for (const name of testing ? ['crate', 'temporal-capi', 'cache'] : ['crate', 'temporal-capi', 'cache', 'target', 'out']) {
  if (!args[name]) fail(`--${name} is required`);
}

function detectRustupHost() {
  const cpu = { arm64: 'aarch64', x64: 'x86_64' }[os.arch()];
  if (!cpu) fail(`unsupported build CPU ${os.arch()}`);
  if (process.platform === 'darwin') return `${cpu}-apple-darwin`;
  if (process.platform === 'win32') return `${cpu}-pc-windows-msvc`;
  if (process.platform === 'linux') {
    const glibc = process.report.getReport().header.glibcVersionRuntime;
    return `${cpu}-unknown-linux-${glibc ? 'gnu' : 'musl'}`;
  }
  fail(`unsupported build system ${process.platform}`);
}

function run(command, argv, options) {
  const result = spawnSync(command, argv, { stdio: 'inherit', ...options });
  if (result.error) fail(`${command}: ${result.error.message}`);
  if (result.status !== 0) process.exit(result.status ?? 1);
}

function copy(from, to) {
  fs.copyFileSync(from, to);
  const stat = fs.statSync(from);
  fs.utimesSync(to, stat.atime, stat.mtime);
}

function writeDepfile(cargoDepfile, target, depfile) {
  const files = new Set();
  const visited = new Set();

  for (const line of fs.readFileSync(cargoDepfile, 'utf8').split('\n')) {
    const [, ...inputs] = line.split(/(?<!\\) /);
    for (const input of inputs) {
      const file = input.replaceAll('\\ ', ' ');
      if (!file.startsWith(targetDir + path.sep)) files.add(file);
    }
  }

  for (const file of [...files]) {
    for (let dir = path.dirname(file); !visited.has(dir); dir = path.dirname(dir)) {
      visited.add(dir);
      const manifest = path.join(dir, 'Cargo.toml');
      if (fs.existsSync(manifest)) files.add(manifest);
    }
  }

  const escape = file => file.replaceAll(path.sep, '/').replace(/[ #]/g, '\\$&').replaceAll('$', '$$$$');
  fs.writeFileSync(depfile, `${escape(target)}: ${[...files].map(escape).join(' ')}\n`);
}

const rustupHost = args['rustup-host'] || detectRustupHost();
const cache = path.join(path.resolve(args.cache), rustupHost);
const rustupHome = path.join(cache, 'rustup');
const cargoHome = path.join(cache, 'cargo');
const exe = rustupHost.includes('windows') ? '.exe' : '';
const providedCargo = process.env.ANT_RUST_CARGO;
const cargo = providedCargo || path.join(cargoHome, 'bin', 'cargo' + exe);
const targetDir = path.join(cache, testing ? 'target-test' : 'target');

const env = { ...process.env };
env.CARGO_TARGET_DIR = targetDir;
if (!testing) {
  const flags = ['-Zunstable-options', '-Cpanic=immediate-abort', '-Cllvm-args=-machine-outliner-reruns=4'];
  if (args.target.includes('-linux-')) flags.push('-Cforce-unwind-tables=no');
  env.RUSTFLAGS = flags.join(' ');
}

if (providedCargo) {
  try {
    if (!fs.statSync(cargo).isFile()) throw new Error();
    fs.accessSync(cargo, fs.constants.X_OK);
  } catch {
    fail(`ANT_RUST_CARGO is not executable: ${cargo}`);
  }
} else {
  env.RUSTUP_HOME = rustupHome;
  env.CARGO_HOME = cargoHome;
  env.PATH = path.join(cargoHome, 'bin') + path.delimiter + (env.PATH ?? '');
}

if (!providedCargo && !fs.existsSync(cargo)) {
  fs.mkdirSync(cache, { recursive: true });
  const rustupInit = path.join(cache, 'rustup-init' + exe);
  const url = `https://static.rust-lang.org/rustup/dist/${rustupHost}/rustup-init${exe}`;
  console.error(`rust.mjs: fetching ${url}`);
  const response = await fetch(url);
  if (!response.ok) fail(`${url}: HTTP ${response.status}`);
  fs.writeFileSync(rustupInit, Buffer.from(await response.arrayBuffer()), { mode: 0o755 });
  fs.chmodSync(rustupInit, 0o755);
  run(rustupInit, ['-y', '--quiet', '--no-modify-path', '--profile', 'minimal', '--default-toolchain', 'none'], { env });
}

const patch = ['--config', 'patch.crates-io.temporal_capi.path=' + JSON.stringify(path.resolve(args['temporal-capi']))];
if (args.silverfir) patch.push('--config', 'patch.crates-io.sf-nano-core.path=' + JSON.stringify(path.resolve(args.silverfir)));

if (testing) {
  const test = [...patch, 'test', '--locked'];
  if (providedCargo) test.push('--offline');
  if (args.features) test.push('--features', args.features);
  if (args.test) test.push(args.test);
  run(cargo, test, { cwd: args.crate, env });
  process.exit(0);
}

const build = [
  '--quiet',
  ...patch,
  'build', '--release', '--target', args.target,
  '--locked',
  '-Zbuild-std=std,panic_abort', '-Zbuild-std-features=optimize_for_size',
];

const headers = [
  ['ANT_SILVERFIR_HEADER', args['silverfir-header-out']],
  ['ANT_SANDBOX_HEADER', args['sandbox-header-out']],
].filter(([, output]) => output);

for (const [variable, output] of headers) {
  env[variable] = path.join(targetDir, args.target, path.basename(output));
}

if (providedCargo) build.push('--offline');
if (args.features) build.push('--features', args.features);
run(cargo, build, { cwd: args.crate, env });

const libName = args.target.endsWith('-windows-msvc') ? 'ant_rust.lib' : 'libant_rust.a';
const library = path.join(targetDir, args.target, 'release', libName);
copy(library, args.out);
if (args.depfile) writeDepfile(library.replace(/\.[^.]+$/, '.d'), args.out, args.depfile);
for (const [variable, output] of headers) copy(env[variable], output);
