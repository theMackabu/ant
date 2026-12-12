use std::env;
use std::path::Path;

fn main() {
    println!("cargo:rerun-if-changed=lib/libant.json");
    let root = env::var("CARGO_MANIFEST_DIR").unwrap();
    if Path::new(&root).join("lib").join("libant.json").is_file() {
        println!("cargo:root={root}");
    }
}
