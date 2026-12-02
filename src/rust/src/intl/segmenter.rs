use super::bits::coded;
use super::ffi::export;
use super::IntlData;
use icu_segmenter::options::{SentenceBreakOptions, WordBreakOptions};
use icu_segmenter::{GraphemeClusterSegmenter, SentenceSegmenter, WordSegmenter};
use std::cell::OnceCell;

coded! {
  enum Granularity { Grapheme, Word, Sentence }
}

thread_local! {
  static GRAPHEMES: OnceCell<Option<GraphemeClusterSegmenter>> = const { OnceCell::new() };
  static WORDS: OnceCell<Option<WordSegmenter>> = const { OnceCell::new() };
  static SENTENCES: OnceCell<Option<SentenceSegmenter>> = const { OnceCell::new() };
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub(crate) struct Found {
  pub start: usize,
  pub end: usize,
  pub units_before: u64,
  pub units: u64,
  pub word_like: bool,
}

fn utf16_units(text: &[u8]) -> u64 {
  text.iter().map(|byte| (byte & 0xC0 != 0x80) as u64 + (*byte >= 0xF0) as u64).sum()
}

fn splits_surrogate(text: &[u8], at: usize) -> bool {
  let encoded_surrogate = |lead: usize| text[lead] == 0xED && text.get(lead + 1).is_some_and(|byte| (0xA0..=0xBF).contains(byte));
  (at >= 1 && encoded_surrogate(at - 1)) || (at >= 2 && encoded_surrogate(at - 2))
}

fn has_letter_or_digit(segment: &[u8]) -> bool {
  String::from_utf8_lossy(segment).chars().any(char::is_alphanumeric)
}

fn scan(text: &[u8], target: u64, words: bool, mut next_break: impl FnMut() -> Option<usize>) -> Option<Found> {
  let (mut start, mut units_before) = (0, 0);
  while let Some(end) = next_break() {
    if end == start || splits_surrogate(text, end) {
      continue;
    }
    let units = utf16_units(&text[start..end]);
    if units_before + units > target {
      return Some(Found { start, end, units_before, units, word_like: words && has_letter_or_digit(&text[start..end]) });
    }
    start = end;
    units_before += units;
  }
  None
}

pub(crate) fn seek(granularity: Granularity, text: &[u8], target: u64) -> Option<Found> {
  match granularity {
    Granularity::Word => WORDS.with(|cell| {
      let segmenter = cell.get_or_init(|| WordSegmenter::try_new_for_non_complex_scripts_unstable(&IntlData, WordBreakOptions::default()).ok());
      let mut breaks = segmenter.as_ref()?.as_borrowed().segment_utf8(text);
      scan(text, target, true, || breaks.next())
    }),
    Granularity::Sentence => SENTENCES.with(|cell| {
      let segmenter = cell.get_or_init(|| SentenceSegmenter::try_new_unstable(&IntlData, SentenceBreakOptions::default()).ok());
      let mut breaks = segmenter.as_ref()?.as_borrowed().segment_utf8(text);
      scan(text, target, false, || breaks.next())
    }),
    Granularity::Grapheme => GRAPHEMES.with(|cell| {
      let segmenter = cell.get_or_init(|| GraphemeClusterSegmenter::try_new_unstable(&IntlData).ok());
      let mut breaks = segmenter.as_ref()?.as_borrowed().segment_utf8(text);
      scan(text, target, false, || breaks.next())
    }),
  }
}

pub(crate) const SEEK_START: usize = 0;
pub(crate) const SEEK_END: usize = 1;
pub(crate) const SEEK_UNITS_BEFORE: usize = 2;
pub(crate) const SEEK_UNITS: usize = 3;
pub(crate) const SEEK_WORD_LIKE: usize = 4;
pub(crate) const SEEK_FIELDS: usize = 5;

export! {
  fn ant_intl_segment_seek(granularity: u8, text: &[u8], target: u64, out: *mut u64) -> bool {
    let Some(found) = seek(Granularity::from_code(granularity), text, target) else {
      return false;
    };
    let out = core::slice::from_raw_parts_mut(out, SEEK_FIELDS);
    out[SEEK_START] = found.start as u64;
    out[SEEK_END] = found.end as u64;
    out[SEEK_UNITS_BEFORE] = found.units_before;
    out[SEEK_UNITS] = found.units;
    out[SEEK_WORD_LIKE] = found.word_like as u64;
    true
  }
}
