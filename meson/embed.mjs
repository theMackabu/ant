import { parseArgs } from 'node:util';
import { binding } from './embed/bindings.mjs';
import { bundle } from './embed/bundle.mjs';
import { example } from './embed/example.mjs';
import { prelink } from './embed/prelink.mjs';
import { fail } from './embed/util.mjs';

const COMMANDS = {
  bundle: {
    run: bundle,
    required: ['build-root', 'source-root', 'exe', 'lib', 'nm', 'archiver', 'archiver-style', 'version', 'out'],
  },
  prelink: { run: prelink, required: ['dist', 'build-root', 'exe', 'nm', 'archiver', 'archiver-style', 'out', 'cxx'] },
  example: { run: example, required: ['dist', 'source', 'out', 'cc', 'cxx'] },
  binding: { run: binding, required: ['lang', 'dist', 'package', 'work', 'tool'] },
};

const string = { type: 'string' };
const list = { type: 'string', multiple: true };
const flag = { type: 'boolean', default: false };

const { values, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    'build-root': string,
    'source-root': string,
    exe: string,
    lib: string,
    nm: string,
    objcopy: string,
    'cxx-runtime': string,
    system: string,
    cpu: string,
    deployment: string,
    archiver: string,
    'archiver-style': string,
    version: string,
    out: string,
    dist: string,
    source: string,
    cc: list,
    cxx: list,
    lang: string,
    package: string,
    work: string,
    tool: string,
    generator: string,
    check: flag,
    shared: flag,
    extra: { ...list, default: [] },
  },
});

const command = COMMANDS[positionals[0]];
if (!command || positionals.length !== 1) fail(`usage: embed.mjs <${Object.keys(COMMANDS).join('|')}> [options]`);
for (const name of command.required) if (values[name] === undefined) fail(`--${name} is required`);
command.run(values);
