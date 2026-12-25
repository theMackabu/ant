{ lib
, llvmPackages_23
, stdenv
, ccache
, meson
, ninja
, cmake
, pkg-config
, python3
, nodejs_22
, git
, curl
, importNpmLock
, overrideCC
, rustPlatform
, rustToolchain
, runCommand
, writeText
, fetchurl
, linkFarm
, darwin ? null
, libiconv
, sqlite
, callPackage
, gitRev ? "unknown"
, enablePgo ? false
, enableNativeTuning ? false
}:

let
  antBaseStdenv =
    if stdenv.hostPlatform.isLinux then
      overrideCC llvmPackages_23.stdenv (
        llvmPackages_23.stdenv.cc.override { bintools = llvmPackages_23.bintools; }
      )
    else stdenv;

  ccacheConfig = ''
    export CCACHE_COMPRESS=1
    export CCACHE_MAXSIZE=2G
    export CCACHE_SLOPPINESS=random_seed,time_macros
    if [ -d /tmp/ant-nix-ccache ] && [ -w /tmp/ant-nix-ccache ]; then
      export CCACHE_DIR=/tmp/ant-nix-ccache
    else
      export CCACHE_DIR="$TMPDIR/ccache"
    fi
  '';

  # ccache's test suite pulls in elfutils, which is unavailable on Darwin.
  antCcache = if stdenv.hostPlatform.isDarwin
    then ccache.overrideAttrs { doCheck = false; }
    else ccache;
  ccacheLinks = (antCcache.links {
    unwrappedCC = antBaseStdenv.cc.cc;
    extraConfig = ccacheConfig;
  }).overrideAttrs (prev: {
    passthru = (prev.passthru or { }) // {
      langC = antBaseStdenv.cc.cc.langC or true;
      langCC = antBaseStdenv.cc.cc.langCC or true;
    };
  });

  antStdenv = overrideCC antBaseStdenv (antBaseStdenv.cc.override { cc = ccacheLinks; });

  antVersion = import ./version.nix { inherit lib gitRev; };
  antVendor = callPackage ./vendor.nix {};
  cargoRoot = "src/rust";
  rustCargoDeps = rustPlatform.fetchCargoVendor {
    src = ../..;
    inherit cargoRoot;
    name = "ant-rust-cargo-deps";
    hash = "sha256-cGoCunAaB55EFCYDaO/2dVjQ++vsNLG6P+vUIZXB77Q=";
  };
  intlSources = linkFarm "ant-intl-sources" (lib.mapAttrsToList (name: source: {
    inherit name;
    path = fetchurl { inherit (source) url sha256; };
  }) (lib.importJSON ../../src/rust/intl/sources.json));
  rustStdCargoDeps = rustPlatform.fetchCargoVendor {
    src = rustToolchain;
    cargoRoot = "lib/rustlib/src/rust/library";
    name = "ant-rust-std-cargo-deps";
    hash = "sha256-G/AXZlvLkd6kxny8uEg/CVVtP2fYXpfrJeVQ46Ad+zk=";
  };
  rustBuildCargoDeps = runCommand "ant-rust-build-cargo-deps" {} ''
    mkdir -p "$out"
    cp -R ${rustStdCargoDeps}/. "$out/"
    chmod -R u+w "$out"
    cp -R ${rustCargoDeps}/. "$out/"
  '';

  mesonNativeFile = writeText "ant-meson-native.ini" ''
    [binaries]
    c = '${antStdenv.cc}/bin/clang'
    cpp = '${antStdenv.cc}/bin/clang++'
  '';
  cargoEnvTarget = stdenv.hostPlatform.rust.cargoEnvVarTarget;

  toolsNodeModules = importNpmLock.buildNodeModules {
    package = lib.importJSON ../../src/tools/package.json;
    packageLock = lib.importJSON ../../src/tools/package-lock.json;
    nodejs = nodejs_22;
  };

  extraOptFlags = [
    "-Qunused-arguments"
    "-fvisibility=hidden"
    "-fvisibility-inlines-hidden"
    "-fno-math-errno"
    "-fno-trapping-math"
    "-fno-stack-protector"
    "-mllvm" "-enable-machine-outliner=never"
  ];
  optArgs = lib.concatStringsSep " " extraOptFlags;

  pgoFileName = "ant-${stdenv.hostPlatform.parsed.kernel.name}-${stdenv.hostPlatform.parsed.cpu.name}.profdata";
  pgoProfile = ../../meson/pgo/profiles + "/${pgoFileName}";
  pgoProfileExists = builtins.pathExists pgoProfile;
  pgoFlags =
    if enablePgo then
      if pgoProfileExists then [ "-Dpgo=enabled" ]
      else throw "enablePgo requested but missing PGO profile: meson/pgo/profiles/${pgoFileName}"
    else [ "-Dpgo=disabled" ];
