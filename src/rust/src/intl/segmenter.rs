use super::out::{Out, Segment};
use super::ffi::export;
use super::IntlData;
use icu_segmenter::options::{SentenceBreakOptions, WordBreakOptions};
use icu_segmenter::{GraphemeClusterSegmenter, SentenceSegmenter, WordSegmenter};

const SPAN_BYTES: u8 = 0;
const SPAN_UNITS: u8 = 1;

struct Units {
  units: Vec<u16>,
  offsets: Vec<u32>,
}

fn decode(text: &[u8]) -> Units {
  let mut units = Vec::with_capacity(text.len());
  let mut offsets = Vec::with_capacity(text.len() + 1);
  let mut at = 0;
  while at < text.len() {
    let lead = text[at];
    let tail = |n: usize| text.get(at + n).filter(|b| (**b & 0xC0) == 0x80).map(|b| (*b & 0x3F) as u32);
    let (code, len) = match lead {
      0x00..=0x7F => (lead as u32, 1),
      0xC0..=0xDF => match tail(1) {
        Some(a) => (((lead & 0x1F) as u32) << 6 | a, 2),
        None => (0xFFFD, 1),
      },
      0xE0..=0xEF => match (tail(1), tail(2)) {
        (Some(a), Some(b)) => (((lead & 0x0F) as u32) << 12 | a << 6 | b, 3),
        _ => (0xFFFD, 1),
      },
      0xF0..=0xF7 => match (tail(1), tail(2), tail(3)) {
        (Some(a), Some(b), Some(c)) => (((lead & 0x07) as u32) << 18 | a << 12 | b << 6 | c, 4),
        _ => (0xFFFD, 1),
      },
      _ => (0xFFFD, 1),
    };
    if code >= 0x10000 {
      let v = code - 0x10000;
      units.push(0xD800 + (v >> 10) as u16);
      offsets.push(at as u32);
      units.push(0xDC00 + (v & 0x3FF) as u16);
      offsets.push(at as u32);
    } else {
      units.push(code as u16);
      offsets.push(at as u32);
    }
    at += len;
  }
  offsets.push(text.len() as u32);
  Units { units, offsets }
}

fn push(out: &mut Out, decoded: &Units, start: usize, end: usize, word_like: bool) {
  if end <= start {
    return;
  }
  out.parts.push(Segment { kind: word_like as u8, source: SPAN_BYTES, start: decoded.offsets[start], end: decoded.offsets[end] });
  out.parts.push(Segment { kind: word_like as u8, source: SPAN_UNITS, start: start as u32, end: end as u32 });
}

const GRANULARITY_WORD: u8 = 1;
const GRANULARITY_SENTENCE: u8 = 2;

fn segment(granularity: u8, decoded: &Units) -> Option<Out> {
  let mut out = Out::default();
  let mut last = 0;
  let mut boundary = |at: usize, word_like: bool| {
    push(&mut out, decoded, last, at, word_like);
    last = at;
  };
  match granularity {
    GRANULARITY_WORD => {
      let segmenter = WordSegmenter::try_new_for_non_complex_scripts_unstable(&IntlData, WordBreakOptions::default()).ok()?;
      let segmenter = segmenter.as_borrowed();
      let mut breaks = segmenter.segment_utf16(&decoded.units);
      while let Some(at) = breaks.next() {
        boundary(at, breaks.is_word_like());
      }
    }
    GRANULARITY_SENTENCE => {
      let segmenter = SentenceSegmenter::try_new_unstable(&IntlData, SentenceBreakOptions::default()).ok()?;
      segmenter.as_borrowed().segment_utf16(&decoded.units).for_each(|at| boundary(at, false));
    }
    _ => {
      let segmenter = GraphemeClusterSegmenter::try_new_unstable(&IntlData).ok()?;
      segmenter.as_borrowed().segment_utf16(&decoded.units).for_each(|at| boundary(at, false));
    }
  }
  Some(out)
}

export! {
  fn ant_intl_segment(granularity: u8, text: &[u8]) -> *mut Out {
    Out::give(segment(granularity, &decode(text)))
  }
}
