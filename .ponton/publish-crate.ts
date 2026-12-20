import { mkdtempDisposableSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fail, inputs, run, stop } from 'ponton';
import { installPrebuilts, latestRelease, prepareWorkspace, publishCrate } from './lib/rust.ts';

const token = process.env.CARGO_REGISTRY_TOKEN;
delete process.env.CARGO_REGISTRY_TOKEN;

const release = await latestRelease();
using work = mkdtempDisposableSync(join(tmpdir(), 'ant-crates-'));
const cwd = work.path;

prepareWorkspace(cwd, release);
const prebuilts = await installPrebuilts(cwd, release.tag);

await run('cargo run --package rusty_ant --example embed', { cwd });
await run('cargo test', { cwd });

if (inputs.dry_run === 'true') {
  await run('cargo package --workspace --allow-dirty --no-verify', { cwd });
  await run('ls -l target/package/*.crate', { cwd });
  stop();
}

if (inputs.dry_run !== 'false') fail('dry_run must be true or false');
if (!token) fail('Publishing requires CARGO_REGISTRY_TOKEN');

for (const name of [...prebuilts, 'rusty_ant_sys', 'rusty_ant']) {
  await publishCrate(cwd, name, release.version, token);
}
