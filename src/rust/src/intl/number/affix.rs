use super::options::{CurrencyDisplay, Style, UnitDisplay};
use super::NumberFormatter;
use crate::intl::out::*;
use crate::intl::IntlData;
use core::fmt::{self, Write};
use fixed_decimal::Decimal;
use icu_decimal::parts as decimal_parts;
use icu_experimental::dimension::provider::currency::essentials::{CurrencyEssentialsV1, PatternSelection, PlaceholderValue};
use icu_experimental::dimension::provider::currency::extended::CurrencyExtendedDataV1;
use icu_experimental::dimension::provider::currency::patterns::CurrencyPatternsDataV1;
use icu_experimental::dimension::provider::units::display_names::UnitsDisplayNamesV1;
use icu_locale_core::Locale;
use icu_plurals::PluralOperands;
use icu_provider::prelude::*;
use writeable::{Part, PartsWrite, Writeable};

struct Tagged<'a>(&'a str, Part);

impl Writeable for Tagged<'_> {
  fn write_to_parts<S: PartsWrite + ?Sized>(&self, sink: &mut S) -> fmt::Result {
    sink.with_part(self.1, |s| s.write_str(self.0))
  }
}

const AFFIX: Part = Part { category: "ant", value: "affix" };
const NUMBER_SLOT: Tagged<'static> = Tagged("0", decimal_parts::INTEGER);

pub(super) fn part_kind(part: Part) -> Option<u8> {
  match part.value.as_bytes() {
    b"affix" => Some(PART_AFFIX),
    b"compact" => Some(PART_COMPACT),
    _ => decimal_part(part),
  }
}

fn load<M: DataMarker>(locale: &Locale, attributes: &str) -> Option<DataPayload<M>>
where
  IntlData: DataProvider<M>,
{
  let locale = M::make_locale(locale.into());
  let attributes = DataMarkerAttributes::try_from_str(attributes).ok()?;
  let id = DataIdentifierBorrowed::for_marker_attributes_and_locale(attributes, &locale);
  DataProvider::<M>::load(&IntlData, DataRequest { id, ..Default::default() }).ok().map(|response| response.payload)
}

#[derive(Default)]
pub(super) struct Affixes {
  pub prefix: Out,
  pub suffix: Out,
}

impl Affixes {
  fn split(&mut self, pattern: &Out, kind: u8) {
    let mut target = &mut self.prefix;
    for (part, text) in pattern.pieces() {
      match part.kind {
        PART_INTEGER => target = &mut self.suffix,
        PART_AFFIX => target.push(kind, text),
        _ => target.push_around_word(kind, 0, text),
      }
    }
  }
}

fn per_abbreviation(unit: &str) -> Option<&'static str> {
  Some(match unit {
    "second" => "s",
    "minute" => "min",
    "hour" => "h",
    "day" => "d",
    "week" => "w",
    "month" => "m",
    "year" => "y",
    _ => return None,
  })
}

impl NumberFormatter {
  pub(super) fn affixes(&self, value: Option<&Decimal>) -> Affixes {
    let mut affixes = Affixes::default();
    let operands: PluralOperands = match value {
      Some(d) => (&d.absolute).into(),
      None => PluralOperands::from(2u32),
    };
    match self.opts.style {
      Style::Decimal => {}
      Style::Percent => affixes.suffix.push(PART_PERCENT_SIGN, "%"),
      Style::Currency if self.opts.currency_display == CurrencyDisplay::Name => self.currency_name(operands, &mut affixes),
      Style::Currency => self.currency_symbol(&mut affixes),
      Style::Unit => self.unit(operands, &mut affixes),
    }
    affixes
  }

  fn currency_code(&self) -> &str {
    core::str::from_utf8(&self.currency).unwrap_or("XXX")
  }

  fn currency_name(&self, operands: PluralOperands, affixes: &mut Affixes) {
    let code = self.currency_code();
    let (Some(patterns), Some(rules)) = (load::<CurrencyPatternsDataV1>(&self.locale, ""), self.rules.as_ref()) else {
      return;
    };
    let names = load::<CurrencyExtendedDataV1>(&self.locale, code);
    let name = names.as_ref().map(|n| n.get().display_names.get(operands, rules)).unwrap_or(code);
    let mut pattern = Out::default();
    pattern.write(&patterns.get().patterns.get(operands, rules).interpolate((&NUMBER_SLOT, Tagged(name, AFFIX))), part_kind);
    affixes.split(&pattern, PART_CURRENCY);
  }

