use super::ffi::{export, lossy};
use super::out::Out;
use super::IntlData;
use icu_calendar::types::Weekday;
use icu_calendar::week::WeekInformation;
use icu_casemap::CaseMapper;
use icu_locale::{Direction, LocaleCanonicalizer, LocaleDirectionality, LocaleExpander};
use icu_locale_core::extensions::transform;
use icu_locale_core::extensions::unicode::{key, Key, Value};
use icu_locale_core::subtags::{Language, Region, Script, Variant, Variants};
use icu_locale_core::{LanguageIdentifier, Locale};

fn structurally_valid(tag: &[u8]) -> bool {
  if tag.is_empty() || !tag.is_ascii() || tag.contains(&b'_') {
    return false;
  }
  let lower = tag.to_ascii_lowercase();
  let subtags: Vec<&[u8]> = lower.split(|&b| b == b'-').collect();
  if subtags.iter().any(|s| s.is_empty() || s.len() > 8 || !s.iter().all(u8::is_ascii_alphanumeric)) {
    return false;
  }
  let first = subtags[0];
  if !(first.iter().all(u8::is_ascii_alphabetic) && (matches!(first.len(), 2 | 3) || matches!(first.len(), 5..=8))) {
    return false;
  }
  let mut variants: Vec<&[u8]> = Vec::new();
  let mut singletons: Vec<u8> = Vec::new();
  let mut index = 1;
  while index < subtags.len() && subtags[index].len() != 1 {
    let s = subtags[index];
    let is_variant = (s.len() >= 5) || (s.len() == 4 && s[0].is_ascii_digit());
    if is_variant {
      if variants.contains(&s) {
        return false;
      }
      variants.push(s);
    }
    index += 1;
  }
  while index < subtags.len() {
    let s = subtags[index];
    if s.len() == 1 {
      if s[0] == b'x' {
        return index + 1 < subtags.len();
      }
      if singletons.contains(&s[0]) || index + 1 >= subtags.len() || subtags[index + 1].len() == 1 {
        return false;
      }
      singletons.push(s[0]);
    }
    index += 1;
  }
  true
}

pub(crate) struct Tag {
  locale: Locale,
  long_language: Option<String>,
}

const PLACEHOLDER: &str = "qtz";

impl Tag {
  fn language(&self) -> String {
    self.long_language.clone().unwrap_or_else(|| self.locale.id.language.to_string())
  }

  fn render(&self, text: String) -> String {
    match &self.long_language {
      Some(language) => format!("{language}{}", &text[PLACEHOLDER.len()..]),
      None => text,
    }
  }

  fn text(&self) -> String {
    self.render(self.locale.to_string())
  }

  fn base(&self) -> String {
    self.render(self.locale.id.to_string())
  }
}

fn parse(tag: &[u8]) -> Option<Tag> {
  if !structurally_valid(tag) {
    return None;
  }
  let first = tag.split(|&b| b == b'-').next()?;
  if first.len() >= 5 {
    let mut swapped = PLACEHOLDER.as_bytes().to_vec();
    swapped.extend_from_slice(&tag[first.len()..]);
    let locale = Locale::try_from_utf8(&swapped).ok()?;
    let language = core::str::from_utf8(first).ok()?.to_ascii_lowercase();
    return Some(Tag { locale, long_language: Some(language) });
  }
  Locale::try_from_utf8(tag).ok().map(|locale| Tag { locale, long_language: None })
}

fn alias(key: &str, value: &str) -> Option<&'static str> {
  Some(match (key, value) {
    ("ca", "gregorian") => "gregory",
    ("ca", "islamicc") => "islamic-civil",
    ("ca", "ethiopic-amete-alem") => "ethioaa",
    ("kb" | "kc" | "kh" | "kk" | "kn", "yes") => "true",
    ("ks", "primary") => "level1",
    ("ks", "secondary") => "level2",
    ("ks", "tertiary") => "level3",
    ("ks", "quaternary") => "level4",
    ("ks", "quarternary") => "level4",
    ("ks", "identical") => "identic",
    ("ms", "imperial") => "uksystem",
    ("tz", "cnckg") => "cnsha",
    ("tz", "eire") => "iedub",
    ("tz", "est") => "papty",
    ("tz", "gmt0") => "gmt",
    ("tz", "uct") => "utc",
    ("tz", "zulu") => "utc",
    ("tz", "aqams") => "nzakl",
    ("tz", "cnhrb") => "cnsha",
    ("tz", "cnkhg") => "cnurc",
    ("tz", "cuba") => "cuhav",
    ("tz", "egypt") => "egcai",
    ("tz", "hongkong") => "hkhkg",
    ("tz", "iceland") => "isrey",
    ("tz", "iran") => "irthr",
    ("tz", "israel") => "jeruslm",
    ("tz", "jamaica") => "jmkin",
    ("tz", "japan") => "jptyo",
    ("tz", "libya") => "lytip",
    ("tz", "mst") => "usphx",
    ("tz", "navajo") => "usden",
    ("tz", "poland") => "plwaw",
    ("tz", "portugal") => "ptlis",
    ("tz", "prc") => "cnsha",
    ("tz", "roc") => "twtpe",
    ("tz", "rok") => "krsel",
    ("tz", "turkey") => "trist",
    ("tz", "utcw01") => "utcw01",
    _ => return None,
  })
}

