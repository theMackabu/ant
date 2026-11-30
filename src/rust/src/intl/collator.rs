use super::ffi::export;
use super::{locale_of, IntlData};
use core::cell::RefCell;
use core::cmp::Ordering;
use icu_collator::options::{AlternateHandling, CaseLevel, CollatorOptions, Strength};
use icu_collator::Collator;

const SENSITIVITY_MASK: u32 = 3;
const IGNORE_PUNCTUATION: u32 = 4;
pub(crate) const ASCII: usize = 128;

struct Cached {
  locale: Vec<u8>,
  opts: u32,
  collator: Collator,
}

thread_local! {
  static LAST: RefCell<Option<Cached>> = const { RefCell::new(None) };
}

pub(crate) fn build(locale: &[u8], opts: u32) -> Option<Collator> {
  let mut options = CollatorOptions::default();
  let (strength, case_level) = match opts & SENSITIVITY_MASK {
    0 => (Strength::Primary, CaseLevel::Off),
    1 => (Strength::Secondary, CaseLevel::Off),
    2 => (Strength::Primary, CaseLevel::On),
    _ => (Strength::Tertiary, CaseLevel::Off),
  };
  options.strength = Some(strength);
  options.case_level = Some(case_level);
  if opts & IGNORE_PUNCTUATION != 0 {
    options.alternate_handling = Some(AlternateHandling::Shifted);
  }
  Collator::try_new_unstable(&IntlData, (&locale_of(locale)).into(), options).ok()
}

pub(crate) fn ascii_ranks() -> Option<[u8; ASCII]> {
  let primary = build(b"en", 0)?;
  let primary = primary.as_borrowed();
  let mut printable: Vec<u8> = (0x20u8..0x7F).collect();
  printable.sort_by(|a, b| primary.compare_utf8(&[*a], &[*b]));
  let mut ranks = [0u8; ASCII];
  let mut rank = 1u8;
  for (index, c) in printable.iter().enumerate() {
    if index > 0 && primary.compare_utf8(&[printable[index - 1]], &[*c]) != Ordering::Equal {
      rank += 1;
    }
    ranks[*c as usize] = rank;
  }
  Some(ranks)
}

export! {
  fn ant_intl_collator_compare(locale: &[u8], opts: u32, left: &[u8], right: &[u8]) -> i32 {
    LAST.with(|slot| {
      let mut slot = slot.borrow_mut();
      let hit = matches!(&*slot, Some(cached) if cached.opts == opts && cached.locale == locale);
      if !hit {
        *slot = build(locale, opts).map(|collator| Cached { locale: locale.to_vec(), opts, collator });
      }
      match &*slot {
        Some(cached) => cached.collator.as_borrowed().compare_utf8(left, right) as i32,
        None => left.cmp(right) as i32,
      }
    })
  }

  fn ant_intl_collator_ascii_ranks(ranks: *mut u8) -> bool {
    let target = core::slice::from_raw_parts_mut(ranks, ASCII);
    let ranks = ascii_ranks();
    target.copy_from_slice(&ranks.unwrap_or([0; ASCII]));
    ranks.is_some()
  }
}
