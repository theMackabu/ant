import { existsSync, readFileSync, writeFileSync } from 'node:fs';

const [resultsPath, previousPath, summaryPath] = process.argv.slice(2);
if (!resultsPath) {
  console.error('usage: ant tools/test262/compare.mjs <results.json> [previous.json] [summary.md]');
  process.exit(2);
}

const results = JSON.parse(readFileSync(resultsPath, 'utf8'));
const previous = previousPath && existsSync(previousPath) ? JSON.parse(readFileSync(previousPath, 'utf8')) : null;

const passes = outcome => outcome === 'PASS';
const describe = outcome => (typeof outcome === 'string' ? outcome : JSON.stringify(outcome)).replace(/\s+/g, ' ').slice(0, 160);

const regressions = [];
const fixes = [];
const sameSuite = previous && previous.test262.revision === results.test262.revision;

for (const [test, before] of Object.entries(previous ? previous.tests : {})) {
  const ran = test in results.tests;
  if (!ran && !sameSuite) continue;

  const outcome = ran ? results.tests[test] : 'did not run';
  if (passes(before) && !passes(outcome)) regressions.push([test, outcome]);
  if (!passes(before) && passes(outcome)) fixes.push(test);
}

const row = (name, group) => `| ${name} | ${group.passed} | ${group.failed} | ${group.pass_percent.toFixed(2)}% |`;
const lines = [
  '## test262',
  '',
  `test262 \`${results.test262.revision.slice(0, 12)}\`, runner \`${results.runner.revision.slice(0, 12)}\``,
  '',
  '| Group | Passed | Failed | Pass rate |',
  '|---|---:|---:|---:|',
  ...Object.entries(results.summary).map(([name, group]) => row(name, group)),
  '',
  previous
    ? `Against the previous run: ${fixes.length} newly passing, ${regressions.length} newly failing.`
    : 'No previous run to compare with.',
];

if (regressions.length) {
  lines.push('', '### Newly failing', '');
  for (const [test, outcome] of regressions.slice(0, 200)) lines.push(`- \`${test}\`: ${describe(outcome)}`);
  if (regressions.length > 200) lines.push(`- and ${regressions.length - 200} more`);
}

const summary = lines.join('\n') + '\n';
console.log(summary);
if (summaryPath) writeFileSync(summaryPath, summary, { flag: 'a' });
process.exit(regressions.length ? 1 : 0);
