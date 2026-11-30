use icu_locale_core::extensions::unicode::{key, Value};
use icu_locale_core::Locale;
use std::borrow::Cow;

pub(super) const RANGE_SEPARATOR: &str = "\u{2009}–\u{2009}";
pub(super) const DIRECT_YEARS: core::ops::RangeInclusive<i32> = 1..=9999;

const NARROW_NO_BREAK_SPACE: char = '\u{202f}';

pub(super) fn has_narrow_space(text: &str) -> bool {
  text.contains(NARROW_NO_BREAK_SPACE)
}

pub(super) fn plain_spaces(text: &str) -> Cow<'_, str> {
  if has_narrow_space(text) {
    Cow::Owned(text.replace(NARROW_NO_BREAK_SPACE, " "))
  } else {
    Cow::Borrowed(text)
  }
}

pub(super) fn take_h24(locale: &mut Locale) -> bool {
  let keywords = &mut locale.extensions.unicode.keywords;
  let h24 = keywords.get(&key!("hc")).is_some_and(|value| value.to_string() == "h24");
  if h24 {
    if let Ok(h23) = Value::try_from_str("h23") {
      keywords.set(key!("hc"), h23);
    }
  }
  h24
}

pub(super) const MIDNIGHT_AS_24: &str = "24";

pub(super) fn flexible_day_period(hour: u8, on_the_hour: bool, narrow: bool) -> &'static str {
  match hour {
    12 if on_the_hour && narrow => "n",
    12 if on_the_hour => "noon",
    6..=11 => "in the morning",
    12..=17 => "in the afternoon",
    18..=20 => "in the evening",
    _ => "at night",
  }
}
