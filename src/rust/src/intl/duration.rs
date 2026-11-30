use super::ffi::export;
use super::number::{Grouping, Mode, Num, NumOpts, NumberFormatter, SignDisplay, Style, UnitDisplay};
use super::out::*;
use super::{locale_of, IntlData};
use fixed_decimal::{Decimal, Sign};
use icu_list::options::{ListFormatterOptions, ListLength};
use icu_list::{parts as lparts, ListFormatter};
use icu_locale_core::Locale;
use writeable::Part;

const UNITS: [&str; 10] = ["year", "month", "week", "day", "hour", "minute", "second", "millisecond", "microsecond", "nanosecond"];
const HOURS: usize = 4;
const MINUTES: usize = 5;
const SECONDS: usize = 6;
const MICROSECONDS: usize = 8;

const STYLE_LONG: u8 = 0;
const STYLE_SHORT: u8 = 1;
const STYLE_NUMERIC: u8 = 3;
const STYLE_TWO_DIGIT: u8 = 4;
const STYLE_FRACTIONAL: u8 = 5;

const BASE_LONG: u8 = 0;
const BASE_NARROW: u8 = 2;

struct Spec<'a> {
  locale: &'a Locale,
  base: u8,
  styles: &'a [u8],
  always: &'a [u8],
  fraction: i8,
  values: &'a [f64],
  negative: bool,
}

fn decimal(value: i128, shift: i16, negative: bool) -> Decimal {
  let mut d = Decimal::try_from_str(&value.unsigned_abs().to_string()).unwrap_or_default();
  d.absolute.multiply_pow10(-shift);
  if negative {
    d.set_sign(Sign::Negative);
  }
  d
}

fn options(spec: &Spec, min_int: i16, fractional: bool, signed: bool, unit_display: Option<UnitDisplay>) -> NumOpts {
  let (min_frac, max_frac) = match (fractional, spec.fraction) {
    (false, _) => (0, 3),
    (true, digits) if digits >= 0 => (digits as i16, digits as i16),
    (true, _) => (0, 9),
  };
  NumOpts {
    min_int,
    min_frac,
    max_frac,
    mode: if fractional { Mode::Trunc } else { Mode::HalfExpand },
    grouping: if unit_display.is_some() { Grouping::Auto } else { Grouping::Never },
    sign_display: if signed { SignDisplay::Auto } else { SignDisplay::Never },
    style: if unit_display.is_some() { Style::Unit } else { Style::Decimal },
    unit_display: unit_display.unwrap_or(UnitDisplay::Short),
    ..NumOpts::PLAIN
  }
}

fn fractional_value(values: &[f64], from: usize) -> (i128, i16) {
  let mut total: i128 = 0;
  for unit in from..10 {
    total = total * 1000 + values[unit].abs() as i128;
  }
  (total, ((9 - from) * 3) as i16)
}

fn format_unit(spec: &Spec, out: &mut Out, unit: usize, value: Decimal, opts: NumOpts) {
  let name = if opts.style == Style::Unit { UNITS[unit] } else { "" };
  let Some(formatter) = NumberFormatter::new(spec.locale.clone(), opts, *b"XXX", name) else {
    return;
  };
  let mut piece = Out::default();
  formatter.format(&mut piece, &Num::Finite(value), 0);
  formatter.digits.apply(&mut piece);
  out.copy_all(&piece, unit as u8 + 1);
}

