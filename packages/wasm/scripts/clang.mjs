import { basename, dirname, join } from 'node:path';
import { execFileSync, spawnSync } from 'node:child_process';

const [, , compiler, ...compilerArguments] = process.argv;
if (!compiler) throw new Error('The Clang executable was not provided');

// Meson uses the complete `clang --version` output to decide whether Clang
// targets Windows. The Windows wasi-sdk archive name appears in InstalledDir,
// which makes Meson select lld-link even though this compiler targets WASI.
// The first line contains everything Meson needs to identify and version Clang.
const isCompilerVersionProbe = compilerArguments.at(-1) === '--version';

// Meson classifies wasi-sdk's wasm-ld as a GNU linker and adds archive group
// flags. wasm-ld resolves archives to a fixed point without those flags and
// deliberately does not accept them.
const args = compilerArguments.filter(
  arg => arg !== '-Wl,--start-group' && arg !== '-Wl,--end-group'
);

const rustArchive = args.find(arg => basename(arg) === 'libant_rust.a');
if (rustArchive) {
  const nm = join(dirname(compiler), process.platform === 'win32' ? 'llvm-nm.exe' : 'llvm-nm');
  const flags = ['--defined-only', '--extern-only', '--just-symbol-name'];
  const symbols = execFileSync(nm, [...flags, rustArchive], { encoding: 'utf8' });
  const bindingSymbol = /^(?:__wbindgen_|__wbg_|__externref_|runtime_)/;

  for (const name of symbols.split(/\r?\n/)) {
    if (bindingSymbol.test(name)) args.push(`-Wl,--export=${name}`);
  }
}

const options = isCompilerVersionProbe ? { encoding: 'utf8' } : { stdio: 'inherit' };
const result = spawnSync(compiler, args, options);

if (result.error) throw result.error;
if (isCompilerVersionProbe) {
  const [version] = result.stdout.split(/\r?\n/, 1);
  if (version) process.stdout.write(`${version}\n`);
  if (result.stderr) process.stderr.write(result.stderr);
}

if (result.signal) process.kill(process.pid, result.signal);
process.exit(result.status ?? 1);
