project('ant', ['c', 'cpp'], default_options: [
  'buildtype=release',
  'optimization=3',
  'c_std=gnu23',
  'cpp_std=gnu++23',
  'default_library=static',
  'b_lto=true',
  'b_lto_threads=8',
  'strip=true',
  'warning_level=2'
], subproject_dir: 'vendor')

node = find_program('node', version: '>=22')
fs = import('fs')
is_static = get_option('static_link')
is_wasi = host_machine.system() == 'wasi'

no_unwind_tables = ['-fno-asynchronous-unwind-tables', '-fno-unwind-tables']
if host_machine.system() == 'linux'
  add_global_arguments(no_unwind_tables, language: 'c')
endif

src_root = meson.project_source_root()
include = include_directories('include')

sandbox_backend_include = include_directories('src/sandbox/backends')
sandbox_opt = get_option('sandbox')

source_groups = {}
foreach line : run_command(node, files('meson/sources.mjs'), files('sources.json'), check: true).stdout().split('\n')
  if line == ''
    continue
  endif
  entry = line.split('\t')
  source_groups += {entry[0]: entry[1].split()}
endforeach

sandbox_supported = not sandbox_opt.disabled() and not ['windows', 'wasi'].contains(host_machine.system())
if sandbox_opt.enabled() and not sandbox_supported
  error('the sandbox is not available on ' + host_machine.system())
endif

jit_supported = get_option('jit').allowed() and not is_wasi

wasm_opt = get_option('wasm')
wasm_supported = not wasm_opt.disabled() and not is_wasi
if wasm_opt.enabled() and not wasm_supported
  error('WebAssembly is not available on ' + host_machine.system())
endif

sandbox_shared_sources = files(source_groups['sandbox_backend:shared'])

sandbox_backend_sources = []
darwin_hvf_supported = host_machine.system() == 'darwin' and host_machine.cpu_family() == 'aarch64'
if host_machine.system() == 'darwin'
  sandbox_backend_sources += files(source_groups['sandbox_backend:darwin'])
  if darwin_hvf_supported
    sandbox_backend_sources += files(source_groups['sandbox_backend:darwin_hvf'])
    sandbox_backend_sources += sandbox_shared_sources
  endif
elif host_machine.system() == 'linux'
  sandbox_backend_sources += files(source_groups['sandbox_backend:linux'])
  sandbox_backend_sources += sandbox_shared_sources
endif

subdir('meson')
subdir('include')

ant_deps += [masks_dep, async_context_macros_dep]
if not is_wasi
  ant_slim_deps += [masks_dep, async_context_macros_dep]
endif

messages_h = custom_target('messages_h',
  input: 'src/cli/messages.toml',
  output: 'messages.h',
  command: [node, files('meson/messages.mjs'), '@INPUT@'],
  depend_files: files('meson/lib/toml.mjs'),
  capture: true,
)

generic_step_h = custom_target('generic_step_h',
  input: ['src/silver/engine.c', 'src/silver/ops/handlers.h', 'meson/generic_step.ops'],
  output: 'generic_step_cases.h',
  command: [node, files('meson/generic_step.mjs'), '@INPUT0@', '@INPUT1@', '@INPUT2@'],
  depend_files: files('meson/generic_step.mjs'),
  capture: true,
)

defgen = generator(node,
  arguments: [src_root / 'meson/defgen.mjs', '@INPUT@', '@OUTPUT@', '@DEPFILE@'],
  output: '@BASENAME@',
  depfile: '@BASENAME@.d',
)

silver_macros_h = defgen.process('src/silver/ops/macros.h.in', preserve_path_from: src_root / 'src')
io_macros_h = defgen.process('src/modules/io_macros.h.in', preserve_path_from: src_root / 'src')

theme_h = custom_target('theme_h',
  input: 'src/highlight/theme.toml',
  output: 'theme.h',
  command: [node, files('meson/theme.mjs'), '@INPUT@'],
  depend_files: files('meson/lib/toml.mjs'),
  capture: true,
)

unicode_data_h = custom_target('unicode_data_h',
  input: ucd_derived_core_properties,
  output: 'unicode_data.h',
  command: [node, files('meson/unicode_tables.mjs'), utf8proc_srcdir, '@INPUT@', '@OUTPUT@'],
  depend_files: files('meson/unicode_tables.mjs'),
)

unicode_regexp_h = custom_target('unicode_regexp_h',
  input: ucd_derived_core_properties,
  output: 'regexp_unicode.h',
  command: [node, files('meson/unicode_regexp.mjs'), ucd_root, '@OUTPUT@'],
  depend_files: files('meson/unicode_regexp.mjs'),
)

if is_wasi
  subdir('packages/wasm')
  subdir_done()
endif

