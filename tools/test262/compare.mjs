import { readFileSync, writeFileSync } from 'node:fs';

const [resultsPath, baselinePath, summaryPath] = process.argv.slice(2);
if (!resultsPath || !baselinePath) {
  console.error('usage: ant tools/test262/compare.mjs <results.json> <baseline.json> [summary.md]');
  process.exit(2);
}

const results = JSON.parse(readFileSync(resultsPath, 'utf8'));
const baseline = JSON.parse(readFileSync(baselinePath, 'utf8'));

const passes = outcome => outcome === 'PASS';
const describe = outcome => (typeof outcome === 'string' ? outcome : JSON.stringify(outcome)).replace(/\s+/g, ' ').slice(0, 160);

const regressions = [];
const fixes = [];
for (const [test, outcome] of Object.entries(results.tests)) {
  if (!(test in baseline.tests)) continue;
  const before = passes(baseline.tests[test]);
  const now = passes(outcome);
  if (before && !now) regressions.push([test, outcome]);
  if (!before && now) fixes.push(test);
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
  `Against the committed baseline: ${fixes.length} newly passing, ${regressions.length} newly failing.`,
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
