use super::out::Out;
use super::ffi::export;
use super::{locale_of, IntlData};
use icu_experimental::dimension::provider::currency::displayname::CurrencyDisplaynameV1;
use icu_experimental::dimension::provider::currency::essentials::{CurrencyEssentialsV1, PlaceholderValue};
use icu_experimental::displaynames::multi::{LocaleDisplayNamesFormatter, RegionDisplayNames, ScriptDisplayNames};
use icu_experimental::displaynames::{DisplayNamesOptions, Fallback, LanguageDisplay, Style};
use icu_locale_core::subtags::{Region, Script};
use icu_locale_core::Locale;
use icu_provider::prelude::*;

fn currency(locale: &Locale, style: u8, code: &str) -> Option<String> {
  if style == STYLE_LONG {
    let data_locale = CurrencyDisplaynameV1::make_locale(locale.into());
    let attributes = DataMarkerAttributes::try_from_str(code).ok()?;
    let request = DataRequest { id: DataIdentifierBorrowed::for_marker_attributes_and_locale(attributes, &data_locale), ..Default::default() };
    let payload = DataProvider::<CurrencyDisplaynameV1>::load(&IntlData, request).ok()?.payload;
    return Some(payload.get().display_name.to_string());
  }
  let data_locale = CurrencyEssentialsV1::make_locale(locale.into());
  let request = DataRequest { id: DataIdentifierBorrowed::for_locale(&data_locale), ..Default::default() };
  let payload = DataProvider::<CurrencyEssentialsV1>::load(&IntlData, request).ok()?.payload;
  let essentials = payload.get();
  let key = tinystr::TinyAsciiStr::<3>::try_from_str(code).ok()?;
  let config = essentials.pattern_config_map.get_copied(&key.to_unvalidated())?;
  let placeholder = if style == STYLE_NARROW { config.narrow_placeholder_value } else { config.short_placeholder_value };
  match placeholder {
    Some(PlaceholderValue::Index(index)) => essentials.placeholders.get(index.into()).map(str::to_owned),
    _ => None,
  }
}

const KIND_LANGUAGE: u8 = 0;
const KIND_REGION: u8 = 1;
const KIND_SCRIPT: u8 = 2;

const STYLE_NARROW: u8 = 0;
const STYLE_SHORT: u8 = 1;
const STYLE_LONG: u8 = 2;

fn language(locale: &Locale, options: DisplayNamesOptions, code: &[u8]) -> Option<String> {
  let target = Locale::try_from_utf8(code).ok()?;
  let name = LocaleDisplayNamesFormatter::try_new_unstable(&IntlData, locale.into(), options).ok()?.of(&target).into_owned();
  (name != target.to_string()).then_some(name)
}

fn region(locale: &Locale, options: DisplayNamesOptions, code: &[u8]) -> Option<String> {
  let region = Region::try_from_utf8(code).ok()?;
  RegionDisplayNames::try_new_unstable(&IntlData, locale.into(), options).ok()?.of(region).map(str::to_owned)
}

fn script(locale: &Locale, options: DisplayNamesOptions, code: &[u8]) -> Option<String> {
  let script = Script::try_from_utf8(code).ok()?;
  ScriptDisplayNames::try_new_unstable(&IntlData, locale.into(), options).ok()?.of(script).map(str::to_owned)
}

export! {
  fn ant_intl_display_name(locale: &[u8], kind: u8, style: u8, dialect: bool, code: &[u8]) -> *mut Out {
    let locale = locale_of(locale);
    let mut options = DisplayNamesOptions::default();
    options.style = Some(match style {
      STYLE_NARROW => Style::Narrow,
      STYLE_SHORT => Style::Short,
      _ => Style::Long,
    });
    options.fallback = Fallback::None;
    options.language_display = if dialect { LanguageDisplay::Dialect } else { LanguageDisplay::Standard };
    let name = match kind {
      KIND_LANGUAGE => language(&locale, options, code),
      KIND_REGION => region(&locale, options, code),
      KIND_SCRIPT => script(&locale, options, code),
      _ => core::str::from_utf8(code).ok().and_then(|code| currency(&locale, style, code)),
    };
    Out::give(name.map(Out::of_text))
  }

  fn ant_intl_currencies() -> *mut Out {
    let Ok(ids) = IterableDataProvider::<CurrencyDisplaynameV1>::iter_ids(&IntlData) else {
      return core::ptr::null_mut();
    };
    let mut codes: Vec<String> = ids.iter().map(|id| id.marker_attributes.as_str().to_ascii_uppercase()).filter(|code| code.len() == 3).collect();
    codes.sort();
    codes.dedup();
    Out::of_text(codes.join("\n")).into_raw()
  }
}
