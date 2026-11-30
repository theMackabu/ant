use super::ffi::export;
use super::number::{Num, Request};
use super::out::Out;
use super::{locale_of, IntlData};
use icu_plurals::{PluralCategory, PluralRuleType, PluralRules, PluralRulesWithRanges};

fn code(category: PluralCategory) -> u8 {
  match category {
    PluralCategory::Zero => 0,
    PluralCategory::One => 1,
    PluralCategory::Two => 2,
    PluralCategory::Few => 3,
    PluralCategory::Many => 4,
    PluralCategory::Other => 5,
  }
}

const OTHER: u8 = 5;

fn rule_type(ordinal: bool) -> PluralRuleType {
  if ordinal {
    PluralRuleType::Ordinal
  } else {
    PluralRuleType::Cardinal
  }
}

export! {
  fn ant_intl_plural_select(locale: &[u8], opts: u64, ordinal: bool, value: &[u8]) -> u8 {
    let Some(num) = Num::parse(value) else {
      return OTHER;
    };
    let select = Request::plain(locale, opts).with(|formatter| {
      let operands = formatter.operands(&num)?;
      let rules = PluralRules::try_new_unstable(&IntlData, (&formatter.locale).into(), rule_type(ordinal).into()).ok()?;
      Some(code(rules.category_for(operands)))
    });
    select.flatten().unwrap_or(OTHER)
  }

  fn ant_intl_plural_select_range(locale: &[u8], opts: u64, ordinal: bool, start: &[u8], end: &[u8]) -> u8 {
    let (Some(x), Some(y)) = (Num::parse(start), Num::parse(end)) else {
      return OTHER;
    };
    let select = Request::plain(locale, opts).with(|formatter| {
      let rules = PluralRulesWithRanges::try_new_unstable(&IntlData, (&formatter.locale).into(), rule_type(ordinal).into()).ok()?;
      let category = |num: &Num| formatter.operands(num).map_or(PluralCategory::Other, |operands| rules.rules().category_for(operands));
      let formatted = |num: &Num| {
        let mut out = Out::default();
        formatter.format(&mut out, num, 0);
        out.text
      };
      let (start, end) = (category(&x), category(&y));
      Some(code(if formatted(&x) == formatted(&y) { start } else { rules.resolve_range(start, end) }))
    });
    select.flatten().unwrap_or(OTHER)
  }

  fn ant_intl_plural_categories(locale: &[u8], ordinal: bool) -> u8 {
    match PluralRules::try_new_unstable(&IntlData, (&locale_of(locale)).into(), rule_type(ordinal).into()) {
      Ok(rules) => rules.categories().fold(0, |mask, category| mask | (1 << code(category))),
      Err(_) => 1 << OTHER,
    }
  }
}
