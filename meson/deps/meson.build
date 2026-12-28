cc = meson.get_compiler('c')
cmake = import('cmake')

ssl_mode = get_option('ssl')

if ssl_mode == 'system'
  ssl_dep = dependency('libssl', version: '>=3.0')
  crypto_dep = dependency('libcrypto', version: '>=3.0')
  tls_backend = 'openssl'
else
  boringssl_opts = cmake.subproject_options()
  boringssl_opts.add_cmake_defines({
    'BUILD_SHARED_LIBS': 'OFF',
    'BUILD_TESTING': 'OFF',
    'INSTALL_ENABLED': '0',
  })

  if host_machine.system() == 'darwin'
    deployment_flag = '-mmacosx-version-min=15.0'
    boringssl_opts.add_cmake_defines({
      'CMAKE_EXE_LINKER_FLAGS': deployment_flag,
      'CMAKE_SHARED_LINKER_FLAGS': deployment_flag,
      'CMAKE_MODULE_LINKER_FLAGS': deployment_flag,
    })
  endif

  boringssl_warning_flag = cc.get_argument_syntax() == 'msvc' ? '/W0' : '-w'
  boringssl_opts.append_compile_args('c', boringssl_warning_flag)
  boringssl_opts.append_compile_args('cpp', boringssl_warning_flag)

  boringssl_opts.append_compile_args('c', '-g0')
  boringssl_opts.append_compile_args('cpp', '-g0')

  # drop precomputed EC tables (P-256, Ed25519 base point); saves ~225 KB.
  # P-256 ops get ~2x slower but only run during TLS handshakes (~90us/connect).
  boringssl_opts.append_compile_args('c', '-DOPENSSL_SMALL')
  boringssl_opts.append_compile_args('cpp', '-DOPENSSL_SMALL')

  if host_machine.system() == 'linux'
    boringssl_opts.append_compile_args('cpp', ['-fno-exceptions', '-fno-omit-frame-pointer'] + no_unwind_tables)
  endif

  if host_machine.system() == 'windows'
    boringssl_opts.append_compile_args('c', '-DOPENSSL_WINDOWS')
    boringssl_opts.append_compile_args('cpp', '-DOPENSSL_WINDOWS')
  endif

  boringssl_opts.set_override_option('warning_level', '0')
  boringssl_sub = cmake.subproject('boringssl', options: boringssl_opts)

  ssl_dep = boringssl_sub.dependency('ssl')
  crypto_dep = boringssl_sub.dependency('crypto')
  tls_backend = 'boringssl'
endif

meson.override_dependency('ssl', ssl_dep)
meson.override_dependency('crypto', crypto_dep)

if host_machine.system() == 'windows'
  secur32_dep = cc.find_library('secur32', required: true)
  ntdll_dep = cc.find_library('ntdll', required: true)
  crypt32_dep = cc.find_library('crypt32', required: true)
  advapi32_dep = cc.find_library('advapi32', required: true)
  userenv_dep = cc.find_library('userenv', required: true)
  ws2_32_dep = cc.find_library('ws2_32', required: true)
  iphlpapi_dep = cc.find_library('iphlpapi', required: true)
  pathcch_dep = cc.find_library('pathcch', required: true)
  dbghelp_dep = cc.find_library('dbghelp', required: true)
  ole32_dep = cc.find_library('ole32', required: true)
  oleaut32_dep = cc.find_library('oleaut32', required: true)
  taskschd_dep = cc.find_library('taskschd', required: true)
  win_deps = [
    secur32_dep, ntdll_dep, crypt32_dep,
    advapi32_dep, userenv_dep, ws2_32_dep,
    iphlpapi_dep, pathcch_dep, dbghelp_dep,
    ole32_dep, oleaut32_dep, taskschd_dep
  ]
else
  win_deps = []
endif

llhttp = subproject('llhttp').get_variable('llhttp_dep')
libuv_sub = subproject('libuv', default_options: ['b_ndebug=true'])
libuv_dep = libuv_sub.get_variable('libuv_dep')
libuv_lib = libuv_sub.get_variable('libuv')

zlib_ng_sub = subproject('zlib-ng', default_options: [
  'b_lto=false',
  'warning_level=0',
  'zlib-compat=true'
])
zlib_dep = zlib_ng_sub.get_variable('zlib_ng_dep')

brotli_sub = subproject('google-brotli', default_options: [
  'default_library=static',
  'b_lto=false',
  'warning_level=0',
  'optimization=s',
])

brotli_common_dep = brotli_sub.get_variable('brotli_common_dep')
brotli_dec_dep = brotli_sub.get_variable('brotli_decoder_dep')
brotli_enc_dep = brotli_sub.get_variable('brotli_encoder_dep')
cmake_prefix = get_option('deps_prefix_cmake')