lib_sources = jit_supported ? [] : files('src/stub/jit.c')
intl_sources = []
foreach source : source_groups['engine']
  path = source.replace('\\', '/')
  if path.startswith('src/modules/intl/')
    intl_sources += files(source)
  elif (wasm_supported or not path.startswith('src/wasm/')) and (jit_supported or not path.startswith('src/jit/'))
    lib_sources += files(source)
  endif
endforeach

section_gc_c_args = host_machine.system() != 'darwin' ? ['-ffunction-sections', '-fdata-sections'] : []

sandbox_link_whole = []
if sandbox_supported
  lib_sources += files(source_groups['sandbox_host'])

  sandbox_vm_sources = files(source_groups['sandbox_vm'])

  libsandbox_vm = static_library(
    'sandbox_vm',
    sandbox_vm_sources + sandbox_backend_sources + rust_sandbox_header,
    include_directories: [include, sandbox_backend_include] + rust_sandbox_include,
    c_args: section_gc_c_args,
    dependencies: [dependency('threads'), masks_dep],
  )

  sandbox_vm_dep = declare_dependency(
    sources: rust_sandbox_header,
    link_with: libsandbox_vm,
    include_directories: [include, sandbox_backend_include] + rust_sandbox_include,
    dependencies: [dependency('threads'), masks_dep] + rust_link_deps,
  )

  sandbox_link_whole += libsandbox_vm
  ant_deps += [declare_dependency(compile_args: ['-DANT_HAVE_SANDBOX=1'])]
endif

libintl = static_library(
  'ant-intl',
  intl_sources,
  include_directories: [include],
  dependencies: ant_deps,
  c_args: section_gc_c_args,
  override_options: get_option('buildtype') == 'release' ? ['optimization=s'] : [],
)

libant = static_library(
  'ant',
  lib_sources + [
    builtins_h,
    generic_step_h,
    messages_h,
    io_macros_h,
    silver_macros_h,
    theme_h,
    unicode_data_h,
    unicode_regexp_h,
  ],
  install: true,
  include_directories: [include, sandbox_backend_include] + rust_sandbox_include,
  c_args: section_gc_c_args,
  link_whole: sandbox_link_whole + [libintl],
  dependencies: ant_deps
)

libant_dep = declare_dependency(
  link_with: libant,
  include_directories: [include, sandbox_backend_include] + rust_sandbox_include,
  dependencies: ant_deps + rust_link_deps
)

icf_link_args = []
if host_machine.system() == 'linux'
  icf_link_args = meson.get_compiler('c').get_supported_link_arguments('-Wl,--icf=safe')
endif

link_args = []
if get_option('static_link')
  link_args += ['-static']
endif

ant_link_args = link_args
if host_machine.system() == 'windows'
  ant_link_args += ['-Wl,--stack,134217728']
elif host_machine.system() == 'darwin'
  ant_link_args += ['-Wl,-stack_size,0x2000000']
else
  ant_link_args += ['-Wl,-z,stack-size=134217728']
endif
if get_option('linker_map')
  ant_linkmap = meson.project_build_root() + '/ant.linkmap'
  if host_machine.system() == 'darwin'
    ant_link_args += ['-Wl,-map,' + ant_linkmap]
  else
    ant_link_args += ['-Wl,-Map=' + ant_linkmap]
  endif
endif

ant_link_depends = []
if host_machine.system() == 'darwin'
  llvm_nm = find_program(get_option('llvm_nm'))
  ant_exports = custom_target('ant_exports',
    input: [libant, libuv_lib],
    output: 'ant.exports',
    command: [node, files('meson/exports.mjs'), llvm_nm, '@INPUT@'],
    capture: true,
  )
  ant_link_args += [
    '-Wl,-exported_symbols_list,' + ant_exports.full_path(),
    '-Wl,-dead_strip',
    '-Wl,-no_function_starts',
  ]
  ant_link_depends += [ant_exports]
endif

if host_machine.system() == 'linux'
  ant_link_args += [
    '-Wl,--gc-sections',
    '-Wl,--dynamic-list=' + meson.current_source_dir() / 'meson/ant.dynlist',
  ]
  ant_link_args += icf_link_args
  ant_link_depends += files('meson/ant.dynlist')
endif

ant_exe = executable(
  'ant',
  files('src/main.c') + [messages_h],
  dependencies: libant_dep,
  link_args: ant_link_args,
  link_depends: ant_link_depends,
  export_dynamic: host_machine.system() == 'windows'
)

