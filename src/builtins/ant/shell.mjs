// @ant: compact_on_build
import { createRequire } from 'node:module';

const load = createRequire(import.meta.url);
const shellStart = Date.now();
const decoder = new TextDecoder();
let compiler, runtime, braceExpand;

function outputText(bytes, encoding) {
  if (encoding && encoding !== 'utf8' && encoding !== 'utf-8') return Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString(encoding);
  return decoder.decode(bytes);
}

const outputMethods = {
  text(encoding) {
    return outputText(this.stdout, encoding);
  },
  json() {
    return JSON.parse(this.text());
  },
  arrayBuffer() {
    return this.stdout.buffer;
  },
  bytes() {
    return new Uint8Array(this.stdout.buffer, this.stdout.byteOffset, this.stdout.byteLength);
  },
  blob() {
    return new Blob([this.stdout]);
  },
  lines() {
    const lines = this.text().split('\n');
    if (lines.length && lines[lines.length - 1] === '') lines.pop();
    return lines;
  }
};

class ShellOutput {
  constructor() {
    throw new TypeError('Illegal constructor');
  }
}

Object.assign(ShellOutput.prototype, outputMethods);

class ShellError extends Error {
  constructor(output) {
    super(`Shell command failed with exit code ${output.exitCode}`);
    this.name = 'ShellError';
    this.exitCode = output.exitCode;
    this.stdout = output.stdout;
    this.stderr = output.stderr;
    this.signalCode = output.signalCode;
  }
}

Object.assign(ShellError.prototype, outputMethods);

function shellOutput(result) {
  Object.setPrototypeOf(result, ShellOutput.prototype);
  return result;
}

function validStdio(mode) {
  return mode === 'capture' || mode === 'inherit';
}

function checkStdio(mode) {
  if (!validStdio(mode)) throw new TypeError("stdio must be 'capture' or 'inherit'");
}

class ShellPromise {
  constructor(fn, values, defaults) {
    this.state = { ...defaults, fn, values, promise: null };
    queueMicrotask(() => {
      if (validStdio(this.state.stdio)) this.run();
    });
  }

  run() {
    const state = this.state;
    if (!state.promise) {
      const { env, cwd, stdio, quiet } = state;
      checkStdio(stdio);
      runtime ??= load('ant:internal/shell/runtime');
      state.promise = runtime.execute(state.fn, state.values, { shellStart, env, cwd, stdio, print: !quiet }).then(result => {
        const output = shellOutput(result);
        if (output.exitCode === 0 || !state.throws) return output;
        throw new ShellError(output);
      });
    }
    return state.promise;
  }

  then(onFulfilled, onRejected) {
    return this.run().then(onFulfilled, onRejected);
  }

  catch(onRejected) {
    return this.run().catch(onRejected);
  }

  finally(onFinally) {
    return this.run().finally(onFinally);
  }

  nothrow() {
    this.state.throws = false;
    return this;
  }

  throws(value = true) {
    this.state.throws = !!value;
    return this;
  }

  quiet(value = true) {
    this.state.quiet = !!value;
    return this;
  }

  stdio(mode) {
    this.state.stdio = mode;
    checkStdio(mode);
    return this;
  }

  env(values) {
    this.state.env = values === undefined ? null : values;
    return this;
  }

  cwd(directory) {
    this.state.cwd = directory === undefined ? null : directory;
    return this;
  }

  text(encoding) {
    return this.run().then(output => output.text(encoding));
  }

  json() {
    return this.run().then(output => output.json());
  }

  arrayBuffer() {
    return this.run().then(output => output.arrayBuffer());
  }

  bytes() {
    return this.run().then(output => output.bytes());
  }

  blob() {
    return this.run().then(output => output.blob());
  }

  lines() {
    const promise = this.run().then(output => output.lines());
    const run = this.run();
    promise[Symbol.asyncIterator] = async function* () {
      const output = await run;
      for (const line of output.text().split('\n')) yield line;
    };
    return promise;
  }
}

Object.defineProperty(ShellOutput, 'name', { value: 'ShellOutput' });
Object.defineProperty(ShellPromise, 'name', { value: 'ShellPromise' });
Object.defineProperty(ShellError, 'name', { value: 'ShellError' });

function templateSegments(strings) {
  if (!Array.isArray(strings)) throw new TypeError('$() must be used as a tagged template');
  const segments = Array.isArray(strings.raw) ? strings.raw : strings;
  if (segments.length === 0) throw new TypeError('$() must be used as a tagged template');
  for (const segment of segments) {
    if (typeof segment !== 'string') throw new TypeError('$() must be used as a tagged template');
  }
  return segments;
}

const ESCAPE_NEEDED = /[^A-Za-z0-9_@%+=:,./-]/;

function escape(value) {
  const text = String(value);
  if (text === '') return '""';
  if (!ESCAPE_NEEDED.test(text)) return text;
  return `"${text.replace(/[\\$`"]/g, '\\$&')}"`;
}

function braces(pattern) {
  braceExpand ??= load('ant:internal/shell/braces').braceExpand;
  return braceExpand([{ t: 'lit', v: String(pattern), q: false }]).map(word => word.map(part => part.v).join(''));
}

function createShell() {
  const shell = function $(strings, ...values) {
    const segments = templateSegments(strings);
    compiler ??= load('ant:internal/shell/compiler');
    return new ShellPromise(compiler.compileTemplate(strings, segments, values), values, shell.defaults);
  };
  shell.defaults = { env: null, cwd: null, throws: true, quiet: true, stdio: 'capture' };
  shell.env = values => {
    shell.defaults = { ...shell.defaults, env: values === undefined ? null : values };
    return shell;
  };
  shell.cwd = directory => {
    shell.defaults = { ...shell.defaults, cwd: directory === undefined ? null : directory };
    return shell;
  };
  shell.nothrow = () => {
    shell.defaults = { ...shell.defaults, throws: false };
    return shell;
  };
  shell.throws = (value = true) => {
    shell.defaults = { ...shell.defaults, throws: !!value };
    return shell;
  };
  shell.quiet = (value = true) => {
    shell.defaults = { ...shell.defaults, quiet: !!value };
    return shell;
  };
  shell.stdio = mode => {
    checkStdio(mode);
    shell.defaults = { ...shell.defaults, stdio: mode };
    return shell;
  };
  shell.escape = escape;
  shell.braces = braces;
  shell.Shell = function Shell() {
    if (!new.target) throw new TypeError("Class constructor Shell cannot be invoked without 'new'");
    return createShell();
  };
  shell.ShellError = ShellError;
  shell.ShellPromise = ShellPromise;
  shell.ShellOutput = ShellOutput;
  return shell;
}

export const $ = createShell();

export { ShellError, ShellPromise, ShellOutput };

export default { $ };
