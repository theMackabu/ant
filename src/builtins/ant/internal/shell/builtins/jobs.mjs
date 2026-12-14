// @ant: compact_on_build
import { argString, define, defineSpecial } from 'ant:internal/shell/builtins/shared';
import { shellQuote } from 'ant:internal/shell/expansion';
import { SIGNALS, signalNumber } from 'ant:internal/shell/command';
import { findJob, setSignalTrap, signalJob } from 'ant:internal/shell/runtime';

define('wait', async (ctx, argv, io) => {
  const jobs = ctx.root.jobs ?? new Map();
  let args = argv.slice(1).map(argString);
  let next = false;
  while (args[0] === '-n' || args[0] === '-f') {
    if (args[0] === '-n') next = true;
    args = args.slice(1);
  }
  if (next) {
    const pending = [...jobs.values()].filter(job => !job.done);
    const done = [...jobs.values()].filter(job => job.done);
    if (done.length) {
      jobs.delete(done[0].n);
      return done[0].status;
    }
    if (!pending.length) return 127;
    const job = await Promise.race(pending.map(job => job.promise.then(() => job)));
    jobs.delete(job.n);
    return job.status;
  }
  if (args.length === 0) {
    for (const job of [...jobs.values()]) await job.promise;
    jobs.clear();
    return 0;
  }
  let status = 0;
  for (const spec of args) {
    const job = findJob(ctx, spec);
    if (!job) {
      io.error('wait', /^[0-9]+$/.test(spec) ? `pid ${spec} is not a child of this shell` : `${spec}: no such job`);
      status = 127;
      continue;
    }
    status = await job.promise;
    jobs.delete(job.n);
  }
  return status;
}, { stdin: true });

function jobState(job) {
  if (!job.done) return 'Running';
  return job.status === 0 ? 'Done' : job.status > 128 && SIGNALS[job.status - 128] ? signalDescription(SIGNALS[job.status - 128]) : `Exit ${job.status}`;
}

function signalDescription(name) {
  return { TERM: 'Terminated', KILL: 'Killed', INT: 'Interrupt', HUP: 'Hangup', QUIT: 'Quit', PIPE: 'Broken pipe', USR1: 'User defined signal 1', USR2: 'User defined signal 2', ALRM: 'Alarm clock' }[name] || name;
}

define('jobs', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  const jobs = [...(ctx.root.jobs ?? new Map()).values()];
  const pidsOnly = args.includes('-p');
  const long = args.includes('-l');
  const running = args.includes('-r');
  const stopped = args.includes('-s');
  const specs = args.filter(a => !a.startsWith('-'));
  const list = specs.length ? specs.map(spec => findJob(ctx, spec)).filter(Boolean) : jobs;
  list.forEach(job => {
    if (running && job.done) return;
    if (stopped) return;
    if (pidsOnly) {
      io.out(`${job.pid}\n`);
      return;
    }
    const index = jobs.indexOf(job);
    const mark = index === jobs.length - 1 ? '+' : index === jobs.length - 2 ? '-' : ' ';
    const state = jobState(job);
    io.out(`[${job.n}]${mark}  ${long ? job.pid + ' ' : ''}${state.padEnd(24)}${job.text}${job.done ? '' : ' &'}\n`);
  });
  for (const job of jobs) if (job.done && !specs.length) ctx.root.jobs.delete(job.n);
  return 0;
});

define('disown', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString).filter(a => !a.startsWith('-'));
  const jobs = ctx.root.jobs;
  if (!jobs) return args.length ? 1 : 0;
  if (argv.slice(1).map(argString).includes('-a')) {
    jobs.clear();
    return 0;
  }
  const specs = args.length ? args : ['%%'];
  let status = 0;
  for (const spec of specs) {
    const job = findJob(ctx, spec);
    if (!job) {
      io.error('disown', `${spec}: no such job`);
      status = 1;
      continue;
    }
    jobs.delete(job.n);
  }
  return status;
});

define('fg bg', (ctx, argv, io) => {
  io.error(argString(argv[0]), 'no job control');
  return 1;
});

define('suspend', (ctx, argv, io) => {
  io.error('suspend', 'cannot suspend a shell without job control');
  return 1;
});

function parseSignal(spec) {
  const s = spec.toUpperCase().replace(/^SIG/, '');
  if (/^[0-9]+$/.test(s)) {
    const n = Number(s);
    if (n === 0) return '0';
    return SIGNALS[n] || null;
  }
  return SIGNALS.includes(s) ? s : null;
}

