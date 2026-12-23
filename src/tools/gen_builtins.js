import path from 'node:path';
import { createRequire } from 'node:module';

import { fileURLToPath } from 'node:url';
import { readFileSync, writeFileSync } from 'node:fs';
import { brotliCompressSync, constants as zlibConstants } from 'node:zlib';

// MinGW builds of Node (MSYS2) make rolldown look for a win32-x64-gnu binding,
// which is not published. The msvc binding resolves Node-API from libnode.dll.
if (process.platform === 'win32' && process.arch === 'x64' && process.config.variables.shlib_suffix === 'dll.a') {
  process.env.NAPI_RS_NATIVE_LIBRARY_PATH ??= createRequire(import.meta.url).resolve('@rolldown/binding-win32-x64-msvc');
}

const { build } = await import('rolldown');

function toSpecifier(rootDir, filePath) {
  const relativePath = path.relative(rootDir, filePath).replaceAll('\\', '/');
  const withoutExt = relativePath.replace(/\.(cts|mts|ts|cjs|mjs|js)$/u, '');

  if (withoutExt.startsWith('node/')) {
    return `node:${withoutExt.slice('node/'.length)}`;
  }

  if (withoutExt.startsWith('ant/')) {
    return `ant:${withoutExt.slice('ant/'.length)}`;
  }

  throw new Error(`Unsupported builtin module path: ${relativePath}`);
}

function toAliasSpecifiers(specifier) {
  if (specifier === 'node:path' || specifier === 'node:path/posix' || specifier === 'node:path/win32') {
    const name = specifier.slice('node:'.length);
    return [name, `ant:${name}`];
  }
  if (specifier.startsWith('node:')) return [specifier.slice('node:'.length)];
  return [];
}

function toNameKind(specifier) {
  if (specifier.startsWith('node:')) return 'ANT_BUILTIN_NAME_NODE';
  if (specifier.startsWith('ant:')) return 'ANT_BUILTIN_NAME_ANT';
  return 'ANT_BUILTIN_NAME_BARE';
}

function toFormat(filePath) {
  if (/\.(cts|cjs)$/u.test(filePath)) return 'MODULE_EVAL_FORMAT_CJS';
  if (/\.(mts|mjs)$/u.test(filePath)) return 'MODULE_EVAL_FORMAT_ESM';
  return 'MODULE_EVAL_FORMAT_UNKNOWN';
}

const builtinExternals = {
  name: 'builtin-externals',
  resolveId(specifier) {
    if (/^(node:|ant:)/u.test(specifier)) return { id: specifier, external: true };
  }
};

const BUNDLE_TARGET = 'es2022';
const upmSrc = process.env.ANT_UPM_SRC ? path.resolve(process.env.ANT_UPM_SRC) : undefined;

async function bundle(entryPath, workingDir, plugins, output) {
  const { output: chunks } = await build({
    input: entryPath,
    cwd: workingDir,
    write: false,
    platform: 'neutral',
    transform: { target: BUNDLE_TARGET },
    resolve: { modules: [fileURLToPath(new URL('./node_modules/', import.meta.url)), 'node_modules'] },
    plugins,
    output: { codeSplitting: false, ...output }
  });

  if (chunks.length !== 1) {
    throw new Error(`Expected exactly one bundled output for ${entryPath}`);
  }

  return chunks[0].code;
}

async function bundleUpmWorker(workerPath, workingDir) {
  const code = await bundle(workerPath, workingDir, [builtinExternals], {
    format: 'esm',
    minify: true,
    comments: false
  });
  return code.trim();
}

const UPM_EFFECTFUL = new Set(['trace.ts', 'workers.ts']);
const UPM_WORKER_PREFIX = '\0upm-worker:';

function upmSource(file) {
  return { id: file, moduleSideEffects: path.dirname(file) === upmSrc && !UPM_EFFECTFUL.has(path.basename(file)) ? false : undefined };
}