fn numeric_units(spec: &Spec, first: usize, mut signed: bool) -> Out {
  let mut out = Out::default();
  let (hours, minutes) = (spec.values[HOURS].abs() as i128, spec.values[MINUTES].abs() as i128);
  let (seconds, shift) = fractional_value(spec.values, SECONDS);
  let hours_shown = first == HOURS && (hours != 0 || spec.always[HOURS] != 0);
  let seconds_shown = seconds != 0 || spec.always[SECONDS] != 0;
  let minutes_shown = first <= MINUTES && ((hours_shown && seconds_shown) || minutes != 0 || spec.always[MINUTES] != 0);
  let width = |unit: usize| if spec.styles[unit] == STYLE_TWO_DIGIT { 2 } else { 1 };

  if hours_shown {
    format_unit(spec, &mut out, HOURS, decimal(hours, 0, spec.negative && signed), options(spec, width(HOURS), false, signed, None));
    signed = false;
  }
  if minutes_shown {
    if hours_shown {
      out.push(PART_LITERAL, ":");
    }
    format_unit(spec, &mut out, MINUTES, decimal(minutes, 0, spec.negative && signed), options(spec, width(MINUTES), false, signed, None));
    signed = false;
  }
  if seconds_shown {
    if minutes_shown {
      out.push(PART_LITERAL, ":");
    }
    format_unit(spec, &mut out, SECONDS, decimal(seconds, shift, spec.negative && signed), options(spec, width(SECONDS), true, signed, None));
  }
  out
}

fn part_kind(part: Part) -> Option<u8> {
  if part == lparts::ELEMENT {
    Some(PART_ELEMENT)
  } else {
    Some(PART_LITERAL)
  }
}

fn partition(spec: &Spec) -> Option<Out> {
  let mut pieces: Vec<Out> = Vec::new();
  let mut signed = true;
  let mut unit = 0;
  while unit < 10 {
    let style = spec.styles[unit];
    if style == STYLE_NUMERIC || style == STYLE_TWO_DIGIT {
      let piece = numeric_units(spec, unit, signed);
      if !piece.parts.is_empty() {
        pieces.push(piece);
      }
      break;
    }
    let mut value = spec.values[unit].abs() as i128;
    let mut shift = 0;
    let mut fractional = false;
    let mut last = false;
    if (SECONDS..=MICROSECONDS).contains(&unit) && spec.styles[unit + 1] == STYLE_FRACTIONAL {
      (value, shift) = fractional_value(spec.values, unit);
      fractional = true;
      last = true;
    }
    if value != 0 || spec.always[unit] != 0 {
      let mut piece = Out::default();
      let display = match style {
        STYLE_LONG => UnitDisplay::Long,
        STYLE_SHORT => UnitDisplay::Short,
        _ => UnitDisplay::Narrow,
      };
      format_unit(spec, &mut piece, unit, decimal(value, shift, spec.negative && signed), options(spec, 1, fractional, signed, Some(display)));
      signed = false;
      pieces.push(piece);
    }
    if last {
      break;
    }
    unit += 1;
  }

  let length = match spec.base {
    BASE_LONG => ListLength::Wide,
    BASE_NARROW => ListLength::Narrow,
    _ => ListLength::Short,
  };
  let list = ListFormatter::try_new_unit_unstable(&IntlData, spec.locale.into(), ListFormatterOptions::default().with_length(length)).ok()?;
  let mut joined = Out::default();
  joined.write(&list.format(pieces.iter().map(|piece| piece.text.as_str())), part_kind);

  let mut out = Out::default();
  let mut next = 0;
  for (part, text) in joined.pieces() {
    if part.kind == PART_ELEMENT && next < pieces.len() {
      out.append(&pieces[next]);
      next += 1;
    } else {
      out.push(PART_LITERAL, text);
    }
  }
  Some(out)
}

export! {
  fn ant_intl_duration_format(locale: &[u8], base: u8, styles: *const u8, always: *const u8, fraction: i8, values: *const f64) -> *mut Out {
    let locale = locale_of(locale);
    let values = core::slice::from_raw_parts(values, UNITS.len());
    let spec = Spec {
      locale: &locale,
      base,
      styles: core::slice::from_raw_parts(styles, UNITS.len()),
      always: core::slice::from_raw_parts(always, UNITS.len()),
      fraction,
      values,
      negative: values.iter().any(|v| *v < 0.0),
    };
    Out::give(partition(&spec))
  }
}
