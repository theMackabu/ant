import path from 'node:path';
import { linkFields } from './introspect.mjs';
import { shellQuote } from './shell.mjs';
import { render } from './template.mjs';
import { writeFile } from './util.mjs';

function cmakeList(items) {
  return '"' + items.map(item => item.replaceAll('\\', '\\\\').replaceAll('"', '\\"').replaceAll(';', '\;')).join(';') + '"';
}

function linkerArguments(link) {
  return [
    ...link.search.map(dir => `-L${dir}`),
    ...link.libs.map(lib => `-l${lib}`),
    ...link.frameworks.map(name => `-framework ${name}`),
    ...link.args,
  ];
}

export function createManifest({ args, archiveName, shared, defines, systemLibs }) {
  return {
    version: args.version,
    archive: `lib/${archiveName}`,
    shared,
    include: 'include',
    defines: defines.map(d => d.slice(2)),
    cxx_runtime: args['cxx-runtime'] ?? '',
    target: { system: args.system ?? '', cpu: args.cpu ?? '', deployment: args.deployment ?? '' },
    link: linkFields(systemLibs),
  };
}

export function writeMetadata(out, manifest, { defines, systemLibs }) {
  const runtime = manifest.cxx_runtime ? [`-l${manifest.cxx_runtime}`] : [];
  const archive = '${libdir}/' + path.basename(manifest.archive);

  writeFile(path.join(out, 'lib', 'libant.json'), JSON.stringify(manifest, null, 2) + '\n');

  writeFile(
    path.join(out, 'lib', 'pkgconfig', 'libant.pc'),
    render('libant.pc.in', {
      VERSION: manifest.version,
      CFLAGS: ['-I${includedir}', ...defines.map(shellQuote)].join(' '),
      LIBS: [archive, ...systemLibs.map(shellQuote), ...runtime].join(' '),
    }),
  );

  writeFile(
    path.join(out, 'lib', 'cmake', 'ant', 'AntConfig.cmake'),
    render('AntConfig.cmake.in', {
      VERSION: manifest.version,
      DEPLOYMENT: manifest.target.deployment,
      ARCHIVE: manifest.archive,
      INCLUDE: manifest.include,
      DEFINES: cmakeList(manifest.defines),
      LIBRARIES: cmakeList(linkerArguments(manifest.link)),
    }),
  );
}
