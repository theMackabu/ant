use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use serde_json::Value;

fn text<'a>(value: &'a Value, key: &str) -> &'a str {
    value.get(key).and_then(Value::as_str).unwrap_or("")
}

fn list<'a>(value: &'a Value, key: &str) -> Vec<&'a str> {
    value.get(key).and_then(Value::as_array).map(|items| items.iter().filter_map(Value::as_str).collect()).unwrap_or_default()
}

const REPOSITORY: &str = "https://github.com/theMackabu/ant.git";

fn env_path(name: &str) -> Option<PathBuf> {
    println!("cargo:rerun-if-env-changed={name}");
    env::var_os(name).filter(|value| !value.is_empty()).map(PathBuf::from)
}

fn run(command: &mut Command, purpose: &str) {
    let program = command.get_program().to_string_lossy().into_owned();
    let status = command
        .status()
        .unwrap_or_else(|error| panic!("could not run `{program}` to {purpose}: {error}; building Ant from source needs git, meson, ninja, cmake, pkg-config, Node.js 22 and LLVM Clang 22 or newer"));
    if !status.success() {
        panic!("`{program}` failed to {purpose} ({status}); see the output above");
    }
}

fn meson() -> Command {
    let mut command = Command::new("meson");
    for (name, _) in env::vars_os() {
        let name = name.to_string_lossy().into_owned();
        let injected = name.starts_with("CARGO") || name.starts_with("RUST") || name.starts_with("DEP_");
        if injected || matches!(name.as_str(), "TARGET" | "HOST" | "OUT_DIR" | "PROFILE" | "OPT_LEVEL" | "DEBUG" | "NUM_JOBS" | "MAKEFLAGS") {
            command.env_remove(name);
        }
    }
    command
}

fn pkg_config_prefix() -> Option<PathBuf> {
    println!("cargo:rerun-if-env-changed=PKG_CONFIG_PATH");
    let output = Command::new("pkg-config").args(["--variable=prefix", "libant"]).output().ok()?;
    if !output.status.success() {
        return None;
    }
    let prefix = String::from_utf8(output.stdout).ok()?;
    let prefix = prefix.trim();
    (!prefix.is_empty()).then(|| PathBuf::from(prefix))
}

fn release_tag(version: &str) -> Option<String> {
    let (core, hash) = version.split_once('+')?;
    let mut parts = core.split('.');
    let (major, minor, patch) = (parts.next()?, parts.next()?, parts.next()?);
    Some(format!("v{major}.{minor}.{hash}.{patch}"))
}

fn source_ref() -> String {
    if env::var_os("CARGO_FEATURE_CANARY").is_some() {
        return "master".to_string();
    }
    let version = env::var("CARGO_PKG_VERSION").unwrap_or_default();
    release_tag(&version).unwrap_or_else(|| {
        panic!(
            "version {version} does not name an Ant release: enable the `canary` feature to build \
             the master branch, set ANT_SOURCE_DIR to an Ant checkout, or set ANT_EMBED_DIR to a \
             built libant directory"
        )
    })
}

fn fetch(out: &Path) -> PathBuf {
    let reference = source_ref();
    let source = out.join(format!("ant-{reference}"));
    if source.join("meson.build").is_file() {
        return source;
    }

    let repository = env::var("ANT_SOURCE_REPO").ok().filter(|url| !url.is_empty()).unwrap_or_else(|| REPOSITORY.to_string());
    let staging = out.join("ant-fetch");
    let _ = fs::remove_dir_all(&staging);
    run(
        Command::new("git").args(["clone", "--depth", "1", "--branch", &reference, &repository]).arg(&staging),
        &format!("fetch Ant {reference}"),
    );
    fs::rename(&staging, &source).unwrap_or_else(|error| panic!("{}: {error}", source.display()));
    source
}

