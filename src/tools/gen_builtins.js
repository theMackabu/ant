import * as esbuild from 'esbuild';
import path from 'node:path';

import { fileURLToPath } from 'node:url';
import { readFileSync, writeFileSync } from 'node:fs';
import { brotliCompressSync, constants as zlibConstants } from 'node:zlib';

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

function toDefineReplacements(rawDefinitions) {
  return rawDefinitions.reduce((replacements, definition) => {
    const pivot = definition.indexOf('=');
    if (pivot === -1) {
      throw new Error(`Invalid bootstrap definition: ${definition}`);
    }

    const key = definition.slice(0, pivot);
    let value = definition.slice(pivot + 1);

    if (value === 'true') value = true;
    else if (value === 'false') value = false;

    replacements[`import.meta.env.${key}`] = JSON.stringify(value);
    return replacements;
  }, {});
}

function isBootstrapSource(rootDir, filePath) {
  const relativePath = path.relative(rootDir, filePath).replaceAll('\\', '/');
  return relativePath.startsWith('bootstrap/');
}

async function bundleBootstrap(entryPath, replacements) {
  const output = await esbuild.build({
    entryPoints: [entryPath],
    bundle: true,
    write: false,
    minify: false,
    format: 'esm',
    define: replacements
  });

  if (output.outputFiles.length !== 1) {
    throw new Error(`Expected exactly one bundled output for ${entryPath}`);
  }

  return output.outputFiles[0].contents;
}

const builtinExternals = {
  name: 'builtin-externals',
  setup(build) {
    build.onResolve({ filter: /^(node:|ant:)/ }, args => ({
      path: args.path,
      external: true
    }));
  }
};

const BUNDLE_TARGET = ['es2022'];
const upmSrc = process.env.ANT_UPM_SRC ? path.resolve(process.env.ANT_UPM_SRC) : undefined;

async function bundleUpmWorker(workerPath, workingDir) {
  const output = await esbuild.build({
    entryPoints: [workerPath],
    absWorkingDir: workingDir,
    bundle: true,
    write: false,
    minify: true,
    legalComments: 'none',
    platform: 'neutral',
    format: 'esm',
    target: BUNDLE_TARGET,
    plugins: [builtinExternals]
  });

  if (output.outputFiles.length !== 1) {
    throw new Error(`Expected exactly one bundled output for ${workerPath}`);
  }

  return output.outputFiles[0].text.trim();
}

const UPM_EFFECTFUL = new Set(['trace.ts', 'workers.ts']);

function upmSource(file) {
  return { path: file, sideEffects: path.dirname(file) === upmSrc && !UPM_EFFECTFUL.has(path.basename(file)) ? false : undefined };
}

const upmSources = {
  name: 'upm-sources',
  setup(build) {
    build.onResolve({ filter: /^upm\// }, args => {
      if (!upmSrc) throw new Error(`${args.path}: ANT_UPM_SRC is not set; the upm subproject provides it`);
      return upmSource(path.join(path.dirname(upmSrc), args.path.slice('upm/'.length)));
    });

    build.onResolve({ filter: /^\.\/[a-z-]+\.ts$/ }, args => {
      if (!upmSrc || path.dirname(args.importer) !== upmSrc || UPM_EFFECTFUL.has(args.path.slice(2))) return undefined;
      if (args.path === './run.ts' && path.basename(args.importer) === 'api.ts') {
        return { path: fileURLToPath(new URL('../pkg/run.ts', import.meta.url)) };
      }
      return upmSource(path.join(upmSrc, args.path.slice(2)));
    });
  }
};