define('kill', (ctx, argv, io) => {
  let args = argv.slice(1).map(argString);
  let signal = 'TERM';
  if (args[0] === '-l' || args[0] === '-L') {
    if (args.length > 1) {
      for (const spec of args.slice(1)) {
        const n = Number(spec);
        if (/^[0-9]+$/.test(spec)) {
          const name = SIGNALS[n > 128 ? n - 128 : n];
          if (!name) {
            io.error('kill', `${spec}: invalid signal specification`);
            return 1;
          }
          io.out(name + '\n');
        } else {
          const name = parseSignal(spec);
          if (!name) {
            io.error('kill', `${spec}: invalid signal specification`);
            return 1;
          }
          io.out(signalNumber(name) + '\n');
        }
      }
      return 0;
    }
    const names = SIGNALS.slice(1);
    let line = '';
    names.forEach((name, i) => {
      line += `${String(i + 1).padStart(2)}) SIG${name}`;
      line += (i + 1) % 5 === 0 || i === names.length - 1 ? '\n' : '\t';
    });
    io.out(line);
    return 0;
  }
  if (args[0] === '-s' || args[0] === '-n') {
    signal = parseSignal(args[1] || '');
    args = args.slice(2);
  } else if (args[0] && /^-/.test(args[0]) && args[0] !== '--') {
    signal = parseSignal(args[0].slice(1));
    args = args.slice(1);
  }
  if (args[0] === '--') args = args.slice(1);
  if (!signal) {
    io.error('kill', `${argString(argv[1])}: invalid signal specification`);
    return 1;
  }
  if (!args.length) {
    io.err('kill: usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]\n');
    return 2;
  }
  let status = 0;
  for (const target of args) {
    const job = target.startsWith('%') || /^[0-9]+$/.test(target) ? findJob(ctx, target) : null;
    if (target.startsWith('%') && !job) {
      io.error('kill', `${target}: no such job`);
      status = 1;
      continue;
    }
    if (job) {
      if (!signalJob(job, signal) && signal !== '0') {
        io.error('kill', `${target}: no such process`);
        status = 1;
      }
      continue;
    }
    if (!/^-?[0-9]+$/.test(target)) {
      io.error('kill', `${target}: arguments must be process or job IDs`);
      status = 1;
      continue;
    }
    try {
      process.kill(Number(target), signal === '0' ? 0 : 'SIG' + signal);
    } catch (error) {
      io.error('kill', `(${target}) - ${error && error.code === 'EPERM' ? 'Operation not permitted' : 'No such process'}`);
      status = 1;
    }
  }
  return status;
});

function signalName(spec) {
  const s = spec.toUpperCase().replace(/^SIG/, '');
  if (s === '0' || s === 'EXIT') return 'EXIT';
  if (/^[0-9]+$/.test(s)) return SIGNALS[Number(s)] ?? null;
  if (s === 'ERR' || s === 'DEBUG' || s === 'RETURN' || SIGNALS.includes(s)) return s;
  return null;
}

defineSpecial('trap', (ctx, argv, io) => {
  const args = argv.slice(1).map(argString);
  if (args[0] === '--') args.shift();
  if (args.length === 0 || args[0] === '-p') {
    const filter = args.length > 1 ? new Set(args.slice(1).map(signalName)) : null;
    for (const [sig, action] of Object.entries(ctx.traps ?? {})) {
      if (filter && !filter.has(sig)) continue;
      io.out(`trap -- ${shellQuote(action)} ${sig}\n`);
    }
    return 0;
  }
  if (args[0] === '-l') {
    io.out(SIGNALS.slice(1).map((s, i) => `${String(i + 1).padStart(2)}) SIG${s}`).join('\t') + '\n');
    return 0;
  }
  let action = args[0];
  let sigs = args.slice(1);
  if (sigs.length === 0 || /^[0-9]+$/.test(action)) {
    sigs = args;
    action = '-';
  }
  let status = 0;
  for (const spec of sigs) {
    const sig = signalName(spec);
    if (!sig) {
      io.error('trap', `${spec}: invalid signal specification`);
      status = 1;
      continue;
    }
    if (action === '-') {
      if (ctx.traps) delete ctx.traps[sig];
      setSignalTrap(ctx, sig, false);
    } else {
      (ctx.traps ??= Object.create(null))[sig] = action;
      setSignalTrap(ctx, sig, true);
    }
  }
  return status;
});
