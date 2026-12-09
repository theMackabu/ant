use std::collections::BTreeMap;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

enum Json {
    Null,
    Bool,
    Number,
    String(String),
    Array(Vec<Json>),
    Object(BTreeMap<String, Json>),
}

struct Parser<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl Parser<'_> {
    fn skip(&mut self) {
        while self.at < self.bytes.len() && self.bytes[self.at].is_ascii_whitespace() {
            self.at += 1;
        }
    }

    fn expect(&mut self, byte: u8) -> Option<()> {
        self.skip();
        if self.bytes.get(self.at) != Some(&byte) {
            return None;
        }
        self.at += 1;
        Some(())
    }

    fn literal(&mut self, text: &str, value: Json) -> Option<Json> {
        if !self.bytes[self.at..].starts_with(text.as_bytes()) {
            return None;
        }
        self.at += text.len();
        Some(value)
    }

    fn string(&mut self) -> Option<String> {
        self.expect(b'"')?;
        let mut out = Vec::new();
        loop {
            let byte = *self.bytes.get(self.at)?;
            self.at += 1;
            match byte {
                b'"' => return String::from_utf8(out).ok(),
                b'\\' => {
                    let escaped = *self.bytes.get(self.at)?;
                    self.at += 1;
                    match escaped {
                        b'n' => out.push(b'\n'),
                        b't' => out.push(b'\t'),
                        b'r' => out.push(b'\r'),
                        b'b' => out.push(8),
                        b'f' => out.push(12),
                        b'u' => {
                            let hex = std::str::from_utf8(self.bytes.get(self.at..self.at + 4)?).ok()?;
                            let unit = u32::from_str_radix(hex, 16).ok()?;
                            let mut buffer = [0u8; 4];
                            out.extend_from_slice(char::from_u32(unit)?.encode_utf8(&mut buffer).as_bytes());
                            self.at += 4;
                        }
                        other => out.push(other),
                    }
                }
                other => out.push(other),
            }
        }
    }

    fn value(&mut self) -> Option<Json> {
        self.skip();
        match *self.bytes.get(self.at)? {
            b'"' => self.string().map(Json::String),
            b'n' => self.literal("null", Json::Null),
            b't' => self.literal("true", Json::Bool),
            b'f' => self.literal("false", Json::Bool),
            b'[' => {
                self.at += 1;
                let mut items = Vec::new();
                self.skip();
                if self.bytes.get(self.at) == Some(&b']') {
                    self.at += 1;
                    return Some(Json::Array(items));
                }
                loop {
                    items.push(self.value()?);
                    self.skip();
                    match *self.bytes.get(self.at)? {
                        b',' => self.at += 1,
                        b']' => {
                            self.at += 1;
                            return Some(Json::Array(items));
                        }
                        _ => return None,
                    }
                }
            }
            b'{' => {
                self.at += 1;
                let mut fields = BTreeMap::new();
                self.skip();
                if self.bytes.get(self.at) == Some(&b'}') {
                    self.at += 1;
                    return Some(Json::Object(fields));
                }
                loop {
                    let key = self.string()?;
                    self.expect(b':')?;
                    fields.insert(key, self.value()?);
                    self.skip();
                    match *self.bytes.get(self.at)? {
                        b',' => self.at += 1,
                        b'}' => {
                            self.at += 1;
                            return Some(Json::Object(fields));
                        }
                        _ => return None,
                    }
                }
            }
            _ => {
                let start = self.at;
                while self.at < self.bytes.len() && matches!(self.bytes[self.at], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
                    self.at += 1;
                }
                (self.at > start).then_some(Json::Number)
            }
        }
    }
}

impl Json {
    fn get(&self, key: &str) -> Option<&Json> {
        match self {
            Json::Object(fields) => fields.get(key),
            _ => None,
        }
    }

    fn text(&self, key: &str) -> &str {
        match self.get(key) {
            Some(Json::String(text)) => text,
            _ => "",
        }
    }

    fn list(&self, key: &str) -> Vec<&str> {
        match self.get(key) {
            Some(Json::Array(items)) => items
                .iter()
                .filter_map(|item| match item {
                    Json::String(text) => Some(text.as_str()),
                    _ => None,
                })
                .collect(),
            _ => Vec::new(),
        }
    }
}

fn pkg_config_prefix() -> Option<PathBuf> {
    let output = Command::new("pkg-config").args(["--variable=prefix", "libant"]).output().ok()?;
    if !output.status.success() {
        return None;
    }
    let prefix = String::from_utf8(output.stdout).ok()?;
    let prefix = prefix.trim();
    (!prefix.is_empty()).then(|| PathBuf::from(prefix))
}

fn locate() -> PathBuf {
    if let Some(dir) = env::var_os("ANT_EMBED_DIR").filter(|dir| !dir.is_empty()) {
        return PathBuf::from(dir);
    }
    pkg_config_prefix().unwrap_or_else(|| {
        panic!(
            "libant was not found: set ANT_EMBED_DIR to the directory produced by \
             `meson compile -C build-embed embed` (for example <ant>/build-embed/libant), \
             or make libant.pc visible to pkg-config"
        )
    })
}

fn archive_stem(archive: &Path) -> String {
    let stem = archive.file_stem().and_then(|stem| stem.to_str()).unwrap_or("ant");
    stem.strip_prefix("lib").unwrap_or(stem).to_string()
}

fn main() {
    println!("cargo:rerun-if-env-changed=ANT_EMBED_DIR");
    println!("cargo:rerun-if-env-changed=PKG_CONFIG_PATH");

    let dist = locate();
    let dist = dist.canonicalize().unwrap_or_else(|error| panic!("{}: {error}", dist.display()));
    let manifest_path = dist.join("lib").join("libant.json");
    let text = fs::read_to_string(&manifest_path).unwrap_or_else(|error| panic!("{}: {error}", manifest_path.display()));
    let manifest = Parser { bytes: text.as_bytes(), at: 0 }
        .value()
        .unwrap_or_else(|| panic!("{} is not valid JSON", manifest_path.display()));

    let archive = dist.join(manifest.text("archive"));
    if !archive.is_file() {
        panic!("{} is missing", archive.display());
    }

    println!("cargo:rerun-if-changed={}", manifest_path.display());
    println!("cargo:rerun-if-changed={}", archive.display());

    println!("cargo:rustc-link-search=native={}", archive.parent().unwrap().display());
    println!("cargo:rustc-link-lib=static={}", archive_stem(&archive));

    let empty = Json::Null;
    let link = manifest.get("link").unwrap_or(&empty);
    for dir in link.list("search") {
        println!("cargo:rustc-link-search=native={dir}");
    }
    for lib in link.list("libs") {
        println!("cargo:rustc-link-lib={lib}");
    }
    for framework in link.list("frameworks") {
        println!("cargo:rustc-link-lib=framework={framework}");
    }
    for arg in link.list("args") {
        println!("cargo:rustc-link-arg={arg}");
    }

    let runtime = manifest.text("cxx_runtime");
    if !runtime.is_empty() {
        println!("cargo:rustc-link-lib={runtime}");
    }

    println!("cargo:root={}", dist.display());
    println!("cargo:include={}", dist.join(manifest.text("include")).display());
    println!("cargo:version={}", manifest.text("version"));
}
