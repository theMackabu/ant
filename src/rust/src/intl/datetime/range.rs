use super::options::Fields;
use super::pattern::{Pattern, Tok, MONTH, TIME, WEEKDAY, YEAR};
use super::quirks::RANGE_SEPARATOR;
use super::Formatter;
use crate::intl::out::*;

#[derive(PartialEq)]
enum Differs {
  Nothing,
  Time,
  Day,
  Month,
  Year,
}

fn largest_difference(a: &Fields, b: &Fields, pattern: &Pattern) -> Differs {
  if a.year != b.year && pattern.has("yYuG") {
    Differs::Year
  } else if a.month != b.month && pattern.has(MONTH) {
    Differs::Month
  } else if (a.year, a.month, a.day) != (b.year, b.month, b.day) && pattern.has("dEec") {
    Differs::Day
  } else if a.time() != b.time() && pattern.has(TIME) {
    Differs::Time
  } else {
    Differs::Nothing
  }
}

#[derive(Default)]
struct Split {
  head: Vec<Tok>,
  left: Vec<Tok>,
  right: Vec<Tok>,
  tail: Vec<Tok>,
}

impl Split {
  fn whole(toks: &[Tok]) -> Split {
    Split { left: toks.to_vec(), right: toks.to_vec(), ..Split::default() }
  }

  fn around(toks: &[Tok], start: usize, end: usize) -> Split {
    Split { head: toks[..start].to_vec(), left: toks[start..end].to_vec(), right: toks[start..end].to_vec(), tail: toks[end..].to_vec() }
  }

  fn time_only(toks: &[Tok], same_half_of_day: bool) -> Split {
    let start = toks.iter().position(|t| t.is(TIME)).unwrap_or(0);
    let end = toks.iter().rposition(|t| t.is(TIME)).map_or(toks.len(), |i| i + 1);
    let mut split = Split::around(toks, start, end);
    let period = split.left.iter().position(|t| t.is("a"));
    if same_half_of_day && period.is_some_and(|at| at + 1 == split.left.len()) {
      split.left.pop();
      if matches!(split.left.last(), Some(Tok::Lit(_))) {
        split.left.pop();
      }
    }
    split
  }

  fn shared_trailing_year(pattern: &Pattern) -> Split {
    let toks = &pattern.0;
    match pattern.find(YEAR) {
      Some(at) if at == toks.len() - 1 && at > 0 && matches!(toks[at - 1], Tok::Lit(_)) => Split::around(toks, 0, at - 1),
      _ => {
        let mut left = pattern.clone();
        left.remove("yYuG");
        Split { left: left.0, right: toks.clone(), ..Split::default() }
      }
    }
  }

  fn day_only(pattern: &Pattern) -> Split {
    match pattern.find("d") {
      Some(at) => Split::around(&pattern.0, at, at + 1),
      None => Split::whole(&pattern.0),
    }
  }

  fn of(pattern: &Pattern, differs: Differs, a: &Fields, b: &Fields) -> Split {
    let toks = &pattern.0;
    let text_month = toks.iter().any(|t| matches!(t, Tok::Field('M' | 'L', count) if *count >= 3));
    let dates_in_words = text_month && !pattern.has(TIME);
    match differs {
      Differs::Time => Split::time_only(toks, (a.hour < 12) == (b.hour < 12)),
      Differs::Month if dates_in_words => Split::shared_trailing_year(pattern),
      Differs::Day if dates_in_words && !pattern.has(WEEKDAY) => Split::day_only(pattern),
      _ => Split::whole(toks),
    }
  }
}

pub(super) fn format_range(formatter: &mut Formatter, a: Fields, b: Fields) -> Option<Out> {
  let (x, y) = (a.zoned(formatter.zone)?, b.zoned(formatter.zone)?);
  let pattern = formatter.prepare(&x)?.pattern.clone();
  let mut first = Out::default();
  let mut second = Out::default();
  formatter.write(&mut first, &pattern.0, &x, SOURCE_SHARED)?;
  formatter.write(&mut second, &pattern.0, &y, SOURCE_SHARED)?;
  let differs = largest_difference(&a, &b, &pattern);
  if first.text == second.text || differs == Differs::Nothing {
    return Some(first);
  }
  let split = Split::of(&pattern, differs, &a, &b);
  let mut out = Out::default();
  formatter.write(&mut out, &split.head, &x, SOURCE_SHARED)?;
  formatter.write(&mut out, &split.left, &x, SOURCE_START)?;
  out.push_source(PART_LITERAL, SOURCE_SHARED, RANGE_SEPARATOR);
  formatter.write(&mut out, &split.right, &y, SOURCE_END)?;
  formatter.write(&mut out, &split.tail, &y, SOURCE_SHARED)?;
  Some(out)
}