if host_machine.system() == 'darwin' and get_option('codesign')
  codesign = find_program('codesign')
  custom_target(
    'ant_codesign',
    input: files('meson/ant.entitlements'),
    output: 'ant.codesign.stamp',
    command: [
      'sh', '-c',
      '"$1" --force --sign - --entitlements "$2" "$3" && touch "$4"',
      'ant-codesign',
      codesign,
      '@INPUT0@',
      ant_exe,
      '@OUTPUT@',
    ],
    depends: ant_exe,
    build_by_default: true,
  )
endif

runtime_binary = get_option('runtime_binary')
if not runtime_binary.disabled()
  runtime_sources = jit_supported ? [] : files('src/stub/jit.c')
  foreach source : source_groups['runtime']
    path = source.replace('\\', '/')
    if (wasm_supported or not path.startswith('src/wasm/')) and (jit_supported or not path.startswith('src/jit/'))
      runtime_sources += files(source)
    endif
  endforeach

  build_runtime_by_default = runtime_binary.enabled()

  runtime_c_args = []
  ant_runtime_link_args = link_args
  if host_machine.system() == 'windows'
    ant_runtime_link_args += ['-Wl,--stack,134217728']
  elif host_machine.system() == 'darwin'
    ant_runtime_link_args += ['-Wl,-stack_size,0x2000000']
  else
    ant_runtime_link_args += ['-Wl,-z,stack-size=134217728']
  endif
  if host_machine.system() != 'darwin'
    runtime_c_args += ['-ffunction-sections', '-fdata-sections']
    ant_runtime_link_args += ['-Wl,--gc-sections']
  endif

  libant_runtime = static_library(
    'ant-runtime-core',
    runtime_sources + [
      builtins_h,
      generic_step_h,
      messages_h,
      io_macros_h,
      silver_macros_h,
      theme_h,
      unicode_data_h,
      unicode_regexp_h,
    ],
    include_directories: [include],
    c_args: runtime_c_args,
    dependencies: ant_slim_deps,
    build_by_default: build_runtime_by_default,
  )

  ant_runtime_link_depends = []
  if host_machine.system() == 'darwin'
    ant_runtime_exports = custom_target('ant_runtime_exports',
      input: [libant_runtime, libuv_lib],
      output: 'ant-runtime.exports',
      command: [node, files('meson/exports.mjs'), llvm_nm, '@INPUT@'],
      capture: true,
    )
    ant_runtime_link_args += [
      '-Wl,-exported_symbols_list,' + ant_runtime_exports.full_path(),
      '-Wl,-dead_strip',
    ]
    ant_runtime_link_depends += [ant_runtime_exports]
  elif host_machine.system() == 'linux'
    ant_runtime_link_args += [
      '-Wl,--dynamic-list=' + meson.current_source_dir() / 'meson/ant.dynlist',
    ]
    ant_runtime_link_args += icf_link_args
    ant_runtime_link_depends += files('meson/ant.dynlist')
  endif

  ant_runtime_exe = executable(
    'ant-runtime',
    files('src/main_runtime.c') + [messages_h],
    dependencies: declare_dependency(
      link_with: libant_runtime,
      include_directories: [include],
      dependencies: ant_slim_deps + rust_link_deps
    ),
    link_args: ant_runtime_link_args,
    link_depends: ant_runtime_link_depends,
    export_dynamic: false,
    build_by_default: build_runtime_by_default,
  )

  if host_machine.system() == 'darwin' and get_option('codesign')
    custom_target(
      'ant_runtime_codesign',
      output: 'ant-runtime.codesign.stamp',
      command: [
        'sh', '-c',
        '"$1" -x "$2" && "$3" --force --sign - "$2" && touch "$4"',
        'ant-runtime-codesign',
        find_program('strip'),
        ant_runtime_exe,
        codesign,
        '@OUTPUT@',
      ],
      depends: ant_runtime_exe,
      build_by_default: build_runtime_by_default,
    )
  endif
endif

subdir('meson/tests')

if host_machine.system() == 'darwin'
  embed_archiver = find_program('llvm-libtool-darwin', required: false)
  embed_archiver_style = 'libtool'
elif cc.get_argument_syntax() == 'msvc'
  embed_archiver = find_program('llvm-lib', required: false)
  embed_archiver_style = 'lib'
else
  embed_archiver = find_program('llvm-ar', required: false)
  embed_archiver_style = 'mri'
endif

embed_nm = find_program(get_option('llvm_nm'), required: false)
embed_objcopy = find_program('llvm-objcopy', required: false)