fn posix_variant_to_keyword(locale: &mut Locale) {
  let (Ok(posix), Ok(value)) = ("posix".parse::<Variant>(), Value::try_from_str("posix")) else {
    return;
  };
  let keywords = &mut locale.extensions.unicode.keywords;
  if locale.id.variants.len() == 1 && locale.id.variants.contains(&posix) && !keywords.contains_key(&key!("va")) {
    locale.id.variants.clear();
    keywords.set(key!("va"), value);
  }
}

fn replace_keyword_aliases(locale: &mut Locale) {
  let keywords = &mut locale.extensions.unicode.keywords;
  let replacements: Vec<(Key, Value)> = keywords
    .iter()
    .filter_map(|(key, value)| {
      let replacement = alias(key.as_str(), &value.to_string())?;
      Some((*key, if replacement == "true" { Value::default() } else { Value::try_from_str(replacement).ok()? }))
    })
    .collect();
  for (key, value) in replacements {
    keywords.set(key, value);
  }
}

fn rename_transform_mechanism(locale: &mut Locale) {
  let fields = &mut locale.extensions.transform.fields;
  let (Ok(m0), Ok(renamed)) = ("m0".parse::<transform::Key>(), transform::Value::try_from_str("prprname")) else {
    return;
  };
  if fields.get(&m0).is_some_and(|value| value.to_string() == "names") {
    fields.set(m0, renamed);
  }
}

fn canonical(mut tag: Tag) -> Tag {
  if let Ok(canonicalizer) = LocaleCanonicalizer::try_new_extended_unstable(&IntlData) {
    canonicalizer.canonicalize(&mut tag.locale);
  }
  posix_variant_to_keyword(&mut tag.locale);
  replace_keyword_aliases(&mut tag.locale);
  rename_transform_mechanism(&mut tag.locale);
  tag
}

fn maximized(id: &LanguageIdentifier) -> LanguageIdentifier {
  let mut id = id.clone();
  if let Ok(expander) = LocaleExpander::try_new_extended_unstable(&IntlData) {
    expander.maximize(&mut id);
  }
  id
}

const KEYWORDS: [Key; 7] = [key!("ca"), key!("co"), key!("hc"), key!("kf"), key!("kn"), key!("nu"), key!("fw")];

const FIELD_LANGUAGE: u8 = 0;
const FIELD_SCRIPT: u8 = 1;
const FIELD_REGION: u8 = 2;
const FIELD_VARIANTS: u8 = 3;
const FIELD_BASE_NAME: u8 = 4;
const FIELD_FIRST_KEYWORD: u8 = 5;
const FIELD_LAST_KEYWORD: u8 = FIELD_FIRST_KEYWORD + KEYWORDS.len() as u8 - 1;
const FIELD_EFFECTIVE_REGION: u8 = FIELD_LAST_KEYWORD + 1;

const DIRECTION_LTR: u8 = 0;
const DIRECTION_RTL: u8 = 1;
const DIRECTION_UNKNOWN: u8 = 2;

const WEEKEND_SATURDAY_SUNDAY: u8 = 0b110_0000;
const SUNDAY: u8 = 7;

fn keyword(locale: &Locale, key: Key) -> Option<String> {
  locale.extensions.unicode.keywords.get(&key).map(|value| value.to_string())
}

fn effective_region(tag: &Tag) -> Option<String> {
  let from_subdivision = |key: Key| {
    let value = keyword(&tag.locale, key)?;
    (value.len() >= 2).then(|| value[..2].to_ascii_uppercase())
  };
  from_subdivision(key!("rg"))
    .or_else(|| tag.locale.id.region.map(|region| region.to_string()))
    .or_else(|| from_subdivision(key!("sd")))
    .or_else(|| maximized(&tag.locale.id).region.map(|region| region.to_string()))
}

fn set_long_language(tag: &mut Tag, value: &[u8]) -> bool {
  let (Ok(placeholder), Ok(language)) = (PLACEHOLDER.parse(), core::str::from_utf8(value)) else {
    return false;
  };
  tag.locale.id.language = placeholder;
  tag.long_language = Some(language.to_ascii_lowercase());
  true
}

fn set_variants(locale: &mut Locale, value: &[u8]) -> bool {
  let mut list: Vec<Variant> = Vec::new();
  for piece in value.split(|&b| b == b'-') {
    match Variant::try_from_utf8(piece) {
      Ok(variant) if !list.contains(&variant) => list.push(variant),
      _ => return false,
    }
  }
  list.sort();
  locale.id.variants = Variants::from_vec_unchecked(list);
  true
}

