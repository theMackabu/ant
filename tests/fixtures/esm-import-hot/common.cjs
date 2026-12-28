let hits = 0;
exports.plain = 5;
exports.fn = (x) => x + 100;
Object.defineProperty(exports, 'counted', { enumerable: true, get() { return ++hits; } });
exports.setPlain = (value) => { exports.plain = value; };
