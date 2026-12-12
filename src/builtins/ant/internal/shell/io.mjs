import ops from 'ant:internal/shell_ops';
import { encodeOut } from 'ant:internal/shell/bytes';
import { ShellExit } from 'ant:internal/shell/errors';

export function write(ctx, fd, data) {
  const e = ctx.fds[fd];
  if (!e) return false;
  if (e.k === 'cap') {
    e.sink.push(data);
    return true;
  }
  if (e.k === 'host') {
    if (e.pipe) {
      if (e.broken) throw new ShellExit(141);
      e.buf = e.buf ? e.buf + data : data;
      return e.buf.length >= 65536 ? flushEntry(e) : true;
    }
    return ops.write(e.fd, encodeOut(data)).then(r => r === 0);
  }
  return false;
}

export function flushEntry(e) {
  const previous = e.flushing;
  const flush = async () => {
    if (previous) await previous;
    const data = e.buf;
    e.buf = null;
    if (!data) return true;
    if (e.broken) throw new ShellExit(141);
    const r = await ops.pwrite(e.fd, encodeOut(data));
    if (r === 0) return true;
    if (/broken pipe/i.test(r)) {
      e.broken = true;
      throw new ShellExit(141);
    }
    return false;
  };
  const promise = flush();
  e.flushing = promise.catch(() => {});
  return promise;
}

export function flushPipes(ctx) {
  let pending = null;
  const fds = ctx.fds;
  for (let fd = 1; fd < fds.length; fd++) {
    const e = fds[fd];
    if (e && e.pipe && e.buf) {
      const p = flushEntry(e);
      pending = pending ? pending.then(() => p) : p;
    }
  }
  return pending;
}

export function errorMessage(ctx, message) {
  return write(ctx, 2, `ant:shell: ${message}\n`);
}

export async function fillStream(ctx, e, delim, minBytes) {
  const flushed = flushPipes(ctx);
  if (flushed) await flushed;
  while (!e.eof) {
    const available = e.data.length - e.pos;
    if (delim >= 0 && available > 0 && e.data.indexOf(delim, e.pos) !== -1) return;
    if (minBytes > 0 && available >= minBytes) return;
    const chunk = await ops.pread(e.fd, 65536);
    if (typeof chunk === 'string' || chunk.length === 0) {
      e.eof = true;
      return;
    }
    if (available === 0) e.data = chunk;
    else {
      const merged = new Uint8Array(available + chunk.length);
      merged.set(e.data.subarray(e.pos));
      merged.set(chunk, available);
      e.data = merged;
    }
    e.pos = 0;
  }
}

export class IO {
  constructor(ctx) {
    this.ctx = ctx;
    this.outs = null;
    this.errs = null;
  }

  out(text) {
    if (this.outs === null) this.outs = text;
    else this.outs += text;
  }

  err(text) {
    if (this.errs === null) this.errs = text;
    else this.errs += text;
  }

  error(name, message) {
    this.err(`ant:shell: ${name ? name + ': ' : ''}${message}\n`);
  }

  stdin(fd = 0) {
    return this.ctx.fds[fd];
  }

  flush() {
    const stdout = this.outs;
    const stderr = this.errs;
    this.outs = this.errs = null;
    const ok = stdout === null ? true : write(this.ctx, 1, stdout);
    if (stderr === null) return ok;
    if (typeof ok === 'boolean') return this.flushStderr(stderr, ok);
    return ok.then(success => this.flushStderr(stderr, success));
  }

  flushStderr(text, stdoutOk) {
    const result = write(this.ctx, 2, text);
    return typeof result === 'boolean' ? stdoutOk : result.then(() => stdoutOk);
  }
}
