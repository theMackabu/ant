import { mkdtempDisposableSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { context, run } from 'ponton';

async function changedFiles() {
  const { GITHUB_BASE_REF: base, BEFORE: before } = process.env;
  if (base) return 'git diff --name-only "origin/$GITHUB_BASE_REF...HEAD"';

  if (before && !/^0+$/.test(before)) {
    const commit = await run('git cat-file -e "$BEFORE^{commit}"', { allowAnyCode: true });
    if (commit.exitCode === 0) return 'git diff --name-only "$BEFORE" HEAD';
  }

  const ancestor = await run('git merge-base "origin/$DEFAULT_BRANCH" HEAD', {
    env: { DEFAULT_BRANCH: context.defaultBranch },
    allowAnyCode: true
  });

  return ancestor.exitCode === 0 ? `git diff --name-only ${ancestor.stdout.trim()} HEAD` : 'git ls-files';
}

const check = 'node .github/agents/check_all.js';

if (process.env.GITHUB_ACTIONS === 'true') {
  using dir = mkdtempDisposableSync(join(tmpdir(), 'ant-knowledge-'));
  const env = { FILES: join(dir.path, 'changes') };

  await run(`${await changedFiles()} > "$FILES"`, { env });
  await run(`${check} --files-from "$FILES"`, { env });
} else {
  await run(check);
}
