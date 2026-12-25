#[cfg(feature = "intl")]
#[path = "intl/generate.rs"]
mod intl_data;

fn main() {
  #[cfg(feature = "intl")]
  intl_data::generate().expect("generate English ICU4X data");
  #[cfg(feature = "sandbox")]
  generate_header("src/sandbox/mod.rs", "cbindgen.toml", "ANT_SANDBOX_HEADER", "ant_sandbox_devices.h");
  #[cfg(any(feature = "silverfir", feature = "silverfir-interp"))]
  generate_header("src/wasm/mod.rs", "cbindgen-wasm.toml", "ANT_SILVERFIR_HEADER", "silverfir.h");
}

#[cfg(any(feature = "sandbox", feature = "silverfir", feature = "silverfir-interp"))]
fn generate_header(source: &str, config: &str, variable: &str, filename: &str) {
  let source = std::path::Path::new(source);
  let inputs = if source.ends_with("mod.rs") { source.parent().unwrap() } else { source };
  
  println!("cargo:rerun-if-changed={}", inputs.display());
  println!("cargo:rerun-if-changed={config}");
  println!("cargo:rerun-if-env-changed={variable}");
  
  let out = std::env::var_os(variable).map(std::path::PathBuf::from).unwrap_or_else(|| {
    std::path::PathBuf::from(std::env::var_os("OUT_DIR").expect("OUT_DIR is set by cargo")).join(filename)
  });
  
  let config = cbindgen::Config::from_file(config).expect("valid cbindgen configuration");
  
  cbindgen::Builder::new()
    .with_config(config)
    .with_src(source)
    .generate()
    .expect("generate Rust FFI header")
    .write_to_file(out);
}
