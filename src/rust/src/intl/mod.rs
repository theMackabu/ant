mod bits;
mod collator;
mod datetime;
mod digits;
mod displaynames;
mod duration;
mod ffi;
mod list;
mod locale;
mod number;
mod out;
mod plural;
mod provider;
mod relative;
mod segmenter;
#[cfg(test)]
mod tests;
mod zone;

use icu_locale_core::{locale, Locale};
use provider::IntlData;

pub(crate) const EN: Locale = locale!("en");

pub(crate) fn locale_of(tag: &[u8]) -> Locale {
  Locale::try_from_utf8(tag).unwrap_or(EN)
}
