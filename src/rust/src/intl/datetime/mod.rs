mod fast;
mod options;
mod pattern;
mod quirks;
mod range;

use super::digits::Digits;
use super::ffi::export;
use super::out::*;
use super::{locale_of, IntlData};
use core::cell::RefCell;
use icu_calendar::Gregorian;
use icu_datetime::fieldsets::enums::CompositeFieldSet;
use icu_datetime::pattern::{DateTimePattern, FixedCalendarDateTimeNames};
use icu_locale_core::Locale;
use icu_time::zone::iana::IanaParser;
use icu_time::TimeZone;
pub(crate) use options::Fields;
use options::{DtOpts, Zoned};
use pattern::{Pattern, Tok};
use writeable::{Part, TryWriteable};

type Names = FixedCalendarDateTimeNames<Gregorian, CompositeFieldSet>;

fn part_kind(part: Part) -> Option<u8> {
  let value = part.value.as_bytes();
  Some(match (value.len(), value.first().copied().unwrap_or(0)) {
    (3, b'e') => PART_ERA,
    (3, b'd') => PART_DAY,
    (4, b'y') => PART_YEAR,
    (4, b'h') => PART_HOUR,
    (5, b'm') => PART_MONTH,
    (6, b'm') => PART_MINUTE,
    (6, b's') => PART_SECOND,
    (7, b'w') => PART_WEEKDAY,
    (7, b'd') => PART_DECIMAL,
    (8, b'y') => PART_YEAR_NAME,
    (8, b'f') => PART_FRACTIONAL_SECOND,
    (9, b'd') => PART_DAY_PERIOD,
    (11, b'r') => PART_RELATED_YEAR,
    (12, b't') => PART_TIME_ZONE_NAME,
    _ => return None,
  })
}

fn load_names(locale: &Locale, toks: &[Tok]) -> Option<(DateTimePattern, Names)> {
  let pattern = DateTimePattern::try_from_pattern_str(&Pattern::render(toks)).ok()?;
  let mut names = Names::try_new_unstable(&IntlData, locale.into()).ok()?;
  names.load_for_pattern(&IntlData, &pattern).ok()?;
  Some((pattern, names))
}

fn parse_zone(zone: &[u8]) -> TimeZone {
  if zone.is_empty() {
    return TimeZone::UNKNOWN;
  }
  match IanaParser::try_new_unstable(&IntlData) {
    Ok(parser) => parser.as_borrowed().parse_from_utf8(zone),
    Err(_) => TimeZone::UNKNOWN,
  }
}

pub(crate) struct Prepared {
  pattern: Pattern,
  direct: Option<(DateTimePattern, Names)>,
  numeric: Option<fast::Numeric>,
}

pub(crate) struct Formatter {
  locale: Locale,
  digits: Digits,
  opts: DtOpts,
  zone: TimeZone,
  midnight_is_24: bool,
  pub(crate) numeric_allowed: bool,
  prepared: Option<Prepared>,
}

impl Formatter {
  pub(crate) fn new(locale: &[u8], opts: u64, zone: &[u8]) -> Formatter {
    let mut locale = locale_of(locale);
    let digits = Digits::take(&mut locale);
    let midnight_is_24 = quirks::take_h24(&mut locale);
    Formatter { locale, digits, opts: DtOpts::unpack(opts), zone: parse_zone(zone), midnight_is_24, numeric_allowed: true, prepared: None }
  }

  fn prepare(&mut self, sample: &Zoned) -> Option<&Prepared> {
    if self.prepared.is_none() {
      let pattern = pattern::select(&self.locale, &self.opts, sample)?;
      let simple = !self.midnight_is_24 && !pattern.is_empty() && !pattern.has("B");
      let direct = if simple { Some(load_names(&self.locale, &pattern.0)?) } else { None };
      let numeric = match &direct {
        Some((_, names)) if self.digits.is_latin() && self.numeric_allowed => fast::Numeric::compile(&pattern.0, names),
        _ => None,
      };
      self.prepared = Some(Prepared { pattern, direct, numeric });
    }
    self.prepared.as_ref()
  }

  fn numeric_for(&self, fields: &Fields) -> Option<&fast::Numeric> {
    self.prepared.as_ref()?.numeric.as_ref().filter(|_| quirks::DIRECT_YEARS.contains(&fields.year))
  }

  pub(crate) fn format(&mut self, out: &mut Out, fields: &Fields) -> Option<bool> {
    if self.prepared.is_none() {
      self.prepare(&fields.zoned(self.zone)?)?;
    }
    if let Some(numeric) = self.numeric_for(fields) {
      numeric.run(out, fields, 0);
      return Some(true);
    }
    let value = fields.zoned(self.zone)?;
    let prepared = self.prepared.as_ref()?;
    match &prepared.direct {
      Some((pattern, names)) => {
        let _ = names.with_pattern_unchecked(pattern).format(&value).try_write_to_parts(&mut out.sink(part_kind, 0));
      }
      None => self.write(out, &prepared.pattern.0, &value, 0)?,
    }
    Some(false)
  }

