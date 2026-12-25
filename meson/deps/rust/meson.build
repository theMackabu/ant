rust_link_deps = []
rust_sandbox_header = []
rust_sandbox_include = []

temporal_opt = get_option('temporal')
encoding_rs_opt = get_option('encoding_rs')
intl_opt = get_option('intl')

rust_want_temporal = temporal_opt.allowed()
rust_want_encoding = encoding_rs_opt.allowed()
rust_want_intl = intl_opt.allowed()

rust_want_sandbox = sandbox_supported and (darwin_hvf_supported or host_machine.system() == 'linux')
rust_want_sandbox_wire = sandbox_supported

rust_want_silverfir = wasm_supported
if is_wasi or rust_want_silverfir or rust_want_temporal or rust_want_encoding or rust_want_intl or rust_want_sandbox or rust_want_sandbox_wire
  temporal_capi_project = subproject(
    'temporal_capi',
    required: rust_want_silverfir or temporal_opt.enabled() or encoding_rs_opt.enabled() or intl_opt.enabled() or rust_want_sandbox,
  )
  if temporal_capi_project.found()
    temporal_capi_source = temporal_capi_project.get_variable('temporal_capi_source_dir')
    temporal_capi_inputs = temporal_capi_project.get_variable('temporal_capi_build_inputs')
    rust_cpu = host_machine.cpu_family()
    rust_cc_syntax = cc.get_argument_syntax()

    if host_machine.system() == 'wasi'
      rust_target = 'wasm32-unknown-unknown'
    elif rust_cpu != 'aarch64' and rust_cpu != 'x86_64'
      error('Rust does not support CPU family ' + rust_cpu)
    elif host_machine.system() == 'darwin'
      rust_target = rust_cpu + '-apple-darwin'
    elif host_machine.system() == 'windows'
      if rust_cc_syntax == 'msvc'
        rust_target = rust_cpu + '-pc-windows-msvc'
      elif rust_cc_syntax == 'gcc'
        rust_windows_abi = rust_cpu == 'aarch64' ? 'gnullvm' : 'gnu'
        rust_target = rust_cpu + '-pc-windows-' + rust_windows_abi
      else
        error('Rust cannot determine the Windows ABI from compiler argument syntax ' + rust_cc_syntax)
      endif
    elif host_machine.system() == 'linux'
      rust_glibc = cc.get_define(
        '__GLIBC__',
        prefix: '#include <features.h>',
      )
      if rust_glibc != ''
        rust_target = rust_cpu + '-unknown-linux-gnu'
      else
        rust_target = rust_cpu + '-unknown-linux-musl'
      endif
    else
      error('Rust does not support ' + host_machine.system())
    endif

    rust_build_cpu = build_machine.cpu_family()
    rust_build_cc = meson.get_compiler('c', native: true)
    rust_build_cc_syntax = rust_build_cc.get_argument_syntax()

    if rust_build_cpu != 'aarch64' and rust_build_cpu != 'x86_64'
      error('Rust bootstrap does not support CPU family ' + rust_build_cpu)
    endif

    if build_machine.system() == 'darwin'
      rust_rustup_host = rust_build_cpu + '-apple-darwin'
    elif build_machine.system() == 'windows'
      if rust_build_cc_syntax == 'msvc'
        rust_rustup_host = rust_build_cpu + '-pc-windows-msvc'
      elif rust_build_cc_syntax == 'gcc'
        rust_rustup_abi = rust_build_cpu == 'aarch64' ? 'msvc' : 'gnu'
        rust_rustup_host = rust_build_cpu + '-pc-windows-' + rust_rustup_abi
      else
        error('Rust cannot determine the bootstrap Windows ABI from compiler argument syntax ' + rust_build_cc_syntax)
      endif
    elif build_machine.system() == 'linux'
      rust_build_glibc = rust_build_cc.get_define(
        '__GLIBC__',
        prefix: '#include <features.h>',
      )
      if rust_build_glibc != ''
        rust_rustup_host = rust_build_cpu + '-unknown-linux-gnu'
      else
        rust_rustup_host = rust_build_cpu + '-unknown-linux-musl'
      endif
    else
      error('Rust bootstrap does not support ' + build_machine.system())
    endif

    rust_lib_name = rust_target.endswith('-windows-msvc') ? 'ant_rust.lib' : 'libant_rust.a'
    temporal_include = temporal_capi_source / 'bindings/c'
    silverfir_project = subproject('silverfir')
    rust_features = []
    silverfir_inputs = []
    if rust_want_silverfir
      silverfir_inputs = silverfir_project.get_variable('silverfir_inputs')
      if jit_supported
        rust_features += 'silverfir'
      elif silverfir_project.get_variable('silverfir_interpreter', false)
        rust_features += 'silverfir-interp'
      else
        error('jit=disabled needs a Silverfir-nano that builds without its JIT; update vendor/silverfir.wrap or set wasm=disabled')
      endif
    endif
    if rust_want_temporal
      rust_features += ['windows', 'wasi'].contains(host_machine.system()) ? 'tzdb-embedded' : 'fs-tzdb'
    endif
    if rust_want_encoding
      rust_features += 'encoding'
    endif
    if rust_want_intl
      rust_features += 'intl'
    endif
    if rust_want_sandbox
      rust_features += 'sandbox'
    elif rust_want_sandbox_wire
      rust_features += 'sandbox-wire'
    endif

    message(
      'Rust target: ' + rust_target + ' (compiler: ' + cc.get_id() +
      '/' + rust_cc_syntax +
      ', bootstrap host: ' + rust_rustup_host +
      ', features: ' + ','.join(rust_features) + ')'
    )

    rust_sources = []
    foreach f : source_groups['rust']
      rust_sources += files(src_root / f)
    endforeach

    if is_wasi
      rust_sources += files(
        src_root / 'packages/wasm/src/bindings.rs',
        src_root / 'packages/wasm/src/values.rs',
        src_root / 'packages/embedding/rust/ant-sys/src/lib.rs',
      )
    endif

    rust_outputs = [rust_lib_name]
    rust_header_args = []
    if rust_want_silverfir
      silverfir_header_index = rust_outputs.length()
      rust_outputs += 'silverfir.h'
      rust_header_args += ['--silverfir-header-out', '@OUTPUT@0@@'.format(silverfir_header_index)]
    endif
    if rust_want_sandbox
      sandbox_header_index = rust_outputs.length()
      rust_outputs += 'ant_sandbox_devices.h'
      rust_header_args += ['--sandbox-header-out', '@OUTPUT@0@@'.format(sandbox_header_index)]
    endif

    rust_lib = custom_target('rust_staticlib',
      input: rust_sources + temporal_capi_inputs + silverfir_inputs,
      output: rust_outputs,
      depfile: 'rust_staticlib.d',
      build_by_default: true,
      command: [
        node, files(src_root / 'meson/rust.mjs'),
        '--crate', src_root / 'src/rust',
        '--temporal-capi', temporal_capi_source,
        '--silverfir', silverfir_project.get_variable('silverfir_source_dir'),
        '--cache', src_root / '.cache/rust',
        '--rustup-host', rust_rustup_host,
        '--target', rust_target,
        '--out', '@OUTPUT0@',
        '--depfile', '@DEPFILE@',
        '--features', ','.join(rust_features),
      ] + rust_header_args,
    )

    if rust_want_temporal
      temporal_args = ['-DANT_HAVE_TEMPORAL=1', '-I' + temporal_include]
      if ['windows', 'wasi'].contains(host_machine.system())
        temporal_args += '-DANT_TEMPORAL_EMBEDDED_TZDB=1'
      endif
      ant_deps += [declare_dependency(compile_args: temporal_args)]
    endif
    if rust_want_encoding
      ant_deps += [declare_dependency(compile_args: ['-DANT_HAVE_ENCODING_RS=1'])]
    endif
    if rust_want_intl
      ant_deps += [declare_dependency(compile_args: ['-DANT_HAVE_INTL=1'])]
    endif
    rust_link_deps += [declare_dependency(link_with: rust_lib[0])]
    if rust_want_silverfir
      silverfir_headers = declare_dependency(
        sources: rust_lib[silverfir_header_index],
        include_directories: include_directories('.'),
        compile_args: ['-DANT_HAVE_WASM=1'],
      )
      ant_deps += [silverfir_headers]
      ant_slim_deps += [silverfir_headers]
    endif
    if rust_want_sandbox
      rust_sandbox_header = [rust_lib[sandbox_header_index]]
      rust_sandbox_include = [include_directories('.')]
    endif
  endif
endif