const upmSources = {
  name: 'upm-sources',
  resolveId(specifier, importer) {
    if (specifier.startsWith('upm/')) {
      if (!upmSrc) throw new Error(`${specifier}: ANT_UPM_SRC is not set; the upm subproject provides it`);
      return upmSource(path.join(path.dirname(upmSrc), specifier.slice('upm/'.length)));
    }

    if (!/^\.\/[a-z-]+\.ts$/u.test(specifier)) return undefined;
    if (!upmSrc || !importer || path.dirname(importer) !== upmSrc || UPM_EFFECTFUL.has(specifier.slice(2))) return undefined;
    if (specifier === './run.ts' && path.basename(importer) === 'api.ts') {
      return { id: fileURLToPath(new URL('../pkg/run.ts', import.meta.url)) };
    }
    return upmSource(path.join(upmSrc, specifier.slice(2)));
  }
};

const upmInlineWorkers = workingDir => ({
  name: 'upm-inline-workers',
  resolveId(specifier, importer) {
    if (specifier !== './workers.ts' || !upmSrc || !importer || path.dirname(importer) !== upmSrc) return undefined;
    const pool = importer.match(/[\\/]([a-z]+)-pool\.ts$/u);
    return pool ? { id: UPM_WORKER_PREFIX + pool[1] } : undefined;
  },
  async load(id) {
    if (!id.startsWith(UPM_WORKER_PREFIX)) return undefined;
    const name = id.slice(UPM_WORKER_PREFIX.length);
    const code = (await bundleUpmWorker(path.join(upmSrc, `${name}-worker.ts`), workingDir)).replace(/[%?#\t\n\r]/g, encodeURIComponent);
    const url = JSON.stringify(`data:text/javascript,${code}`);
    return {
      code: `export const ${name}Worker = () => new URL(${url});`,
      moduleType: 'js'
    };
  }
});

function readBuildDirectives(entryPath) {
  const prefix = '// @ant: ';
  const directives = new Set();
  
  for (const line of readFileSync(entryPath, 'utf8').split('\n')) {
    if (!line.startsWith(prefix)) break;
    directives.add(line.slice(prefix.length).trim());
  }
  
  const mangle = directives.has('mangle_on_build');
  return {
    mangle,
    compact: mangle || directives.has('compact_on_build'),
    prefixOnly: directives.has('prefix_only')
  };
}

async function bundleBuiltin(entryPath, format, workingDir, { compact, mangle }) {
  const code = await bundle(entryPath, workingDir, [upmSources, upmInlineWorkers(workingDir), builtinExternals], {
    format: format === 'MODULE_EVAL_FORMAT_ESM' ? 'esm' : 'cjs',
    minify: compact && { compress: true, mangle, codegen: true },
    comments: { legal: true, annotation: false, jsdoc: false }
  });
  return Buffer.from(code);
}

function generateBuiltinHeader(rootDir, bundles) {
  const lines = [];

  lines.push('/* Auto-generated builtin bundle data. DO NOT EDIT. */');
  lines.push('');
  lines.push('#ifndef ANT_BUILTIN_BUNDLE_DATA_H');
  lines.push('#define ANT_BUILTIN_BUNDLE_DATA_H');
  lines.push('');
  lines.push('#include <stddef.h>');
  lines.push('#include <stdint.h>');
  lines.push('');

  const stored = bundles.map(bundle => {
    const lgwin = Math.min(24, Math.max(10, Math.ceil(Math.log2(bundle.bytes.length + 1))));
    const compressed = brotliCompressSync(bundle.bytes, {
      params: {
        [zlibConstants.BROTLI_PARAM_MODE]: zlibConstants.BROTLI_MODE_TEXT,
        [zlibConstants.BROTLI_PARAM_QUALITY]: zlibConstants.BROTLI_MAX_QUALITY,
        [zlibConstants.BROTLI_PARAM_LGWIN]: lgwin,
        [zlibConstants.BROTLI_PARAM_SIZE_HINT]: bundle.bytes.length,
      },
    });
    return compressed.length < bundle.bytes.length
      ? { bytes: compressed, rawLen: bundle.bytes.length }
      : { bytes: bundle.bytes, rawLen: bundle.bytes.length };
  });

  bundles.forEach((bundle, index) => {
    const bytes = stored[index].bytes;
    const byteLines = [];
    
    for (let i = 0; i < bytes.length; i += 16) {
      byteLines.push('  ' + Array.from(bytes.slice(i, i + 16)).join(', '));
    }

    const how = bytes.length < stored[index].rawLen
      ? `brotli ${stored[index].rawLen} -> ${bytes.length}`
      : `stored ${bytes.length}`;
    
    lines.push(`/* ${bundle.specifier} <- ${path.relative(rootDir, bundle.entryPath).replaceAll('\\', '/')} (${how}) */`);
    lines.push(`static const uint8_t ant_builtin_bundle_${index}[] = {`);
    lines.push(byteLines.join(',\n'));
    lines.push('};');
    lines.push('');
  });

  lines.push('static const ant_builtin_bundle_module_t ant_builtin_bundle_modules[] = {');
  bundles.forEach((bundle, index) => {
    lines.push(`  { ant_builtin_bundle_${index}, sizeof(ant_builtin_bundle_${index}), ${stored[index].rawLen}, ${bundle.format} },`);
  });
  lines.push('};');
  lines.push('');
  lines.push('static const ant_builtin_bundle_alias_t ant_builtin_bundle_aliases[] = {');
  bundles.forEach((bundle, index) => {
    for (const specifier of bundle.specifiers) {
      const listed = bundle.prefixOnly ? specifier.startsWith('node:') : !specifier.includes(':');
      lines.push(`  { ${JSON.stringify(specifier)}, ${specifier.length}, ${JSON.stringify(bundle.specifier)}, ${index}, ${toNameKind(specifier)}, ${listed} },`);
    }
  });
  lines.push('};');
  lines.push('');
  lines.push('static const size_t ant_builtin_bundle_module_count =');
  lines.push('  sizeof(ant_builtin_bundle_modules) / sizeof(ant_builtin_bundle_modules[0]);');
  lines.push('');
  lines.push('static const size_t ant_builtin_bundle_alias_count =');
  lines.push('  sizeof(ant_builtin_bundle_aliases) / sizeof(ant_builtin_bundle_aliases[0]);');
  lines.push('');
  lines.push('#endif');

  return {
    text: lines.join('\n') + '\n',
    storedBytes: stored.reduce((n, e) => n + e.bytes.length, 0),
    compressedCount: stored.filter(e => e.bytes.length < e.rawLen).length,
  };
}

async function main() {
  const [builtinsRoot, builtinOutputFile, ...entryFiles] = process.argv.slice(2);
  if (!entryFiles.length) {
    console.error(`Usage: ${process.argv[1]} <builtins-root> <builtin-output.h> <entry...>`);
    process.exit(1);
  }

  const workingDir = path.resolve(builtinsRoot, '../..');
  const bundles = await Promise.all(
    entryFiles.map(async entryPath => {
      const specifier = toSpecifier(builtinsRoot, entryPath);
      const format = toFormat(entryPath);
      const directives = readBuildDirectives(entryPath);
      const { prefixOnly } = directives;
      const bytes = await bundleBuiltin(entryPath, format, workingDir, directives);
      const specifiers = prefixOnly ? [specifier] : [specifier, ...toAliasSpecifiers(specifier)];
      return { entryPath, specifier, specifiers, prefixOnly, format, bytes };
    })
  );

  const builtinResult = generateBuiltinHeader(builtinsRoot, bundles);
  const totalBundledBytes = bundles.reduce((sum, bundle) => sum + bundle.bytes.length, 0);

  writeFileSync(builtinOutputFile, builtinResult.text);

  console.log(`builtins generated successfully:`);
  console.log(`  builtin bundle: ${builtinOutputFile}`);
  console.log(`  builtin modules: ${bundles.length}`);
  console.log(`  builtin size: ${totalBundledBytes} bytes`);
  console.log(
    `  builtin stored: ${builtinResult.storedBytes} bytes brotli` +
    ` (${(100 * (1 - builtinResult.storedBytes / totalBundledBytes)).toFixed(1)}% smaller,` +
    ` ${builtinResult.compressedCount}/${bundles.length} modules compressed)`
  );
}

main().catch(error => {
  console.error(error);
  process.exit(1);
});