const upmInlineWorkers = {
  name: 'upm-inline-workers',
  setup(build) {
    build.onResolve({ filter: /^\.\/workers\.ts$/ }, args => {
      if (!upmSrc || path.dirname(args.importer) !== upmSrc) return undefined;
      const pool = args.importer.match(/[\\/]([a-z]+)-pool\.ts$/u);
      if (!pool) return undefined;
      return {
        path: `${pool[1]}-worker.ts`,
        namespace: 'upm-worker',
        pluginData: { file: path.join(upmSrc, `${pool[1]}-worker.ts`), name: `${pool[1]}Worker` }
      };
    });

    build.onLoad({ filter: /.*/, namespace: 'upm-worker' }, async args => {
      const { file, name } = args.pluginData;
      const code = (await bundleUpmWorker(file, build.initialOptions.absWorkingDir)).replace(/[%?#\t\n\r]/g, encodeURIComponent);
      const url = JSON.stringify(`data:text/javascript,${code}`);
      return {
        contents: `export const ${name} = () => new URL(${url});`,
        loader: 'js',
        watchFiles: [file]
      };
    });
  }
};

function readBuildDirectives(entryPath) {
  const prefix = '// @ant: ';
  const directives = new Set();
  
  for (const line of readFileSync(entryPath, 'utf8').split('\n')) {
    if (!line.startsWith(prefix)) break;
    directives.add(line.slice(prefix.length).trim());
  }
  
  return {
    compact: directives.has('compact_on_build'),
    prefixOnly: directives.has('prefix_only')
  };
}

async function bundleBuiltin(entryPath, format, workingDir, compact) {
  const output = await esbuild.build({
    entryPoints: [entryPath],
    absWorkingDir: workingDir,
    bundle: true,
    write: false,
    minifyWhitespace: compact,
    minifySyntax: compact,
    minifyIdentifiers: false,
    legalComments: 'eof',
    nodePaths: [fileURLToPath(new URL('./node_modules/', import.meta.url))],
    platform: 'neutral',
    format: format === 'MODULE_EVAL_FORMAT_ESM' ? 'esm' : 'cjs',
    target: BUNDLE_TARGET,
    plugins: [upmSources, upmInlineWorkers, builtinExternals]
  });

  if (output.outputFiles.length !== 1) {
    throw new Error(`Expected exactly one bundled output for ${entryPath}`);
  }

  return output.outputFiles[0].contents;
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

function generateSnapshotHeader(inputFile, bytes) {
  const lines = [];
  for (let i = 0; i < bytes.length; i += 16) {
    lines.push('  ' + bytes.slice(i, i + 16).join(', '));
  }

  return `/* Auto-generated snapshot from ${inputFile} */
/* DO NOT EDIT - Generated during build */

#ifndef ANT_SNAPSHOT_DATA_H
#define ANT_SNAPSHOT_DATA_H

#include <stddef.h>
#include <stdint.h>

static const uint8_t ant_snapshot_source[] = {
${lines.join(',\n')}
};

/* bundled source size: ${bytes.length} bytes */
static const size_t ant_snapshot_source_len = ${bytes.length};

#endif /* ANT_SNAPSHOT_DATA_H */
`;
}

async function main() {
  const args = process.argv.slice(2);
  const separator = args.indexOf('--');
  if (args.length < 6 || separator < 4) {
    console.error(
      `Usage: ${process.argv[1]} <builtins-root> <builtin-output.h> <snapshot-output.h> ` + '<bootstrap-entry> [KEY=value...] -- <entry...>'
    );
    process.exit(1);
  }

  const [builtinsRoot, builtinOutputFile, snapshotOutputFile, bootstrapEntry] = args;
  const rawDefinitions = args.slice(4, separator);
  const entryFiles = args.slice(separator + 1);
  const replacements = toDefineReplacements(rawDefinitions);
  const workingDir = path.resolve(builtinsRoot, '../..');
  const bundles = await Promise.all(
    entryFiles
      .filter(entryPath => !isBootstrapSource(builtinsRoot, entryPath))
      .map(async entryPath => {
        const specifier = toSpecifier(builtinsRoot, entryPath);
        const format = toFormat(entryPath);
        const { compact, prefixOnly } = readBuildDirectives(entryPath);
        const bytes = await bundleBuiltin(entryPath, format, workingDir, compact);
        const specifiers = prefixOnly ? [specifier] : [specifier, ...toAliasSpecifiers(specifier)];
        return { entryPath, specifier, specifiers, prefixOnly, format, bytes };
      })
  );

  const snapshotBytes = await bundleBootstrap(bootstrapEntry, replacements);
  const builtinResult = generateBuiltinHeader(builtinsRoot, bundles);
  const builtinHeader = builtinResult.text;
  const snapshotHeader = generateSnapshotHeader(bootstrapEntry, snapshotBytes);
  const totalBundledBytes = bundles.reduce((sum, bundle) => sum + bundle.bytes.length, 0);

  writeFileSync(builtinOutputFile, builtinHeader);
  writeFileSync(snapshotOutputFile, snapshotHeader);

  console.log(`builtins generated successfully:`);
  console.log(`  builtin bundle: ${builtinOutputFile}`);
  console.log(`  builtin modules: ${bundles.length}`);
  console.log(`  builtin size: ${totalBundledBytes} bytes`);
  console.log(
    `  builtin stored: ${builtinResult.storedBytes} bytes brotli` +
    ` (${(100 * (1 - builtinResult.storedBytes / totalBundledBytes)).toFixed(1)}% smaller,` +
    ` ${builtinResult.compressedCount}/${bundles.length} modules compressed)`
  );
  console.log(`  bootstrap snapshot: ${snapshotOutputFile}`);
  console.log(`  bootstrap size: ${snapshotBytes.length} bytes`);
  console.log(`  bootstrap replacements: ${Object.keys(replacements).length}`);
}

main().catch(error => {
  console.error(error);
  process.exit(1);
});
