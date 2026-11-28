builtin_files = []
foreach f : source_groups['builtins']
  builtin_files += files(src_root / f)
endforeach

builtin_dep_files = []
foreach f : source_groups['builtin_deps']
  builtin_dep_files += files(src_root / f)
endforeach

upm_sub = subproject('upm')

builtins_h = custom_target(
  'builtins',
  input: builtin_files,
  output: ['builtin_bundle_data.h', 'snapshot_data.h'],
  depends: tools_npm_ci,
  depend_files: [files(src_root / 'src' / 'tools' / 'gen_builtins.js')] + builtin_dep_files
    + upm_sub.get_variable('upm_sources') + upm_sub.get_variable('upm_package_json'),
  env: { 'ANT_UPM_SRC': upm_sub.get_variable('upm_src_dir') },
  command: [
    node,
    src_root / 'src' / 'tools' / 'gen_builtins.js',
    src_root / 'src' / 'builtins',
    '@OUTPUT0@',
    '@OUTPUT1@',
    src_root / 'src' / 'builtins' / 'bootstrap' / 'index.ts',
    'GIT_HASH=' + git_longhash,
    'BUILD_TIMESTAMP=' + timestamp,
    'TARGET=' + target_triple,
    'HOST=' + host_machine.system(),
    '--',
    '@INPUT@',
  ],
)
