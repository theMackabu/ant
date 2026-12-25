use std::path::Path;

pub mod data;
pub mod parse;

#[derive(Debug)]
pub struct Error;

pub fn parse_tzif_file(path: &Path) -> Result<data::tzif::TzifData, Error> {
  let bytes = std::fs::read(path).map_err(|_| Error)?;
  Ok(parse::tzif::tzif().parse(&bytes)?.0)
}