  fn write(&self, out: &mut Out, toks: &[Tok], value: &Zoned, source: u8) -> Option<()> {
    if toks.is_empty() {
      return Some(());
    }
    if let Some(at) = toks.iter().position(|t| t.is("B")) {
      let (hour, on_the_hour) = (value.time.hour.number(), value.time.minute.number() == 0 && value.time.second.number() == 0);
      self.write(out, &toks[..at], value, source)?;
      out.push_source(PART_DAY_PERIOD, source, quirks::flexible_day_period(hour, on_the_hour, matches!(toks[at], Tok::Field(_, 5))));
      return self.write(out, &toks[at + 1..], value, source);
    }
    let (pattern, names) = load_names(&self.locale, toks)?;
    let formatted = names.with_pattern_unchecked(&pattern).format(value);
    if !(self.midnight_is_24 && value.time.hour.number() == 0) {
      let _ = formatted.try_write_to_parts(&mut out.sink(part_kind, source));
      return Some(());
    }
    let mut piece = Out::default();
    let _ = formatted.try_write_to_parts(&mut piece.sink(part_kind, source));
    for (part, text) in piece.pieces() {
      out.push_source(part.kind, part.source, if part.kind == PART_HOUR { quirks::MIDNIGHT_AS_24 } else { text });
    }
    Some(())
  }

  fn is_tidy(&self, out: &Out) -> bool {
    self.digits.is_latin() && !quirks::has_narrow_space(&out.text) && !out.parts.iter().any(|p| p.kind == PART_DECIMAL)
  }

  pub(crate) fn tidy(&self, mut out: Out) -> Out {
    if self.is_tidy(&out) {
      return out;
    }
    self.digits.apply(&mut out);
    let mut tidied = Out::default();
    for (part, text) in out.pieces() {
      let kind = if part.kind == PART_DECIMAL { PART_LITERAL } else { part.kind };
      tidied.push_source(kind, part.source, &quirks::plain_spaces(text));
    }
    tidied
  }
}

struct Cached {
  locale: Vec<u8>,
  zone: Vec<u8>,
  opts: u64,
  formatter: Formatter,
}

thread_local! {
  static LAST: RefCell<Option<Cached>> = const { RefCell::new(None) };
  static HOUR_CYCLES: RefCell<Vec<(Vec<u8>, u8)>> = const { RefCell::new(Vec::new()) };
}

fn with_formatter<R>(locale: &[u8], opts: u64, zone: &[u8], run: impl FnOnce(&mut Formatter) -> R) -> R {
  LAST.with(|slot| {
    let mut slot = slot.borrow_mut();
    let cached = match &mut *slot {
      Some(cached) if cached.opts == opts && cached.locale == locale && cached.zone == zone => cached,
      slot => slot.insert(Cached { locale: locale.to_vec(), zone: zone.to_vec(), opts, formatter: Formatter::new(locale, opts, zone) }),
    };
    run(&mut cached.formatter)
  })
}

const HOUR_CYCLE_H11: u8 = 0;
const HOUR_CYCLE_H12: u8 = 1;
const HOUR_CYCLE_H23: u8 = 2;
const HOUR_CYCLE_H24: u8 = 3;
const HOUR_CYCLE_CACHE: usize = 8;

fn hour_cycle(tag: &[u8]) -> u8 {
  let midnight = Fields::from([2000, 1, 1, 0, 0, 0, 0, 0]);
  let letter = midnight.zoned(TimeZone::UNKNOWN).and_then(|sample| pattern::default_hour_letter(&locale_of(tag), &sample));
  match letter {
    Some('K') => HOUR_CYCLE_H11,
    Some('H') => HOUR_CYCLE_H23,
    Some('k') => HOUR_CYCLE_H24,
    _ => HOUR_CYCLE_H12,
  }
}

export! {
  fn ant_intl_datetime_format(locale: &[u8], opts: u64, fields: *const i32, zone: &[u8]) -> *mut Out {
    let fields = Fields::read(fields);
    with_formatter(locale, opts, zone, |formatter| {
      let out = &mut *scratch();
      match formatter.format(out, &fields) {
        None => core::ptr::null_mut(),
        Some(numeric) if numeric || formatter.is_tidy(out) => out as *mut Out,
        Some(_) => formatter.tidy(core::mem::take(out)).into_raw(),
      }
    })
  }

  fn ant_intl_datetime_format_range(locale: &[u8], opts: u64, start: *const i32, end: *const i32, zone: &[u8]) -> *mut Out {
    let (start, end) = (Fields::read(start), Fields::read(end));
    with_formatter(locale, opts, zone, |formatter| Out::give(range::format_range(formatter, start, end).map(|out| formatter.tidy(out))))
  }

  fn ant_intl_datetime_hour_cycle(locale: &[u8]) -> u8 {
    if let Some(cached) = HOUR_CYCLES.with(|cycles| cycles.borrow().iter().find(|(key, _)| key == locale).map(|(_, cycle)| *cycle)) {
      return cached;
    }
    let cycle = hour_cycle(locale);
    HOUR_CYCLES.with(|cycles| {
      let mut cycles = cycles.borrow_mut();
      if cycles.len() >= HOUR_CYCLE_CACHE {
        cycles.remove(0);
      }
      cycles.push((locale.to_vec(), cycle));
    });
    cycle
  }
}
