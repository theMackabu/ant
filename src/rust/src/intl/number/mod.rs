mod affix;
mod decimal;
mod options;
mod range;

pub(crate) use decimal::Num;
pub(crate) use options::*;

use super::digits::Digits;
use super::ffi::export;
use super::out::*;
use super::{locale_of, IntlData};
use affix::part_kind;
use core::cell::RefCell;
use fixed_decimal::{Decimal, Sign};
use icu_decimal::options::{CompactDecimalFormatterOptions, DecimalFormatterOptions};
use icu_decimal::{CompactDecimalFormatter, DecimalFormatter};
use icu_locale_core::Locale;
use icu_plurals::{PluralOperands, PluralRules};

pub(crate) struct NumberFormatter {
  pub locale: Locale,
  pub opts: NumOpts,
  pub digits: Digits,
  decimal: DecimalFormatter,
  compact: Option<CompactDecimalFormatter>,
  rules: Option<PluralRules>,
  currency: [u8; 3],
  unit: String,
}

impl NumberFormatter {
  pub fn new(mut locale: Locale, opts: NumOpts, currency: [u8; 3], unit: &str) -> Option<Self> {
    let digits = Digits::take(&mut locale);
    let strategy = opts.grouping_strategy();
    let decimal = DecimalFormatter::try_new_unstable(&IntlData, (&locale).into(), DecimalFormatterOptions::from(strategy)).ok()?;
    let compact = match (opts.notation, opts.compact_long) {
      (Notation::Compact, true) => Some(CompactDecimalFormatter::try_new_long_unstable(&IntlData, (&locale).into(), CompactDecimalFormatterOptions::from(strategy)).ok()?),
      (Notation::Compact, false) => Some(CompactDecimalFormatter::try_new_short_unstable(&IntlData, (&locale).into(), CompactDecimalFormatterOptions::from(strategy)).ok()?),
      _ => None,
    };
    let named_currency = opts.style == Style::Currency && opts.currency_display == CurrencyDisplay::Name;
    let rules = if named_currency || opts.style == Style::Unit { PluralRules::try_new_cardinal_unstable(&IntlData, (&locale).into()).ok() } else { None };
    Some(NumberFormatter { locale, opts, digits, decimal, compact, rules, currency, unit: unit.to_owned() })
  }

  pub fn rounded(&self, d: &Decimal) -> (Decimal, i16) {
    let mut value = d.clone();
    if self.opts.style == Style::Percent {
      value.absolute.multiply_pow10(2);
    }
    decimal::scale_and_round(&value, &self.opts, self.compact.as_ref())
  }

  pub fn operands(&self, num: &Num) -> Option<PluralOperands> {
    match num {
      Num::Finite(d) => Some((&self.rounded(d).0.absolute).into()),
      _ => None,
    }
  }

  fn sign(&self, negative: bool, zero: bool) -> Option<Sign> {
    let shown = match self.opts.sign_display {
      SignDisplay::Auto => negative.then_some(true),
      SignDisplay::Never => None,
      SignDisplay::Always => Some(negative),
      SignDisplay::ExceptZero => (!zero).then_some(negative),
      SignDisplay::Negative => (negative && !zero).then_some(true),
    };
    shown.map(|negative| if negative { Sign::Negative } else { Sign::Positive })
  }

  fn digits_of(&self, out: &mut Out, value: &Decimal, source: u8) {
    out.write_source(&self.decimal.format_unsigned(icu_decimal::Cow::Borrowed(&value.absolute)), part_kind, source);
  }

  fn compact_body(&self, out: &mut Out, compact: &CompactDecimalFormatter, value: &Decimal, exponent: i16, source: u8) {
    let mut significand = value.clone();
    significand.set_sign(Sign::None);
    let mut formatted = Out::default();
    match compact.format_with_exponent(&significand, exponent as u8) {
      Ok(text) => formatted.write(&text, part_kind),
      Err(_) => self.digits_of(&mut formatted, value, 0),
    }
    for (part, text) in formatted.pieces() {
      if part.kind == PART_LITERAL {
        out.push_around_word(PART_COMPACT, source, text);
      } else {
        out.push_source(part.kind, source, text);
      }
    }
  }

  fn exponent(&self, out: &mut Out, exponent: i16, source: u8) {
    out.push_source(PART_EXPONENT_SEPARATOR, source, "E");
    if exponent < 0 {
      out.push_source(PART_EXPONENT_MINUS_SIGN, source, "-");
    }
    let mut digits = Out::default();
    self.digits_of(&mut digits, &Decimal::from(exponent.unsigned_abs() as u32), 0);
    out.push_source(PART_EXPONENT_INTEGER, source, &digits.text);
  }

