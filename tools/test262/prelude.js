var print = console.log.bind(console);

globalThis.$262 = {
  global: globalThis,

  gc() {
    if (typeof globalThis.gc === "function") return globalThis.gc();
    throw new ReferenceError("gc() not available");
  },

  createRealm() {
    var prelude = $SOURCE;
    var vm = process.getBuiltinModule("node:vm");
    var ctx = vm.createContext({ console, process });
    vm.runInContext(prelude, ctx);
    ctx.$262.context = ctx;
    return ctx.$262;
  },

  evalScript(code) {
    var vm = process.getBuiltinModule("node:vm");
    return this.context ? vm.runInContext(code, this.context) : vm.runInThisContext(code);
  },

  detachArrayBuffer(buffer) {
    buffer.transfer();
    return null;
  },
};