  fn currency_symbol(&self, affixes: &mut Affixes) {
    let Some(essentials) = load::<CurrencyEssentialsV1>(&self.locale, "") else {
      return;
    };
    let essentials = essentials.get();
    let code = self.currency_code();
    let display = self.opts.currency_display;
    let narrow = display == CurrencyDisplay::NarrowSymbol;
    let key = tinystr::TinyAsciiStr::<3>::try_from_utf8(&self.currency).ok();
    let config = key.and_then(|k| essentials.pattern_config_map.get_copied(&k.to_unvalidated())).unwrap_or(essentials.default_pattern_config);
    let placeholder = if narrow { config.narrow_placeholder_value } else { config.short_placeholder_value };
    let symbol = match placeholder {
      Some(PlaceholderValue::Index(index)) if display != CurrencyDisplay::Code => essentials.placeholders.get(index.into()),
      _ => None,
    }
    .unwrap_or(code);
    let selection = if narrow { config.narrow_pattern_selection } else { config.short_pattern_selection };
    let letter_at_edge = symbol.chars().next_back().is_some_and(char::is_alphabetic) || symbol.chars().next().is_some_and(char::is_alphabetic);
    let pattern_data = match selection {
      PatternSelection::StandardAlphaNextToNumber => &*essentials.standard_alpha_next_to_number_pattern,
      PatternSelection::Standard if display == CurrencyDisplay::Code && letter_at_edge => &*essentials.standard_alpha_next_to_number_pattern,
      PatternSelection::Standard => &*essentials.standard_pattern,
    };
    let mut pattern = Out::default();
    pattern.write(&pattern_data.interpolate((&NUMBER_SLOT, Tagged(symbol, AFFIX))), part_kind);
    affixes.split(&pattern, PART_CURRENCY);
  }

  fn unit_pattern(&self, unit: &str, operands: PluralOperands) -> Option<Out> {
    let width = match self.opts.unit_display {
      UnitDisplay::Short => "short-",
      UnitDisplay::Narrow => "narrow-",
      UnitDisplay::Long => "long-",
    };
    let rules = self.rules.as_ref()?;
    let names = load::<UnitsDisplayNamesV1>(&self.locale, &format!("{width}{unit}"))?;
    let mut pattern = Out::default();
    pattern.write(&names.get().patterns.get(operands, rules).interpolate((&NUMBER_SLOT,)), part_kind);
    Some(pattern)
  }

  fn unit(&self, operands: PluralOperands, affixes: &mut Affixes) {
    let long = self.opts.unit_display == UnitDisplay::Long;
    if self.unit == "percent" {
      return self.percent_unit(long, affixes);
    }
    if let Some(pattern) = self.unit_pattern(&self.unit, operands) {
      return affixes.split(&pattern, PART_UNIT);
    }
    match self.unit.split_once("-per-") {
      Some((numerator, denominator)) => self.compound_unit(numerator, denominator, operands, long, affixes),
      None => {
        affixes.suffix.push(PART_LITERAL, " ");
        affixes.suffix.push(PART_UNIT, &self.unit);
      }
    }
  }

  fn percent_unit(&self, long: bool, affixes: &mut Affixes) {
    if long {
      affixes.suffix.push(PART_LITERAL, " ");
      affixes.suffix.push(PART_UNIT, "percent");
    } else {
      affixes.suffix.push(PART_UNIT, "%");
    }
  }

  fn compound_unit(&self, numerator: &str, denominator: &str, operands: PluralOperands, long: bool, affixes: &mut Affixes) {
    let mut head = Affixes::default();
    if let Some(pattern) = self.unit_pattern(numerator, operands) {
      head.split(&pattern, PART_UNIT);
    }
    let mut per = Affixes::default();
    match per_abbreviation(denominator).filter(|_| !long) {
      Some(short) => per.suffix.push(PART_UNIT, short),
      None => {
        if let Some(pattern) = self.unit_pattern(denominator, PluralOperands::from(1u32)) {
          per.split(&pattern, PART_UNIT);
        }
      }
    }
    let head_name = head.suffix.text.trim_start();
    let name = format!("{head_name}{}{}", if long { " per " } else { "/" }, per.suffix.text.trim());
    affixes.prefix.copy_all(&head.prefix, 0);
    affixes.suffix.push(PART_LITERAL, &head.suffix.text[..head.suffix.text.len() - head_name.len()]);
    affixes.suffix.push(PART_UNIT, &name);
  }
}