  fn body(&self, out: &mut Out, value: &Decimal, exponent: i16, source: u8) {
    match (&self.compact, self.opts.notation) {
      (Some(compact), Notation::Compact) if exponent > 0 => self.compact_body(out, compact, value, exponent, source),
      _ => self.digits_of(out, value, source),
    }
    if matches!(self.opts.notation, Notation::Scientific | Notation::Engineering) {
      self.exponent(out, exponent, source);
    }
  }

  pub fn format(&self, out: &mut Out, num: &Num, source: u8) {
    let (rounded, exponent) = match num {
      Num::Finite(d) => {
        let (value, exponent) = self.rounded(d);
        (Some(value), exponent)
      }
      _ => (None, 0),
    };
    let zero = match (&rounded, num) {
      (Some(value), _) => value.absolute.is_zero(),
      (None, Num::NaN) => true,
      _ => false,
    };
    let sign = match num {
      Num::NaN if self.opts.sign_display != SignDisplay::Always => None,
      _ => self.sign(num.negative(), zero),
    };
    let affixes = self.affixes(rounded.as_ref());
    let parenthesized = self.opts.accounting && self.opts.style == Style::Currency && sign == Some(Sign::Negative);
    match sign {
      _ if parenthesized => out.push_source(PART_LITERAL, source, "("),
      Some(Sign::Negative) => out.push_source(PART_MINUS_SIGN, source, "-"),
      Some(_) => out.push_source(PART_PLUS_SIGN, source, "+"),
      None => {}
    }
    out.copy_all(&affixes.prefix, source);
    match (num, &rounded) {
      (Num::NaN, _) => out.push_source(PART_NAN, source, "NaN"),
      (Num::Infinity(_), _) => out.push_source(PART_INFINITY, source, "∞"),
      (_, Some(value)) => self.body(out, value, exponent, source),
      _ => {}
    }
    out.copy_all(&affixes.suffix, source);
    if parenthesized {
      out.push_source(PART_LITERAL, source, ")");
    }
  }
}

struct Cached {
  locale: Vec<u8>,
  opts: u64,
  currency: u32,
  unit: Vec<u8>,
  formatter: NumberFormatter,
}

thread_local! {
  static LAST: RefCell<Option<Cached>> = const { RefCell::new(None) };
}

pub(crate) struct Request<'a> {
  pub locale: &'a [u8],
  pub opts: u64,
  pub currency: u32,
  pub unit: &'a [u8],
}

impl<'a> Request<'a> {
  pub fn plain(locale: &'a [u8], opts: u64) -> Request<'a> {
    Request { locale, opts, currency: 0, unit: &[] }
  }

  fn build(&self) -> Option<Cached> {
    let code = [(self.currency >> 16) as u8, (self.currency >> 8) as u8, self.currency as u8];
    let unit = core::str::from_utf8(self.unit).unwrap_or("");
    let formatter = NumberFormatter::new(locale_of(self.locale), NumOpts::unpack(self.opts), code, unit)?;
    Some(Cached { locale: self.locale.to_vec(), opts: self.opts, currency: self.currency, unit: self.unit.to_vec(), formatter })
  }

  pub fn with<R>(&self, run: impl FnOnce(&NumberFormatter) -> R) -> Option<R> {
    LAST.with(|slot| {
      let mut slot = slot.borrow_mut();
      let hit = matches!(&*slot, Some(c) if c.opts == self.opts && c.currency == self.currency && c.locale == self.locale && c.unit == self.unit);
      if !hit {
        *slot = Some(self.build()?);
      }
      slot.as_ref().map(|cached| run(&cached.formatter))
    })
  }
}

export! {
  fn ant_intl_number_format(locale: &[u8], opts: u64, currency: u32, unit: &[u8], value: &[u8]) -> *mut Out {
    let Some(num) = Num::parse(value) else {
      return core::ptr::null_mut();
    };
    Out::give(Request { locale, opts, currency, unit }.with(|formatter| {
      let mut out = Out::default();
      formatter.format(&mut out, &num, 0);
      formatter.digits.apply(&mut out);
      out
    }))
  }

  fn ant_intl_number_format_range(locale: &[u8], opts: u64, currency: u32, unit: &[u8], start: &[u8], end: &[u8]) -> *mut Out {
    let (Some(x), Some(y)) = (Num::parse(start), Num::parse(end)) else {
      return core::ptr::null_mut();
    };
    Out::give(Request { locale, opts, currency, unit }.with(|formatter| {
      let mut out = range::format_range(formatter, &x, &y);
      formatter.digits.apply(&mut out);
      out
    }))
  }
}