if embed_archiver.found() and embed_nm.found()
  embed_target_args = ['--system', host_machine.system(), '--cpu', host_machine.cpu_family()]
  if embed_objcopy.found()
    embed_target_args += ['--objcopy', embed_objcopy.full_path()]
  endif
  if cpp.get_argument_syntax() != 'msvc'
    embed_target_args += ['--cxx-runtime', cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != '' ? 'c++' : 'stdc++']
  endif
  if host_machine.system() == 'darwin'
    embed_target_args += ['--deployment', deployment_flag.split('=')[1]]
  endif
  if not get_option('b_lto') and get_option('b_staticpic')
    embed_target_args += ['--shared']
    foreach arg : cpp.cmd_array()
      embed_target_args += ['--cxx=' + arg]
    endforeach
    if host_machine.system() == 'darwin'
      embed_target_args += ['--extra=' + deployment_flag]
    endif
  endif

  embed_dist = custom_target('embed_dist',
    output: 'libant',
    command: [
      node, files('meson/embed.mjs'), 'bundle',
      '--build-root', meson.project_build_root(),
      '--source-root', meson.project_source_root(),
      '--exe', ant_exe,
      '--lib', libant,
      '--nm', embed_nm,
      '--archiver', embed_archiver,
      '--archiver-style', embed_archiver_style,
      '--version', ant_version,
      '--out', '@OUTPUT@',
    ] + embed_target_args,
    build_always_stale: true,
    build_by_default: false,
  )

  if cpp.get_argument_syntax() != 'msvc'
    embed_prebuilt_args = []
    foreach arg : cpp.cmd_array()
      embed_prebuilt_args += ['--cxx=' + arg]
    endforeach
    if embed_objcopy.found()
      embed_prebuilt_args += ['--objcopy', embed_objcopy.full_path()]
    endif

    custom_target('embed_prebuilt',
      output: 'libant-prebuilt',
      command: [
        node, files('meson/embed.mjs'), 'prelink',
        '--build-root', meson.project_build_root(),
        '--dist', embed_dist,
        '--exe', ant_exe,
        '--nm', embed_nm,
        '--archiver', embed_archiver,
        '--archiver-style', embed_archiver_style,
        '--out', '@OUTPUT@',
      ] + embed_prebuilt_args,
      build_by_default: false,
    )
  endif

  embed_example_args = []
  foreach arg : cc.cmd_array()
    embed_example_args += ['--cc=' + arg]
  endforeach
  foreach arg : cpp.cmd_array()
    embed_example_args += ['--cxx=' + arg]
  endforeach
  if host_machine.system() == 'darwin'
    embed_example_args += ['--extra=' + deployment_flag]
  endif

  embed_example = custom_target('embed_example',
    input: files('examples/embed/embed.c'),
    output: 'embed-example',
    command: [
      node, files('meson/embed.mjs'), 'example',
      '--dist', embed_dist,
      '--source', '@INPUT@',
      '--out', '@OUTPUT@',
    ] + embed_example_args,
    build_by_default: false,
  )

  embed_targets = [embed_dist, embed_example]

  if not get_option('b_lto')
    embed_binding_tools = {
      'rust': find_program('cargo', required: false),
      'zig': find_program('zig', required: false),
      'cxx': find_program('cmake', required: false),
      'go': find_program('go', required: false),
      'swift': find_program('swift', required: false),
    }

    embed_scripted_tools = {
      'python': find_program('python3', required: false),
      'ruby': find_program('ruby', required: false),
      'lua': find_program('luajit', required: false),
      'java': find_program('javac', required: false),
      'dotnet': find_program('dotnet', required: false),
    }

    foreach lang, tool : embed_binding_tools
      if not tool.found()
        continue
      endif

      embed_binding_args = [
        node, files('meson/embed.mjs'), 'binding',
        '--lang', lang,
        '--dist', embed_dist,
        '--package', meson.project_source_root() / 'packages' / 'embedding' / lang,
        '--work', meson.project_build_root() / 'embed-' + lang,
        '--tool', tool.full_path(),
      ]

      if lang == 'cxx'
        embed_binding_args += ['--generator', 'Ninja', '--cxx', cpp.cmd_array()[0]]
      endif

      embed_targets += custom_target('embed_example_' + lang,
        output: 'embed-example-' + lang,
        command: embed_binding_args + ['--out', '@OUTPUT@'],
        build_always_stale: true,
        build_by_default: false,
      )

      run_target('embed-check-' + lang,
        command: embed_binding_args + ['--check'],
        depends: embed_dist,
      )
    endforeach

    if embed_target_args.contains('--shared')
      foreach lang, tool : embed_scripted_tools
        if not tool.found()
          continue
        endif

        run_target('embed-check-' + lang,
          command: [
            node, files('meson/embed.mjs'), 'binding', '--check',
            '--lang', lang,
            '--dist', embed_dist,
            '--package', meson.project_source_root() / 'packages' / 'embedding' / lang,
            '--work', meson.project_build_root() / 'embed-' + lang,
            '--tool', tool.full_path(),
          ],
          depends: embed_dist,
        )
      endforeach
    endif
  endif

  alias_target('embed', embed_targets)
endif
