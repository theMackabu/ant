abi_json = files('abi.json')
abi_value = files('scripts/abi-value.mjs')

configure_file(
  output: 'version.json',
  output_format: 'json',
  configuration: {'version': '@0@.@1@.@2@-g@3@'.format(version_major, version_minor, version_patch, git_hash)},
)

initial_memory = run_command(node, abi_value, abi_json, 'INITIAL_MEMORY', check: true).stdout().strip()
maximum_memory = run_command(node, abi_value, abi_json, 'MAX_MEMORY_LIMIT', check: true).stdout().strip()

wasm_sources = []
foreach f : source_groups['wasm']
  wasm_sources += files('../..' / f)
endforeach

wasm_sources += files(
  'src/bridge.c',
  'src/wasi.c',
  'src/stub/host.c',
  '../../src/stub/jit.c',
  'src/stub/highlight.c',
  'src/stub/runtime.c',
)

wasm_args = [
  '-DANT_WASM_EMBED=1',
  '-D_WASI_EMULATED_GETPID',
  '-fno-math-errno',
  '-fno-trapping-math',
  '-ffunction-sections',
  '-fdata-sections',
  '-Wno-shorten-64-to-32',
]

executable('ant', wasm_sources, io_macros_h, silver_macros_h, unicode_data_h, unicode_regexp_h,
  include_directories: [include, include_directories('src/include')],
  c_args: wasm_args,
  cpp_args: wasm_args,
  dependencies: ant_deps + rust_link_deps,
  link_args: [
    '-Wl,--wrap=__wasi_environ_get',
    '-Wl,--wrap=__wasi_environ_sizes_get',
    '-Wl,--wrap=__wasi_clock_time_get',
    '-Wl,--wrap=__wasi_fd_close',
    '-Wl,--wrap=__wasi_fd_fdstat_get',
    '-Wl,--wrap=__wasi_fd_prestat_get',
    '-Wl,--wrap=__wasi_fd_prestat_dir_name',
    '-Wl,--wrap=__wasi_fd_seek',
    '-Wl,--wrap=__wasi_fd_write',

    '-mexec-model=reactor',
    '-Wl,--import-memory',
    '-Wl,--export-memory',
    '-Wl,--initial-memory=' + initial_memory,
    '-Wl,--max-memory=' + maximum_memory,
    '-Wl,-z,stack-size=1048576',
    '-Wl,--gc-sections',
    '-Wl,--fatal-warnings',
    '-Wl,--error-limit=0',
    '-lwasi-emulated-getpid',
  ],
  name_suffix: 'wasm',
)
