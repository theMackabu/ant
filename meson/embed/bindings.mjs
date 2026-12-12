import fs from 'node:fs';
import path from 'node:path';
import { fail, isFile, realpath, run } from './util.mjs';

const BINDINGS = {
  rust(args, env, check) {
    const manifest = path.join(args.package, 'Cargo.toml');
    const base = [args.tool, 'build', '--manifest-path', manifest, '--target-dir', args.work];
    run([...base, '--package', 'rusty_ant', '--example', 'embed'], { env });
    if (check) run([args.tool, 'test', '--manifest-path', manifest, '--target-dir', args.work], { env });
    return path.join(args.work, 'debug', 'examples', 'embed');
  },

  zig(args, env, check) {
    const prefix = path.join(args.work, 'out');
    const base = [args.tool, 'build', '--build-file', path.join(args.package, 'build.zig'), `-Dant-embed=${args.dist}`];
    const dirs = ['--prefix', prefix, '--cache-dir', path.join(args.work, 'cache')];
    run([...base, ...dirs, 'install', ...(check ? ['test'] : [])], { env, cwd: args.package });
    return path.join(prefix, 'bin', 'ant-zig-example');
  },

  cxx(args, env, check) {
    const configure = [args.tool, '-S', args.package, '-B', args.work, `-DANT_EMBED_DIR=${args.dist}`, '-DCMAKE_BUILD_TYPE=Release'];
    if (args.cxx?.length) configure.push(`-DCMAKE_CXX_COMPILER=${args.cxx[0]}`);
    if (args.generator) configure.push('-G', args.generator);
    run(configure, { env });
    run([args.tool, '--build', args.work], { env });
    if (check) run([path.join(path.dirname(args.tool), 'ctest'), '--test-dir', args.work, '--output-on-failure'], { env });
    return path.join(args.work, 'ant-cxx-example');
  },

  go(args, env, check) {
    const wrapper = path.join(args.package, 'embed.sh');
    const built = path.join(args.work, 'ant-go-example');
    run([wrapper, args.tool, 'build', '-o', built, './example'], { env });
    if (check) run([wrapper, args.tool, 'test', '-count=1', './...'], { env });
    return built;
  },

  swift(args, env, check) {
    const system = Object.fromEntries(Object.entries(env).filter(([name]) => !TOOLCHAIN_VARIABLES.includes(name)));
    const base = ['--package-path', args.package, '--scratch-path', args.work];
    run([args.tool, 'build', ...base], { env: system });
    if (check) run([args.tool, 'test', ...base], { env: system });
    return path.join(args.work, 'debug', 'ant-swift-example');
  },
};

const TOOLCHAIN_VARIABLES = ['CC', 'CXX', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'SDKROOT'];

const SCRIPTED = {
  python: tool => [
    [tool, 'examples/embed.py'],
    [tool, '-m', 'unittest', 'discover', '-s', 'tests'],
  ],
  ruby: tool => [
    [tool, '-Ilib', 'examples/embed.rb'],
    [tool, '-Ilib', 'test/test_embed.rb'],
  ],
  lua: tool => [
    [tool, 'examples/embed.lua'],
    [tool, 'tests/test_embed.lua'],
  ],
  java: () => [
    ['./build.sh', 'example'],
    ['./build.sh', 'test'],
  ],
  dotnet: tool => [
    [tool, 'run', '-c', 'Release', '--project', 'examples/Ant.Example'],
    [tool, 'run', '-c', 'Release', '--project', 'tests/Ant.Tests'],
  ],
};

function scripted(args, env) {
  const cwd = realpath(args.package);
  const scoped = { ...env, PYTHONPATH: path.join(cwd, 'src') };
  for (const argv of SCRIPTED[args.lang](args.tool)) run(argv, { env: scoped, cwd });
}

export function binding(args) {
  const dist = realpath(args.dist);
  const env = { ...process.env, ANT_EMBED_DIR: dist };
  if (args.lang in SCRIPTED) return scripted(args, env);

  const build = BINDINGS[args.lang];
  if (!build) fail(`unknown binding ${args.lang}`);
  fs.mkdirSync(args.work, { recursive: true });

  const built = build({ ...args, dist, package: realpath(args.package), work: path.resolve(args.work) }, env, args.check);
  if (args.out) fs.copyFileSync(isFile(built) ? built : built + '.exe', args.out);
}
