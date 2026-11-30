use super::options::{DtOpts, Fields, Zoned};
use super::pattern::{select, Pattern, Tok, DATE, HOUR, MONTH, TIME, WEEKDAY, YEAR};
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

fn shown_time_differs(a: &Fields, b: &Fields, pattern: &Pattern) -> bool {
  let halves = (a.hour < 12) != (b.hour < 12) && pattern.has("abB");
  let hours = a.hour != b.hour && pattern.has(HOUR);
  let minutes = a.minute != b.minute && pattern.has("m");
  let seconds = a.second != b.second && pattern.has("s");
  let fractions = a.millisecond != b.millisecond && pattern.has("S");
  halves || hours || minutes || seconds || fractions
}

fn largest_difference(a: &Fields, b: &Fields, pattern: &Pattern) -> Differs {
  if a.year != b.year && pattern.has("yYuG") {
    Differs::Year
  } else if a.month != b.month && pattern.has(MONTH) {
    Differs::Month
  } else if a.date() != b.date() && pattern.has("dEec") {
    Differs::Day
  } else if shown_time_differs(a, b, pattern) {
    Differs::Time
  } else {
    Differs::Nothing
  }
}

fn is_numeric_date(pattern: &Pattern) -> bool {
  pattern.has("d") && pattern.0.iter().all(|tok| matches!(tok, Tok::Lit(_) | Tok::Field('y' | 'd', _) | Tok::Field('M', 1..=2)))
}

fn widened(formatter: &Formatter, pattern: &Pattern, a: &Fields, b: &Fields, sample: &Zoned) -> Option<Pattern> {
  if a.date() == b.date() || pattern.is_empty() {
    return None;
  }
  let numeric_date = |with_year: bool| select(&formatter.locale, &DtOpts::numeric_date(with_year), sample);
  if !pattern.has(DATE) {
    let mut joined = numeric_date(true)?;
    joined.0.push(Tok::Lit(", ".into()));
    joined.0.extend(pattern.0.iter().cloned());
    return Some(joined);
  }
  if !is_numeric_date(pattern) {
    return None;
  }
  if a.year != b.year && !pattern.has(YEAR) {
    numeric_date(true)
  } else if a.month != b.month && !pattern.has(MONTH) {
    numeric_date(false)
  } else {
    None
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
  let requested = formatter.prepare(&x)?.pattern.clone();
  let pattern = widened(formatter, &requested, &a, &b, &x).unwrap_or(requested);
  let differs = largest_difference(&a, &b, &pattern);
  let mut out = Out::default();
  if differs == Differs::Nothing {
    formatter.write(&mut out, &pattern.0, &x, SOURCE_SHARED)?;
    return Some(out);
  }
  let split = Split::of(&pattern, differs, &a, &b);
  formatter.write(&mut out, &split.head, &x, SOURCE_SHARED)?;
  formatter.write(&mut out, &split.left, &x, SOURCE_START)?;
  out.push_source(PART_LITERAL, SOURCE_SHARED, RANGE_SEPARATOR);
  formatter.write(&mut out, &split.right, &y, SOURCE_END)?;
  formatter.write(&mut out, &split.tail, &y, SOURCE_SHARED)?;
  Some(out)
}
