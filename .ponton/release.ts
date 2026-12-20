import { mkdtempDisposableSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fail, run } from 'ponton';
import { collectAssets, latestStableBuild } from './lib/release.ts';

const build = await latestStableBuild();
const { tag, repo, revision, runId } = build;

using work = mkdtempDisposableSync(join(tmpdir(), 'ant-release-'));
const options = { cwd: work.path, env: { GH_REPO: repo, TAG: tag, SHA: revision } };

if (process.env.GH_REPO && process.env.GH_REPO !== repo) fail(`Expected a build for ${process.env.GH_REPO}`);

const result = await run(`gh run view ${runId} --json headSha,url,conclusion`, options);
const { headSha, url, conclusion } = JSON.parse(result.stdout);

if (headSha !== revision || conclusion !== 'success') fail(`Check the stable build at ${url}`);

const existing = await run('gh release view "$TAG"', { ...options, allowAnyCode: true, pipe: false });
if (existing.exitCode === 0) fail(`${tag} is already released. Publish a new stable build first.`);

await run(`gh run download ${runId} -p "ant-*" -p "libant-*" -p version-ant-linux-x64 -D artifacts`, options);
collectAssets(work.path, build);

await run('gh release create "$TAG" dist/* --draft --target "$SHA" --title "$TAG" --notes ""', options);
