use super::ffi::{bytes, export, lossy};
use super::out::{Out, PART_ELEMENT, PART_LITERAL};
use super::{locale_of, IntlData};
use icu_list::options::{ListFormatterOptions, ListLength};
use icu_list::{parts, ListFormatter};
use writeable::Part;

const KIND_CONJUNCTION: u8 = 0;
const KIND_DISJUNCTION: u8 = 1;

const STYLE_LONG: u8 = 0;
const STYLE_SHORT: u8 = 1;

fn part_kind(part: Part) -> Option<u8> {
  if part == parts::ELEMENT {
    Some(PART_ELEMENT)
  } else if part == parts::LITERAL {
    Some(PART_LITERAL)
  } else {
    None
  }
}

fn formatter(locale: &[u8], kind: u8, style: u8) -> Option<ListFormatter> {
  let options = ListFormatterOptions::default().with_length(match style {
    STYLE_LONG => ListLength::Wide,
    STYLE_SHORT => ListLength::Short,
    _ => ListLength::Narrow,
  });
  let prefs = (&locale_of(locale)).into();
  match kind {
    KIND_CONJUNCTION => ListFormatter::try_new_and_unstable(&IntlData, prefs, options),
    KIND_DISJUNCTION => ListFormatter::try_new_or_unstable(&IntlData, prefs, options),
    _ => ListFormatter::try_new_unit_unstable(&IntlData, prefs, options),
  }
  .ok()
}

export! {
  fn ant_intl_list_format(locale: &[u8], kind: u8, style: u8, items: *const *const u8, lens: *const usize, count: usize) -> *mut Out {
    let Some(formatter) = formatter(locale, kind, style) else {
      return core::ptr::null_mut();
    };
    let items: Vec<_> = (0..count).map(|i| lossy(bytes(*items.add(i), *lens.add(i)))).collect();
    let mut out = Out::default();
    out.write(&formatter.format(items.iter().map(|item| &**item)), part_kind);
    out.into_raw()
  }
}