in

antStdenv.mkDerivation (finalAttrs: {
  pname = "ant";
  src = ../..;
  version = antVersion;

  nativeBuildInputs = [
    meson
    ninja
    cmake
    pkg-config
    python3
    nodejs_22
    git
    curl
    rustPlatform.cargoSetupHook
  ] ++ lib.optionals stdenv.hostPlatform.isDarwin [
    darwin.sigtool
    llvmPackages_23.llvm
  ];

  buildInputs = lib.optionals stdenv.hostPlatform.isDarwin [ libiconv ];
  cargoDeps = rustBuildCargoDeps;
  passthru = { inherit rustCargoDeps rustStdCargoDeps; };

  inherit cargoRoot;

  postUnpack = ''
    chmod -R u+w "$sourceRoot/vendor"
    cp -rT --no-preserve=mode ${antVendor} "$sourceRoot/vendor"
    chmod -R u+w "$sourceRoot/vendor"
  '';

  mesonFlags = [
    "--native-file=${mesonNativeFile}"
    "-Dbuild_git_hash=${gitRev}"
    "-Db_lto_mode=default"
  ] ++ lib.optionals stdenv.hostPlatform.isDarwin [
    "-Dllvm_nm=${lib.getExe' llvmPackages_23.llvm "llvm-nm"}"
  ] ++ lib.optionals enableNativeTuning [
    "-Dnative_tuning=enabled"
  ] ++ pgoFlags;

  env = {
    ANT_INTL_SOURCE_DIR = intlSources;
    ANT_RUST_CARGO = lib.getExe' rustToolchain "cargo";
    RUSTC = lib.getExe' rustToolchain "rustc";
    "CARGO_TARGET_${cargoEnvTarget}_LINKER" = "${antStdenv.cc}/bin/clang";
    "CC_${cargoEnvTarget}" = "${antStdenv.cc}/bin/clang";
    "CXX_${cargoEnvTarget}" = "${antStdenv.cc}/bin/clang++";
    HOST_CC = "${antStdenv.cc}/bin/clang";
    HOST_CXX = "${antStdenv.cc}/bin/clang++";
    NIX_CFLAGS_COMPILE = optArgs;
  };

  preConfigure = ''
    ln -sfn ${toolsNodeModules}/node_modules src/tools/node_modules
  '' + lib.optionalString stdenv.hostPlatform.isDarwin ''
    # Darwin's default ar and ld use an older LLVM to read LTO bitcode.
    export AR="${llvmPackages_23.llvm}/bin/llvm-ar"
    export LDFLAGS="''${LDFLAGS:-} -Wl,-lto_library,${llvmPackages_23.llvm.lib}/lib/libLTO.dylib"
  '' + lib.optionalString enablePgo ''
    echo "==> PGO profile available: meson/pgo/profiles/${pgoFileName}"
  '';

  installPhase = ''
    runHook preInstall
    install -Dm755 ant "$out/bin/ant"
    ln -s ant "$out/bin/antx"
    runHook postInstall
  '';

  postFixup = lib.optionalString stdenv.hostPlatform.isLinux ''
    patchelf --add-rpath "${lib.getLib sqlite}/lib" "$out/bin/ant"
  '' + lib.optionalString stdenv.hostPlatform.isDarwin ''
    strip -S -x "$out/bin/ant"
    codesign --force --sign - --entitlements ${../../meson/ant.entitlements} "$out/bin/ant"
  '';

  doCheck = false;

  meta = {
    description = "Ant JavaScript runtime";
    homepage = "https://github.com/themackabu/ant";
    license = lib.licenses.mit;
    platforms = lib.platforms.unix;
    mainProgram = "ant";
  };
} // lib.optionalAttrs enableNativeTuning {
  NIX_ENFORCE_NO_NATIVE = false;
})
