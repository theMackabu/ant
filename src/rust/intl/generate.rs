use icu::{calendar, casemap, collator, datetime, decimal, experimental, list, locale, normalizer, plurals, segmenter, time};
use icu_provider_export::{blob_exporter::BlobExporter, prelude::*};
use icu_provider_source::SourceDataProvider;
use std::{env, error::Error, fs, io::Write, path::{Path, PathBuf}, process::Command};

pub fn generate() -> Result<(), Box<dyn Error>> {
  println!("cargo:rerun-if-env-changed=ANT_INTL_SOURCE_DIR");
  for input in ["intl/sources.json", "intl/sources.mjs", "intl/generate.rs", "src/intl/markers.rs"] {
    println!("cargo:rerun-if-changed={input}");
  }
  let sources = Command::new("node").arg("intl/sources.mjs").output()?;
  if !sources.status.success() {
    return Err(String::from_utf8_lossy(&sources.stderr).into_owned().into());
  }
  let sources = PathBuf::from(std::str::from_utf8(&sources.stdout)?.trim_end());
  for name in ["cldr.zip", "icuexport.zip", "tzdb.tar.gz"] {
    println!("cargo:rerun-if-changed={}", sources.join(name).display());
  }

  let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
  let tzdb = out.join("tzdb");
  if tzdb.exists() {
    fs::remove_dir_all(&tzdb)?;
  }
  let archive = fs::File::open(sources.join("tzdb.tar.gz"))?;
  tar::Archive::new(flate2::read::GzDecoder::new(archive)).unpack(&tzdb)?;
  let source = SourceDataProvider::new_custom()
    .with_cldr(&sources.join("cldr.zip"))?
    .with_icuexport(&sources.join("icuexport.zip"))?
    .with_tzdb(&tzdb)?;
  let driver = ExportDriver::new(
    ["en".parse()?],
    DeduplicationStrategy::Maximal.into(),
    LocaleFallbacker::try_new_unstable(&source)?,
  ).with_segmenter_models([]);

  macro_rules! intl_groups {
    ($($group:ident { $($mode:ident $marker:path,)+ })+) => {{
      $(export_group(&out, &source, driver.clone(), stringify!($group), &[$(<$marker>::INFO),+])?;)+
    }};
  }
  include!("../src/intl/markers.rs");
  Ok(())
}

fn export_group(out: &Path, source: &SourceDataProvider, driver: ExportDriver, name: &str, markers: &[DataMarkerInfo]) -> Result<(), Box<dyn Error>> {
  let mut driver = driver.with_markers(markers.iter().copied());
  if name == "TAILOR" {
    driver = driver.with_marker_attributes_filter("collator", |attr| matches!(attr.as_str(), "emoji" | "eor"));
  }
  let mut blob = Vec::new();
  driver.export(source, BlobExporter::new_with_sink(Box::new(&mut blob)))?;
  let mut file = fs::File::create(out.join(format!("{name}.br")))?;
  file.write_all(&u32::try_from(blob.len())?.to_le_bytes())?;
  let params = brotli::enc::BrotliEncoderParams { quality: 11, ..Default::default() };
  brotli::BrotliCompress(&mut blob.as_slice(), &mut file, &params)?;
  Ok(())
}
