const assert = require('node:assert/strict');
const { Worker, isMainThread, parentPort, workerData } = require('node:worker_threads');

function format(locale) {
  const number = new Intl.NumberFormat(locale).format(1234567);
  const words = new Intl.ListFormat(locale).format(['one', 'two', 'three']);
  return [number, words];
}

if (isMainThread) {
  const locales = ['en-US', 'en-IN', 'en-US', 'en-IN'];
  const jobs = locales.map(locale => new Promise((resolve, reject) => {
    const worker = new Worker(__filename, { workerData: locale });
    let result;
    worker.once('message', message => { result = message; });
    worker.once('error', reject);
    worker.once('exit', code => code === 0 ? resolve(result) : reject(new Error(`Worker exited with ${code}`)));
  }));
  Promise.all(jobs).then(results => {
    for (let i = 0; i < locales.length; i++) {
      assert.deepEqual(results[i], format(locales[i]));
    }
    assert.equal(results[0][0], '1,234,567');
    assert.equal(results[1][0], '12,34,567');
    console.log('PASS Intl across workers');
  }).catch(error => { console.error(error); process.exitCode = 1; });
} else {
  parentPort.postMessage(format(workerData));
}
