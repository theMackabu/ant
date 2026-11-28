import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { parseArgs } from 'node:util';

const { values: args } = parseArgs({
  options: {
    crate: { type: 'string' },
    'temporal-capi': { type: 'string' },
    cache: { type: 'string' },
    'rustup-host': { type: 'string', default: '' },
    target: { type: 'string' },
    out: { type: 'string' },
    features: { type: 'string', default: '' },
    'header-out': { type: 'string', default: '' },
  },
});

function fail(message) {
  console.error(`rust.mjs: ${message}`);
  process.exit(1);
}

for (const name of ['crate', 'temporal-capi', 'cache', 'target', 'out']) {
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

const rustupHost = args['rustup-host'] || detectRustupHost();
const cache = path.join(path.resolve(args.cache), rustupHost);
const rustupHome = path.join(cache, 'rustup');
const cargoHome = path.join(cache, 'cargo');
const exe = rustupHost.includes('windows') ? '.exe' : '';
const providedCargo = process.env.ANT_RUST_CARGO;
const cargo = providedCargo || path.join(cargoHome, 'bin', 'cargo' + exe);
const targetDir = path.join(cache, 'target');

const env = { ...process.env };
env.CARGO_TARGET_DIR = targetDir;
env.RUSTFLAGS = '-Zunstable-options -Cpanic=immediate-abort';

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

const build = [
  '--quiet',
  '--config', 'patch.crates-io.temporal_capi.path=' + JSON.stringify(path.resolve(args['temporal-capi'])),
  'build', '--release', '--target', args.target,
  '--locked',
  '-Zbuild-std=std,panic_abort', '-Zbuild-std-features=optimize_for_size',
];

const header = path.join(targetDir, args.target, 'ant_sandbox_devices.h');
if (args['header-out']) env.ANT_SANDBOX_HEADER = header;

if (providedCargo) build.push('--offline');
if (args.features) build.push('--features', args.features);
run(cargo, build, { cwd: args.crate, env });

const libName = args.target.endsWith('-windows-msvc') ? 'ant_rust.lib' : 'libant_rust.a';
copy(path.join(targetDir, args.target, 'release', libName), args.out);
if (args['header-out']) copy(header, args['header-out']);
