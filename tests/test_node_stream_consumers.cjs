const assert = require('node:assert');
const consumers = require('node:stream/consumers');
const { Readable, PassThrough } = require('node:stream');

const { arrayBuffer, blob, buffer, bytes, text, json } = consumers;
const euro = Buffer.from('a€b');
// splits the three bytes of the euro sign across chunks
const split = () => Readable.from([euro.subarray(0, 2), euro.subarray(2, 3), euro.subarray(3)]);

let finished = false;
process.on('exit', () => assert.strictEqual(finished, true, 'test stalled before finishing'));

(async () => {
  assert.deepStrictEqual(Object.keys(consumers).filter(k => k !== 'default').sort(), [
    'arrayBuffer', 'blob', 'buffer', 'bytes', 'json', 'text'
  ]);
  assert.strictEqual(require('stream/consumers').text, text);
  assert.strictEqual((await import('node:stream/consumers')).text, text);

  assert.strictEqual(await text(split()), 'a€b');
  assert.strictEqual(await text(Readable.from(['a', '€', 'b'])), 'a€b');
  assert.strictEqual(await text(Readable.from([])), '');
  assert.strictEqual(await text(Readable.from([euro.subarray(0, 2)])), 'a' + String.fromCharCode(0xfffd));

  const asBuffer = await buffer(split());
  assert.ok(Buffer.isBuffer(asBuffer));
  assert.ok(asBuffer.equals(euro));

  const asBytes = await bytes(split());
  assert.strictEqual(asBytes.constructor, Uint8Array);
  assert.deepStrictEqual([...asBytes], [...euro]);

  const asArrayBuffer = await arrayBuffer(split());
  assert.ok(asArrayBuffer instanceof ArrayBuffer);
  assert.strictEqual(asArrayBuffer.byteLength, euro.length);

  const asBlob = await blob(split());
  assert.ok(asBlob instanceof Blob);
  assert.strictEqual(await asBlob.text(), 'a€b');

  assert.deepStrictEqual(await json(Readable.from(['{"a":', '[1,2]}'])), { a: [1, 2] });
  await assert.rejects(json(Readable.from(['{'])), SyntaxError);

  const web = new ReadableStream({
    start(controller) {
      controller.enqueue(euro.subarray(0, 2));
      controller.enqueue(euro.subarray(2));
      controller.close();
    }
  });
  assert.strictEqual(await text(web), 'a€b');

  const failing = new PassThrough();
  const failed = assert.rejects(buffer(failing), /boom/);
  failing.write('x');
  failing.destroy(new Error('boom'));
  await failed;

  finished = true;
  console.log('PASS: node:stream/consumers');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
