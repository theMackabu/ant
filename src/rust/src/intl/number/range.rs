use super::decimal::Num;
use super::NumberFormatter;
use crate::intl::out::*;
use core::ops::Range;

fn is_body(kind: u8) -> bool {
  matches!(
    kind,
    PART_INTEGER | PART_FRACTION | PART_GROUP | PART_DECIMAL | PART_COMPACT | PART_EXPONENT_SEPARATOR | PART_EXPONENT_MINUS_SIGN
      | PART_EXPONENT_INTEGER | PART_NAN | PART_INFINITY
  )
}

fn is_plain_digits(kind: u8) -> bool {
  matches!(kind, PART_INTEGER | PART_FRACTION | PART_GROUP | PART_DECIMAL)
}

struct Side {
  out: Out,
  body: Range<usize>,
}

impl Side {
  fn new(formatter: &NumberFormatter, num: &Num, source: u8) -> Side {
    let mut out = Out::default();
    formatter.format(&mut out, num, source);
    let start = out.parts.iter().position(|p| is_body(p.kind)).unwrap_or(0);
    let end = out.parts.iter().rposition(|p| is_body(p.kind)).map_or(out.parts.len(), |i| i + 1);
    Side { out, body: start..end }
  }

  fn prefix(&self) -> String {
    self.out.text_of(0..self.body.start)
  }

  fn suffix(&self) -> String {
    self.out.text_of(self.body.end..self.out.parts.len())
  }

  fn has_words_in_body(&self) -> bool {
    self.out.parts[self.body.clone()].iter().any(|p| !is_plain_digits(p.kind))
  }
}

pub(super) fn format_range(formatter: &NumberFormatter, x: &Num, y: &Num) -> Out {
  let (first, second) = (Side::new(formatter, x, SOURCE_START), Side::new(formatter, y, SOURCE_END));
  let mut out = Out::default();
  if first.out.text == second.out.text {
    out.push_source(PART_APPROXIMATELY_SIGN, SOURCE_SHARED, "~");
    out.copy_all(&first.out, SOURCE_SHARED);
    return out;
  }
  let (prefix, suffix) = (first.prefix(), first.suffix());
  let affix_len = prefix.chars().count() + suffix.chars().count();
  let same_affixes = prefix == second.prefix() && suffix == second.suffix();
  let wordy = first.has_words_in_body() || second.has_words_in_body();
  if same_affixes && affix_len > 1 {
    out.copy(&first.out, 0..first.body.start, SOURCE_SHARED);
    out.copy(&first.out, first.body.clone(), SOURCE_START);
    out.push_source(PART_LITERAL, SOURCE_SHARED, if wordy { " – " } else { "–" });
    out.copy(&second.out, second.body.clone(), SOURCE_END);
    out.copy(&first.out, first.body.end..first.out.parts.len(), SOURCE_SHARED);
  } else {
    let spaced = wordy || affix_len > 0 || !second.prefix().is_empty() || !second.suffix().is_empty();
    out.copy_all(&first.out, SOURCE_START);
    out.push_source(PART_LITERAL, SOURCE_SHARED, if spaced { " – " } else { "–" });
    out.copy_all(&second.out, SOURCE_END);
  }
  out
}
