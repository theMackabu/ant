import { execFileSync } from 'node:child_process';
import { cp, mkdir, readdir, readFile, rm, writeFile } from 'node:fs/promises';

import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';

const [action, ...args] = process.argv.slice(2);
const { values } = parseArgs({
  args,
  options: { 'dry-run': { type: 'boolean' }, only: { type: 'string' } }
});

const targets = ['npm', 'antland'];
if (!['pack', 'publish'].includes(action) || (values.only !== undefined && !targets.includes(values.only))) {
  throw new Error('Expected pack or publish with optional --only npm|antland and --dry-run');
}

const root = new URL('../', import.meta.url);
const manifest = JSON.parse(await readFile(new URL('package.json', root), 'utf8'));

delete manifest.private;
delete manifest.scripts;

const { version } = JSON.parse(await readFile(new URL('build/packages/wasm/version.json', root), 'utf8'));
if (!/^\d+\.\d+\.\d+-g[0-9a-f]{8}$/.test(version)) throw new Error(`Expected an Ant Git revision, got ${version}`);

const guides = await readdir(new URL('docs/', root), { withFileTypes: true });
const markdown = [
  'README.md',
  'examples/README.md',
  ...guides.filter(file => file.isFile() && file.name.endsWith('.md')).map(file => `docs/${file.name}`)
];

const dryRun = values['dry-run'] || process.env.npm_config_dry_run === 'true' ? ['--dry-run'] : [];

for (const target of values.only ? [values.only] : targets) {
  const name = target === 'npm' ? manifest.name : '@ant/wasm';
  const dir = new URL(`build/${target}/`, root);
  await rm(dir, { recursive: true, force: true });
  await mkdir(dir, { recursive: true });
  for (const path of ['dist', 'examples']) {
    await cp(new URL(path, root), new URL(path, dir), { recursive: true });
  }
  await mkdir(new URL('docs/', dir));
  for (const path of markdown) {
    const text = await readFile(new URL(path, root), 'utf8');
    await writeFile(new URL(path, dir), text.replaceAll(manifest.name, name));
  }
  await cp(new URL('../../LICENSE.txt', root), new URL('LICENSE', dir));
  await writeFile(new URL('package.json', dir), JSON.stringify({ ...manifest, name, version }, null, 2) + '\n');

  console.log(`${target}: ${name}@${version}`);
  const options = { cwd: fileURLToPath(dir), stdio: 'inherit', shell: process.platform === 'win32' };
  if (action === 'pack') {
    const destination = '../archives';
    await mkdir(new URL(destination, dir), { recursive: true });
    execFileSync('npm', ['pack', '--pack-destination', destination, ...dryRun], options);
  } else if (target === 'npm') {
    execFileSync('npm', ['publish', '--tag', 'latest', ...dryRun], options);
  } else {
    execFileSync('npx', ['--yes', 'antland@0.0.8', 'publish', '--tag', 'latest', ...dryRun], options);
  }
}
