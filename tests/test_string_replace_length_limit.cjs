const assert = require("node:assert");

const subject = "1".repeat(1 << 20);
const big = "ab".repeat(1 << 15);
const wide = "é".repeat(1 << 20);
const tooLong = { name: "RangeError", message: "Invalid string length" };

assert.throws(() => subject.replace(/(.+)/g, "$1".repeat(1 << 16)), tooLong);
assert.throws(() => subject.replace(/1+/, "$&".repeat(1 << 12)), tooLong);
assert.throws(() => subject.replace(/1/g, big), tooLong);
assert.throws(() => subject.replace(/1/gy, big), tooLong);
assert.throws(() => subject.replace(/1/g, () => big), tooLong);
assert.throws(() => wide.replace(/é/g, "é".repeat(1 << 15)), tooLong);
assert.throws(() => subject.replaceAll("1", big), tooLong);
let calls = 0;
assert.throws(() => subject.replaceAll("1", () => { calls++; return big; }), tooLong);
assert.equal(calls, Math.floor(require("node:buffer").constants.MAX_STRING_LENGTH / big.length) + 1);

assert.throws(() => ("é" + subject).replace(/1/g, "b".repeat(513)), tooLong);
assert.throws(() => subject.replaceAll("1", "$&".repeat(1 << 15)), tooLong);

assert.equal(subject.replace(/1/g, "ab").length, 2 << 20);
assert.equal(subject.replace(/(1+)/, "$1$1").length, 2 << 20);
assert.equal(subject.replaceAll("1", "$&$&").length, 2 << 20);

assert.equal(subject.replaceAll("1", () => "é").length, 1 << 20);
assert.equal("aéa".replaceAll("a", () => "b"), "béb");
assert.equal("aa".replaceAll("a", (m, i) => (i ? "é" : "b")), "bé");
assert.equal("aa".replaceAll("a", "$$$&$x"), "$a$x$a$x");

for (const n of [31, 32, 33, 64, 65]) {
  const offsets = [];
  const result = ("😀aba".repeat(n) + "ab").replaceAll("aba", (match, offset) => {
    offsets.push(offset);
    return match.toUpperCase();
  });
  assert.equal(result, "😀ABA".repeat(n) + "ab");
  assert.deepStrictEqual(offsets, Array.from({ length: n }, (_, i) => 5 * i + 2));
  assert.equal("a".repeat(n * 2 + 1).replaceAll("aa", "b"), "b".repeat(n) + "a");
}

console.log("string replace length limit ok");
