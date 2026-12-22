use std::ffi::CStr;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::{SystemTime, UNIX_EPOCH};

use core::ffi::{c_char, c_int};

const MIN_MODULE_BYTES: usize = 256 * 1024;
const MAX_ENTRIES: usize = 128;
const EXTENSION: &str = "sfc";

extern "C" {
  fn ant_xdg_cache_path(out: *mut c_char, out_size: usize, suffix: *const c_char) -> c_int;
  fn wasm_cache_digest(data: *const u8, len: usize) -> u64;
}

fn digest(bytes: &[u8]) -> u64 {
  unsafe { wasm_cache_digest(bytes.as_ptr(), bytes.len()) }
}

fn build_stamp() -> Option<u64> {
  static STAMP: OnceLock<Option<u64>> = OnceLock::new();
  *STAMP.get_or_init(|| {
    let meta = fs::metadata(std::env::current_exe().ok()?).ok()?;
    let modified = meta.modified().ok()?.duration_since(UNIX_EPOCH).ok()?;
    let mut identity = [0u8; 20];
    identity[..8].copy_from_slice(&meta.len().to_le_bytes());
    identity[8..16].copy_from_slice(&modified.as_secs().to_le_bytes());
    identity[16..].copy_from_slice(&modified.subsec_nanos().to_le_bytes());
    Some(digest(&identity).max(1))
  })
}

fn directory() -> Option<PathBuf> {
  let mut out = [0 as c_char; 4096];
  if unsafe { ant_xdg_cache_path(out.as_mut_ptr(), out.len(), c"wasm".as_ptr()) } != 0 {
    return None;
  }
  let path = unsafe { CStr::from_ptr(out.as_ptr()) }.to_str().ok()?;
  Some(PathBuf::from(path))
}

fn enabled() -> bool {
  !matches!(std::env::var("ANT_WASM_CACHE").as_deref(), Ok("0" | "off" | "false"))
}

pub(super) struct Slot {
  path: PathBuf,
  pub(super) stamp: u64,
}

impl Slot {
  pub(super) fn find(module: &[u8]) -> Option<Self> {
    if module.len() < MIN_MODULE_BYTES || !enabled() {
      return None;
    }
    let stamp = build_stamp()?;
    let name = format!("{:016x}-{:x}-{:016x}.{EXTENSION}", digest(module), module.len(), stamp);
    Some(Self { path: directory()?.join(name), stamp })
  }

  pub(super) fn read(&self) -> Option<Vec<u8>> {
    let image = fs::read(&self.path).ok()?;
    if let Ok(file) = fs::File::options().write(true).open(&self.path) {
      let _ = file.set_modified(SystemTime::now());
    }
    Some(image)
  }

  pub(super) fn write(&self, image: &[u8]) {
    let Some(dir) = self.path.parent() else {
      return;
    };
    if create_private_dir(dir).is_err() {
      return;
    }
    let staged = self.path.with_extension(format!("tmp{}", std::process::id()));
    if fs::write(&staged, image).and_then(|_| fs::rename(&staged, &self.path)).is_err() {
      let _ = fs::remove_file(&staged);
      return;
    }
    prune(dir);
  }
}

fn create_private_dir(dir: &Path) -> std::io::Result<()> {
  let mut builder = fs::DirBuilder::new();
  builder.recursive(true);
  #[cfg(unix)]
  {
    use std::os::unix::fs::DirBuilderExt;
    builder.mode(0o700);
  }
  builder.create(dir)
}

fn prune(dir: &Path) {
  let Ok(entries) = fs::read_dir(dir) else {
    return;
  };
  let mut images: Vec<(SystemTime, PathBuf)> = entries
    .flatten()
    .filter(|entry| entry.path().extension().is_some_and(|ext| ext == EXTENSION))
    .filter_map(|entry| Some((entry.metadata().ok()?.modified().ok()?, entry.path())))
    .collect();
  if images.len() <= MAX_ENTRIES {
    return;
  }
  images.sort();
  let excess = images.len() - MAX_ENTRIES;
  for (_, path) in images.into_iter().take(excess) {
    let _ = fs::remove_file(path);
  }
}