fn build(source: &Path, out: &Path, reuse: bool) -> PathBuf {
    let build = out.join("ant-build");
    let dist = build.join("libant");
    if reuse && dist.join("lib").join("libant.json").is_file() {
        return dist;
    }

    if !build.join("build.ninja").is_file() {
        let mut setup = meson();
        setup.arg("setup").arg(&build).arg(source).args(["--buildtype=release", "-Db_lto=false"]);
        for (name, compiler) in [("CC", "clang"), ("CXX", "clang++")] {
            if env::var_os(name).is_none() {
                setup.env(name, compiler);
            }
        }
        run(&mut setup, "configure Ant");
    }

    run(meson().arg("compile").arg("-C").arg(&build).arg("embed_dist"), "build libant");
    dist
}

fn locate() -> PathBuf {
    if let Some(dir) = env_path("ANT_EMBED_DIR") {
        return dir;
    }

    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    if let Some(source) = env_path("ANT_SOURCE_DIR") {
        let source = source.canonicalize().unwrap_or_else(|error| panic!("{}: {error}", source.display()));
        for watched in ["src", "include", "meson", "meson.build"] {
            println!("cargo:rerun-if-changed={}", source.join(watched).display());
        }
        return build(&source, &out, false);
    }

    let canary = env::var_os("CARGO_FEATURE_CANARY").is_some();
    if !canary {
        let target = env::var("TARGET").unwrap_or_default().replace('-', "_").to_uppercase();
        if let Some(prebuilt) = env_path(&format!("DEP_ANT_PREBUILT_{target}_ROOT")) {
            return prebuilt;
        }
    }

    if let Some(prefix) = pkg_config_prefix() {
        return prefix;
    }

    println!("cargo:rerun-if-env-changed=ANT_SOURCE_REPO");
    println!("cargo:rerun-if-env-changed=CC");
    println!("cargo:rerun-if-env-changed=CXX");
    build(&fetch(&out), &out, true)
}

fn archive_stem(archive: &Path) -> String {
    let stem = archive.file_stem().and_then(|stem| stem.to_str()).unwrap_or("ant");
    stem.strip_prefix("lib").unwrap_or(stem).to_string()
}

fn main() {
    println!("cargo:rerun-if-env-changed=DOCS_RS");
    if env::var_os("DOCS_RS").is_some() {
        return;
    }

    let dist = locate();
    let dist = dist.canonicalize().unwrap_or_else(|error| panic!("{}: {error}", dist.display()));
    let manifest_path = dist.join("lib").join("libant.json");
    let source = fs::read_to_string(&manifest_path).unwrap_or_else(|error| panic!("{}: {error}", manifest_path.display()));
    let manifest: Value = serde_json::from_str(&source).unwrap_or_else(|error| panic!("{}: {error}", manifest_path.display()));

    let archive = dist.join(text(&manifest, "archive"));
    if !archive.is_file() {
        panic!("{} is missing", archive.display());
    }

    println!("cargo:rerun-if-changed={}", manifest_path.display());
    println!("cargo:rerun-if-changed={}", archive.display());

    println!("cargo:rustc-link-search=native={}", archive.parent().unwrap().display());
    println!("cargo:rustc-link-lib=static={}", archive_stem(&archive));

    let link = manifest.get("link").unwrap_or(&Value::Null);
    for dir in list(link, "search") {
        println!("cargo:rustc-link-search=native={dir}");
    }
    for lib in list(link, "libs") {
        println!("cargo:rustc-link-lib={lib}");
    }
    for framework in list(link, "frameworks") {
        println!("cargo:rustc-link-lib=framework={framework}");
    }
    for arg in list(link, "args") {
        println!("cargo:rustc-link-arg={arg}");
    }

    let runtime = text(&manifest, "cxx_runtime");
    if !runtime.is_empty() {
        println!("cargo:rustc-link-lib={runtime}");
    }

    println!("cargo:root={}", dist.display());
    println!("cargo:include={}", dist.join(text(&manifest, "include")).display());
    println!("cargo:version={}", text(&manifest, "version"));
}
