{ pkgs }: {
  clang = pkgs.llvmPackages_23.clang-unwrapped.out;
  compilerRt = pkgs.llvmPackages_23.compiler-rt;
  llvm = pkgs.llvmPackages_23.llvm;
  bintools =
    if pkgs.stdenv.hostPlatform.isDarwin
    then pkgs.darwin.binutils-unwrapped
    else pkgs.llvmPackages_23.bintools;
  inherit (pkgs.llvmPackages_23) stdenv;
}
