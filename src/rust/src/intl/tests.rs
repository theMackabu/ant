use super::collator::{ascii_ranks, build, ASCII};
use super::datetime::{Fields, Formatter};
use super::out::Out;
use super::segmenter::{seek, Found, GRANULARITY_GRAPHEME, GRANULARITY_SENTENCE, GRANULARITY_WORD};
use super::IntlData;
use icu_segmenter::options::{SentenceBreakOptions, WordBreakOptions};
use icu_segmenter::{GraphemeClusterSegmenter, SentenceSegmenter, WordSegmenter};

struct Random(u64);

impl Random {
  fn next(&mut self) -> u64 {
    self.0 ^= self.0 << 13;
    self.0 ^= self.0 >> 7;
    self.0 ^= self.0 << 17;
    self.0
  }

  fn below(&mut self, limit: u64) -> u64 {
    self.next() % limit
  }
}

fn compare_by_ranks(ranks: &[u8; ASCII], a: &[u8], b: &[u8]) -> i32 {
  let rank = |c: &u8| ranks[*c as usize];
  a.iter().map(rank).cmp(b.iter().map(rank)).then(b.cmp(a)) as i32
}

#[test]
fn ascii_ranks_match_collator() {
  let ranks = ascii_ranks().unwrap();
  let collator = build(b"en-US", 3).unwrap();
  let collator = collator.as_borrowed();
  let printable: Vec<u8> = (0x20u8..0x7F).collect();
  let confusable = b"aAbB1 2-_.zZ";
  let mut random = Random(0x2545F4914F6CDD1D);
  for round in 0..200_000 {
    let pool: &[u8] = if round % 2 == 0 { &printable } else { confusable };
    let word = |random: &mut Random| -> Vec<u8> { (0..random.below(7)).map(|_| pool[random.below(pool.len() as u64) as usize]).collect() };
    let a = word(&mut random);
    let b = if round % 5 == 0 {
      a.iter().map(|c| if random.below(2) == 0 { c.to_ascii_uppercase() } else { c.to_ascii_lowercase() }).collect()
    } else {
      word(&mut random)
    };
    let expected = collator.compare_utf8(&a, &b) as i32;
    assert_eq!(compare_by_ranks(&ranks, &a, &b), expected, "{:?} vs {:?}", String::from_utf8_lossy(&a), String::from_utf8_lossy(&b));
  }
}

const fn components(year: u64, month: u64, day: u64, hour: u64, minute: u64, second: u64, fraction: u64) -> u64 {
  year << 4 | month << 6 | day << 9 | hour << 13 | minute << 15 | second << 17 | fraction << 19
}

const fn styles(date: u64, time: u64) -> u64 {
  date << 26 | time << 29
}

fn format_date(locale: &str, opts: u64, fields: [i32; Fields::COUNT], numeric: bool) -> Option<String> {
  let mut formatter = Formatter::new(locale.as_bytes(), opts, b"UTC");
  formatter.numeric_allowed = numeric;
  let mut out = Out::default();
  formatter.format(&mut out, &Fields::from(fields))?;
  Some(formatter.tidy(out).text)
}

#[test]
fn numeric_dates_match_icu() {
  const SHORT: u64 = 4;
  const MEDIUM: u64 = 3;
  let locales = ["en-US", "en-GB", "en-AU", "en-CA", "en-IN", "en-US-u-hc-h23", "en-US-u-hc-h11", "en-GB-u-hc-h12", "en"];
  let options = [
    components(1, 1, 1, 0, 0, 0, 0),
    components(0, 0, 0, 1, 1, 1, 0),
    components(1, 1, 1, 1, 1, 1, 0),
    components(2, 2, 2, 2, 2, 2, 0),
    components(0, 0, 0, 1, 1, 0, 0),
    components(0, 0, 0, 1, 0, 0, 0),
    components(0, 0, 0, 1, 1, 1, 3),
    components(0, 0, 0, 0, 2, 2, 2),
    components(1, 2, 0, 0, 0, 0, 0),
    components(0, 1, 1, 0, 0, 0, 0),
    styles(SHORT, 0),
    styles(SHORT, SHORT),
    styles(0, MEDIUM),
  ];
  let mut random = Random(0x9E3779B97F4A7C15);
  let mut below = |limit: u64| random.below(limit) as i32;
  for locale in locales {
    for opts in options {
      for _ in 0..300 {
        let fields = [1 + below(9999), 1 + below(12), 1 + below(28), below(24), below(60), below(60), below(1000), 0];
        let numeric = format_date(locale, opts, fields, true);
        let icu = format_date(locale, opts, fields, false);
        assert!(numeric.is_some(), "{locale} {opts:#x} {fields:?}");
        assert_eq!(numeric, icu, "{locale} {opts:#x} {fields:?}");
      }
    }
  }
}