tlsuv_sub = subproject('tlsuv', default_options: [
  'tls_backend=' + tls_backend,
  'deps_prefix_cmake=' + cmake_prefix,
  'warning_level=0',
  'optimization=s',
])
tlsuv_dep = tlsuv_sub.get_variable('tlsuv_dep')

base64_dep = declare_dependency(
  dependencies: subproject('aklomp-base64').get_variable('base64_dep'),
  compile_args: ['-DBASE64_STATIC_DEFINE'],
)

if jit_supported
  jit_dep = declare_dependency(
    dependencies: subproject('mir').get_variable('mir_dep'),
    compile_args: ['-DANT_HAVE_JIT=1'],
  )
else
  jit_dep = declare_dependency()
endif
uthash_dep = subproject('uthash').get_variable('uthash_dep')
uuidv7_dep = subproject('uuidv7').get_variable('uuidv7_dep')
argtable3_dep = subproject('argtable3', default_options: ['optimization=s']).get_variable('argtable3_dep')
crprintf_dep = subproject('crprintf').get_variable('crprintf_dep')
ada_dep = subproject('ada').get_variable('ada_dep')
double_conversion_dep = subproject('double-conversion', default_options: ['b_ndebug=true']).get_variable('double_conversion_dep')
dragonbox_dep = subproject('dragonbox').get_variable('dragonbox_dep')
yyjson_dep = subproject('yyjson', default_options: ['non-standard-json=disabled',]).get_variable('yyjson_dep')

ucd_derived_core_properties = subproject('ucd').get_variable('derived_core_properties')
ucd_root = subproject('ucd').get_variable('root')
utf8proc_base_dep = subproject('utf8proc', default_options: ['tests=disabled',]).get_variable('utf8proc_dep')
utf8proc_srcdir = src_root / 'vendor' / ('utf8proc-' + utf8proc_base_dep.version())

utf8proc_dep = declare_dependency(
  dependencies: [utf8proc_base_dep],
  compile_args: get_option('default_library') == 'static' ? ['-DUTF8PROC_STATIC'] : [],
)

libffi_dep = subproject('libffi', default_options: [
  'warning_level=0',
  'tests=false'
]).get_variable('ffi_dep')

cares_dep = subproject('c-ares', default_options: [
  'default_library=static',
  'optimization=s',
  'b_ndebug=true',
  'warning_level=0',
]).get_variable('cares_dep')

pcre2_dep = subproject('pcre2', default_options: [
  'optimization=3',
  'warning_level=0',
  'grep=false',
  'test=false'
] + (jit_supported ? [] : ['jit=disabled'])).get_variable('libpcre2_8')

skim_sub = subproject('skim', default_options: [
  'optimization=2',
  'default_library=static',
])
skim_dep = skim_sub.get_variable('skim_dep')

allocator_deps = []
if get_option('allocator') == 'mimalloc'
  mimalloc_dep = subproject('mimalloc', default_options: [
    'warning_level=0',
    'default_library=static',
  ]).get_variable('mimalloc_dep')
  allocator_deps = [mimalloc_dep]
  add_project_arguments('-DANT_ALLOCATOR_MIMALLOC', language: 'c')
endif

ant_core_deps = [
  libffi_dep, crprintf_dep, argtable3_dep,
  llhttp, pcre2_dep, libuv_dep, base64_dep,
  yyjson_dep, uuidv7_dep, tlsuv_dep, cares_dep,
]

ant_format_deps = [
  ada_dep, utf8proc_dep,
  zlib_dep, brotli_common_dep, brotli_dec_dep, brotli_enc_dep,
]

ant_runtime_deps = [
  ssl_dep, crypto_dep, uthash_dep,
  double_conversion_dep, dragonbox_dep, skim_dep,
]

ant_deps = allocator_deps + ant_core_deps + ant_format_deps + ant_runtime_deps + win_deps + jit_dep

sqlite_mode = get_option('sqlite')
if sqlite_mode == 'auto'
  static_unix = get_option('static_link') and host_machine.system() != 'windows'
  sqlite_mode = static_unix ? 'bundled' : 'system'
endif

if sqlite_mode != 'disabled'
  sqlite3_sub = subproject('sqlite3')
  if sqlite_mode == 'bundled'
    ant_deps += [sqlite3_sub.get_variable('sqlite3_dep'), declare_dependency(compile_args: ['-DANT_HAVE_SQLITE=1'])]
  else
    ant_deps += [
      sqlite3_sub.get_variable('sqlite3_headers_dep'),
      declare_dependency(compile_args: ['-DANT_HAVE_SQLITE=1', '-DANT_SQLITE_SYSTEM=1']),
    ]
  endif
endif

ant_slim_deps = ant_deps
