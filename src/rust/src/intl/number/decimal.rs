use super::options::{Notation, NumOpts, Rounding};
use fixed_decimal::{Decimal, RoundingIncrement, Sign};
use icu_decimal::CompactDecimalFormatter;

pub enum Num {
  NaN,
  Infinity(bool),
  Finite(Decimal),
}

impl Num {
  pub fn parse(text: &[u8]) -> Option<Num> {
    match text {
      b"NaN" => Some(Num::NaN),
      b"Infinity" | b"+Infinity" => Some(Num::Infinity(false)),
      b"-Infinity" => Some(Num::Infinity(true)),
      _ => parse_decimal(text).map(Num::Finite),
    }
  }

  pub fn negative(&self) -> bool {
    match self {
      Num::NaN => false,
      Num::Infinity(negative) => *negative,
      Num::Finite(d) => d.sign() == Sign::Negative,
    }
  }
}

fn parse_decimal(text: &[u8]) -> Option<Decimal> {
  let (negative, rest) = match text.first()? {
    b'-' => (true, &text[1..]),
    b'+' => (false, &text[1..]),
    _ => (false, text),
  };
  let split = rest.iter().position(|b| matches!(b, b'e' | b'E')).unwrap_or(rest.len());
  let (mantissa, exponent) = rest.split_at(split);
  let exponent: i32 = match exponent.get(1..) {
    Some(digits) if !digits.is_empty() => core::str::from_utf8(digits).ok()?.parse().ok()?,
    Some(_) => return None,
    None => 0,
  };
  let point = mantissa.iter().position(|&b| b == b'.').unwrap_or(mantissa.len());
  let integer = &mantissa[..point];
  let fraction = mantissa.get(point + 1..).unwrap_or(&[]);
  if integer.is_empty() && fraction.is_empty() {
    return None;
  }
  if !integer.iter().chain(fraction).all(u8::is_ascii_digit) {
    return None;
  }
  let mut digits = String::with_capacity(mantissa.len() + 2);
  digits.push_str(if integer.is_empty() { "0" } else { core::str::from_utf8(integer).ok()? });
  if !fraction.is_empty() {
    digits.push('.');
    digits.push_str(core::str::from_utf8(fraction).ok()?);
  }
  let mut value = Decimal::try_from_str(&digits).ok()?;
  value.absolute.multiply_pow10(exponent.clamp(-20000, 20000) as i16);
  if negative {
    value.set_sign(Sign::Negative);
  }
  Some(value)
}

fn magnitude(d: &Decimal) -> i16 {
  if d.absolute.is_zero() {
    0
  } else {
    d.absolute.nonzero_magnitude_start()
  }
}

fn lowest(d: &Decimal) -> i16 {
  if d.absolute.is_zero() {
    0
  } else {
    d.absolute.nonzero_magnitude_end()
  }
}

fn split_increment(increment: u16) -> (i16, RoundingIncrement) {
  let mut shift = 0;
  let mut rest = increment;
  while rest % 10 == 0 {
    rest /= 10;
    shift += 1;
  }
  let unit = match rest {
    2 => RoundingIncrement::MultiplesOf2,
    5 => RoundingIncrement::MultiplesOf5,
    25 => RoundingIncrement::MultiplesOf25,
    _ => RoundingIncrement::MultiplesOf1,
  };
  (shift, unit)
}

struct Rounded {
  value: Decimal,
  fraction: i16,
  rounding_magnitude: i16,
}

fn to_fraction_digits(d: &Decimal, o: &NumOpts) -> Rounded {
  let (shift, unit) = split_increment(o.increment);
  let mut value = d.clone();
  value.round_with_mode_and_increment(shift - o.max_frac, o.rounding_mode(), unit);
  let fraction = (-lowest(&value)).clamp(o.min_frac, o.max_frac);
  Rounded { value, fraction, rounding_magnitude: -o.max_frac }
}

fn to_significant_digits(d: &Decimal, o: &NumOpts) -> Rounded {
  let mut value = d.clone();
  let position = magnitude(&value) - o.max_sig + 1;
  value.round_with_mode(position, o.rounding_mode());
  let top = magnitude(&value);
  let shown = (top - lowest(&value) + 1).clamp(o.min_sig, o.max_sig);
  let fraction = (shown - top - 1).max(0);
  Rounded { value, fraction, rounding_magnitude: position }
}

fn round(d: &Decimal, o: &NumOpts) -> Decimal {
  let mut picked = match o.rounding {
    Rounding::Fraction => to_fraction_digits(d, o),
    Rounding::Significant => to_significant_digits(d, o),
    priority => {
      let significant = to_significant_digits(d, o);
      let fraction = to_fraction_digits(d, o);
      let significant_is_finer = significant.rounding_magnitude <= fraction.rounding_magnitude;
      if (priority == Rounding::MorePrecision) == significant_is_finer {
        significant
      } else {
        fraction
      }
    }
  };
  if o.strip_if_integer && lowest(&picked.value) >= 0 {
    picked.fraction = 0;
  }
  let mut value = picked.value;
  value.absolute.trim_end();
  value.absolute.trim_start();
  value.absolute.pad_end(-picked.fraction);
  value.absolute.pad_start(o.min_int);
  value
}

fn exponent_for(magnitude: i16, o: &NumOpts, compact: Option<&CompactDecimalFormatter>) -> i16 {
  match o.notation {
    Notation::Standard => 0,
    Notation::Scientific => magnitude,
    Notation::Engineering => magnitude.div_euclid(3) * 3,
    Notation::Compact => compact.map(|c| c.compact_exponent_for_magnitude(magnitude) as i16).unwrap_or(0),
  }
}

pub fn scale_and_round(d: &Decimal, o: &NumOpts, compact: Option<&CompactDecimalFormatter>) -> (Decimal, i16) {
  if o.notation == Notation::Standard || d.absolute.is_zero() {
    return (round(d, o), 0);
  }
  let magnitude_before = magnitude(d);
  let scaled_by = |exponent: i16| {
    let mut scaled = d.clone();
    scaled.absolute.multiply_pow10(-exponent);
    round(&scaled, o)
  };
  let exponent = exponent_for(magnitude_before, o, compact);
  let rounded = scaled_by(exponent);
  if rounded.absolute.is_zero() || magnitude(&rounded) == magnitude_before - exponent {
    return (rounded, exponent);
  }
  let exponent = exponent_for(magnitude_before + 1, o, compact);
  (scaled_by(exponent), exponent)
}