const HIGH_SURROGATE: &[u8] = b"\xED\xA0\x80";
const LOW_SURROGATE: &[u8] = b"\xED\xB0\x80";

const PIECES: [&[u8]; 28] = [
  b"a", b"B", b"z", b"7", b" ", b" ", b".", b"!", b"?", b",", b"'", b"-", b"\n", b"\r\n", b"\t", b"Mr", b"e\xCC\x81", b"\xCC\x88",
  b"\xE2\x80\x8D", b"\xF0\x9F\x91\xA9", b"\xF0\x9F\x87\xBA", b"\xF0\x9F\x87\xB8", b"\xE4\xB8\xAD", b"\xE1\x84\x80", b"\xE1\x85\xA1",
  HIGH_SURROGATE, LOW_SURROGATE, b"\xC3\xA9",
];

fn utf16_of_wtf8(text: &[u8]) -> Vec<u16> {
  let mut units = Vec::new();
  let mut at = 0;
  while at < text.len() {
    let lead = text[at];
    let tail = |n: usize| (text[at + n] & 0x3F) as u32;
    let (code, len) = match lead {
      0x00..=0x7F => (lead as u32, 1),
      0xC0..=0xDF => (((lead & 0x1F) as u32) << 6 | tail(1), 2),
      0xE0..=0xEF => (((lead & 0x0F) as u32) << 12 | tail(1) << 6 | tail(2), 3),
      _ => (((lead & 0x07) as u32) << 18 | tail(1) << 12 | tail(2) << 6 | tail(3), 4),
    };
    if code >= 0x10000 {
      units.push(0xD800 + ((code - 0x10000) >> 10) as u16);
      units.push(0xDC00 + ((code - 0x10000) & 0x3FF) as u16);
    } else {
      units.push(code as u16);
    }
    at += len;
  }
  units
}

fn whole_pass(granularity: u8, units: &[u16]) -> Vec<(u64, u64)> {
  let breaks: Vec<usize> = match granularity {
    GRANULARITY_WORD => {
      let segmenter = WordSegmenter::try_new_for_non_complex_scripts_unstable(&IntlData, WordBreakOptions::default()).unwrap();
      segmenter.as_borrowed().segment_utf16(units).collect()
    }
    GRANULARITY_SENTENCE => {
      let segmenter = SentenceSegmenter::try_new_unstable(&IntlData, SentenceBreakOptions::default()).unwrap();
      segmenter.as_borrowed().segment_utf16(units).collect()
    }
    _ => {
      let segmenter = GraphemeClusterSegmenter::try_new_unstable(&IntlData).unwrap();
      segmenter.as_borrowed().segment_utf16(units).collect()
    }
  };
  breaks.windows(2).filter(|pair| pair[1] > pair[0]).map(|pair| (pair[0] as u64, (pair[1] - pair[0]) as u64)).collect()
}

fn stepwise(granularity: u8, text: &[u8]) -> Vec<(u64, u64)> {
  let mut segments = Vec::new();
  let (mut byte, mut unit) = (0, 0);
  while let Some(found) = seek(granularity, &text[byte..], 0) {
    assert_eq!((found.start, found.units_before), (0, 0));
    segments.push((unit, found.units));
    byte += found.end;
    unit += found.units;
  }
  assert_eq!(byte, text.len());
  segments
}

#[test]
fn stepwise_segments_match_whole_pass() {
  let mut random = Random(0xD1B54A32D192ED03);
  for round in 0..30_000 {
    let pieces = random.below(12);
    let mut text: Vec<u8> = Vec::new();
    for _ in 0..pieces {
      let piece = PIECES[random.below(PIECES.len() as u64) as usize];
      if piece == LOW_SURROGATE && text.ends_with(HIGH_SURROGATE) {
        continue;
      }
      text.extend_from_slice(piece);
    }
    let units = utf16_of_wtf8(&text);
    for granularity in [GRANULARITY_GRAPHEME, GRANULARITY_WORD, GRANULARITY_SENTENCE] {
      let expected = whole_pass(granularity, &units);
      assert_eq!(stepwise(granularity, &text), expected, "round {round} granularity {granularity} {text:x?}");
      for target in 0..=units.len() as u64 {
        let found: Option<Found> = seek(granularity, &text, target);
        let wanted = expected.iter().find(|(start, len)| *start <= target && target < start + len);
        assert_eq!(found.map(|f| (f.units_before, f.units)), wanted.copied(), "round {round} target {target} {text:x?}");
      }
    }
  }
}