fn set(tag: &mut Tag, field: u8, value: &[u8]) -> bool {
  let locale = &mut tag.locale;
  match field {
    FIELD_LANGUAGE if (5..=8).contains(&value.len()) && value.iter().all(u8::is_ascii_alphabetic) => set_long_language(tag, value),
    FIELD_LANGUAGE => {
      tag.long_language = None;
      Language::try_from_utf8(value).map(|language| locale.id.language = language).is_ok()
    }
    FIELD_SCRIPT => Script::try_from_utf8(value).map(|script| locale.id.script = Some(script)).is_ok(),
    FIELD_REGION => Region::try_from_utf8(value).map(|region| locale.id.region = Some(region)).is_ok(),
    FIELD_VARIANTS => set_variants(locale, value),
    FIELD_FIRST_KEYWORD..=FIELD_LAST_KEYWORD => {
      let key = KEYWORDS[(field - FIELD_FIRST_KEYWORD) as usize];
      Value::try_from_utf8(value).map(|value| locale.extensions.unicode.keywords.set(key, value)).is_ok()
    }
    _ => false,
  }
}

fn weekday_number(day: Weekday) -> u8 {
  match day {
    Weekday::Monday => 1,
    Weekday::Tuesday => 2,
    Weekday::Wednesday => 3,
    Weekday::Thursday => 4,
    Weekday::Friday => 5,
    Weekday::Saturday => 6,
    Weekday::Sunday => SUNDAY,
  }
}

export! {
  fn ant_intl_locale_canonicalize(tag: &[u8]) -> *mut Out {
    Out::give(parse(tag).map(|tag| Out::of_text(canonical(tag).text())))
  }

  fn ant_intl_locale_maximize(tag: &[u8], minimize: bool) -> *mut Out {
    let Some(mut tag) = parse(tag) else {
      return core::ptr::null_mut();
    };
    if tag.long_language.is_none() {
      if let Ok(expander) = LocaleExpander::try_new_extended_unstable(&IntlData) {
        if minimize {
          expander.minimize(&mut tag.locale.id);
        } else {
          expander.maximize(&mut tag.locale.id);
        }
      }
    }
    Out::of_text(tag.text()).into_raw()
  }

  fn ant_intl_locale_get(tag: &[u8], field: u8) -> *mut Out {
    let Some(tag) = parse(tag) else {
      return core::ptr::null_mut();
    };
    let id = &tag.locale.id;
    let text = match field {
      FIELD_LANGUAGE => Some(tag.language()),
      FIELD_SCRIPT => id.script.map(|script| script.to_string()),
      FIELD_REGION => id.region.map(|region| region.to_string()),
      FIELD_VARIANTS => (!id.variants.is_empty()).then(|| id.variants.to_string()),
      FIELD_BASE_NAME => Some(tag.base()),
      FIELD_FIRST_KEYWORD..=FIELD_LAST_KEYWORD => keyword(&tag.locale, KEYWORDS[(field - FIELD_FIRST_KEYWORD) as usize]),
      FIELD_EFFECTIVE_REGION => effective_region(&tag),
      _ => None,
    };
    Out::give(text.map(Out::of_text))
  }

  fn ant_intl_locale_set(tag: &[u8], field: u8, value: &[u8], finish: bool) -> *mut Out {
    let Some(mut tag) = parse(tag) else {
      return core::ptr::null_mut();
    };
    if !set(&mut tag, field, value) {
      return core::ptr::null_mut();
    }
    Out::of_text(if finish { canonical(tag).text() } else { tag.text() }).into_raw()
  }

  fn ant_intl_locale_direction(tag: &[u8]) -> u8 {
    let (Some(tag), Ok(directionality)) = (parse(tag), LocaleDirectionality::try_new_extended_unstable(&IntlData)) else {
      return DIRECTION_UNKNOWN;
    };
    match directionality.get(&maximized(&tag.locale.id)) {
      Some(Direction::LeftToRight) => DIRECTION_LTR,
      Some(Direction::RightToLeft) => DIRECTION_RTL,
      _ => DIRECTION_UNKNOWN,
    }
  }

  fn ant_intl_locale_week(tag: &[u8], weekend: *mut u8) -> u8 {
    *weekend = WEEKEND_SATURDAY_SUNDAY;
    let Some(tag) = parse(tag) else {
      return SUNDAY;
    };
    let Ok(info) = WeekInformation::try_new_unstable(&IntlData, (&tag.locale).into()) else {
      return SUNDAY;
    };
    *weekend = info.weekend().fold(0, |mask, day| mask | (1 << (weekday_number(day) - 1)));
    weekday_number(info.first_weekday)
  }

  fn ant_intl_case_map(tag: &[u8], upper: bool, text: &[u8]) -> *mut Out {
    let (Some(tag), Ok(mapper)) = (parse(tag), CaseMapper::try_new_unstable(&IntlData)) else {
      return core::ptr::null_mut();
    };
    let (text, mapper, id) = (lossy(text), mapper.as_borrowed(), &tag.locale.id);
    let mapped = if upper { mapper.uppercase_to_string(&text, id) } else { mapper.lowercase_to_string(&text, id) };
    Out::of_text(mapped).into_raw()
  }
}
