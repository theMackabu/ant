use super::options::{DtOpts, Month, Numeric, Style, Text, ZoneName, Zoned};
use crate::intl::IntlData;
use icu_calendar::Gregorian;
use icu_datetime::fieldsets::builder::{DateFields, FieldSetBuilder, ZoneStyle};
use icu_datetime::fieldsets::enums::CompositeFieldSet;
use icu_datetime::options::{Length, SubsecondDigits, TimePrecision};
use icu_datetime::FixedCalendarDateTimeFormatter;
use icu_locale_core::Locale;
use writeable::Writeable;

pub(super) const YEAR: &str = "yYu";
pub(super) const MONTH: &str = "ML";
pub(super) const WEEKDAY: &str = "Eec";
pub(super) const HOUR: &str = "hHKk";
pub(super) const DATE: &str = "GyYuUrQqMLlwWdDFgEec";
pub(super) const TIME: &str = "abBhHKkjJCmsSA";

#[derive(Clone, PartialEq)]
pub(super) enum Tok {
  Field(char, usize),
  Lit(String),
}

impl Tok {
  fn lit(text: &str) -> Tok {
    Tok::Lit(text.into())
  }

  pub fn is(&self, letters: &str) -> bool {
    matches!(self, Tok::Field(letter, _) if letters.contains(*letter))
  }

  fn is_lit(tok: Option<&Tok>) -> bool {
    matches!(tok, Some(Tok::Lit(_)))
  }
}

#[derive(Clone, Default, PartialEq)]
pub(super) struct Pattern(pub Vec<Tok>);

impl Pattern {
  pub fn parse(text: &str) -> Pattern {
    let mut toks: Vec<Tok> = Vec::new();
    let mut chars = text.chars().peekable();
    let mut quoted = false;
    let push_lit = |toks: &mut Vec<Tok>, c: char| match toks.last_mut() {
      Some(Tok::Lit(text)) => text.push(c),
      _ => toks.push(Tok::Lit(c.to_string())),
    };
    while let Some(c) = chars.next() {
      if c == '\'' {
        if chars.peek() == Some(&'\'') {
          chars.next();
          push_lit(&mut toks, '\'');
        } else {
          quoted = !quoted;
        }
      } else if !quoted && c.is_ascii_alphabetic() {
        match toks.last_mut() {
          Some(Tok::Field(letter, count)) if *letter == c => *count += 1,
          _ => toks.push(Tok::Field(c, 1)),
        }
      } else {
        push_lit(&mut toks, c);
      }
    }
    Pattern(toks)
  }

  pub fn render(toks: &[Tok]) -> String {
    let mut out = String::new();
    for tok in toks {
      match tok {
        Tok::Field(letter, count) => out.extend(core::iter::repeat_n(*letter, *count)),
        Tok::Lit(text) if text.chars().any(|c| c.is_ascii_alphabetic() || c == '\'') => {
          out.push('\'');
          out.push_str(&text.replace('\'', "''"));
          out.push('\'');
        }
        Tok::Lit(text) => out.push_str(text),
      }
    }
    out
  }

  pub fn find(&self, letters: &str) -> Option<usize> {
    self.0.iter().position(|t| t.is(letters))
  }

  pub fn find_last(&self, letters: &str) -> Option<usize> {
    self.0.iter().rposition(|t| t.is(letters))
  }

  pub fn has(&self, letters: &str) -> bool {
    self.find(letters).is_some()
  }

  pub fn is_empty(&self) -> bool {
    self.0.is_empty()
  }

  pub fn remove(&mut self, letters: &str) {
    let toks = &mut self.0;
    while let Some(index) = toks.iter().position(|t| t.is(letters)) {
      toks.remove(index);
      if index > 0 && Tok::is_lit(toks.get(index - 1)) {
        if Tok::is_lit(toks.get(index)) || index == toks.len() {
          toks.remove(index - 1);
        }
      } else if index == 0 && Tok::is_lit(toks.first()) {
        toks.remove(0);
      }
    }
  }

  fn set_width(&mut self, letters: &str, width: impl Fn(usize) -> usize) {
    for tok in self.0.iter_mut() {
      if let Tok::Field(letter, count) = tok {
        if letters.contains(*letter) {
          *count = width(*count);
        }
      }
    }
  }

  fn insert_after(&mut self, at: usize, separator: &str, field: Tok) {
    self.0.insert(at, field);
    self.0.insert(at, Tok::lit(separator));
  }

  fn append(&mut self, separator: &str, field: Tok) {
    if !self.is_empty() {
      self.0.push(Tok::lit(separator));
    }
    self.0.push(field);
  }
}

fn from_field_set(locale: &Locale, builder: FieldSetBuilder, sample: &Zoned) -> Option<Pattern> {
  let set: CompositeFieldSet = builder.build_composite().ok()?;
  let formatter = FixedCalendarDateTimeFormatter::<Gregorian, CompositeFieldSet>::try_new_unstable(&IntlData, locale.into(), set).ok()?;
  Some(Pattern::parse(&formatter.format(sample).pattern().write_to_string()))
}

pub(super) fn default_hour_letter(locale: &Locale, sample: &Zoned) -> Option<char> {
  let mut builder = FieldSetBuilder::new();
  builder.time_precision = Some(TimePrecision::Minute);
  let pattern = from_field_set(locale, builder, sample)?;
  pattern.0.iter().find_map(|tok| match tok {
    Tok::Field(letter, _) if HOUR.contains(*letter) => Some(*letter),
    _ => None,
  })
}

pub(super) fn select(locale: &Locale, o: &DtOpts, sample: &Zoned) -> Option<Pattern> {
  if o.styled() {
    styled(locale, o, sample)
  } else {
    components(locale, o, sample)
  }
}

fn styled(locale: &Locale, o: &DtOpts, sample: &Zoned) -> Option<Pattern> {
  let mut builder = FieldSetBuilder::new();
  builder.length = Some(match o.date_style {
    Style::Full | Style::Long => Length::Long,
    Style::Short => Length::Short,
    Style::Medium | Style::None => Length::Medium,
  });
  if o.date_style != Style::None {
    builder.date_fields = Some(if o.date_style == Style::Full { DateFields::YMDE } else { DateFields::YMD });
  }
  if o.time_style != Style::None {
    builder.time_precision = Some(if o.time_style == Style::Short { TimePrecision::Minute } else { TimePrecision::Second });
    builder.zone_style = match o.time_style {
      Style::Full => Some(ZoneStyle::SpecificLong),
      Style::Long => Some(ZoneStyle::SpecificShort),
      _ => None,
    };
  }
  let mut pattern = from_field_set(locale, builder, sample)?;
  pattern.remove("G");
  if o.date_style == Style::Short {
    pattern.set_width(YEAR, |_| 2);
  }
  Some(pattern)
}

fn date_fields(o: &DtOpts) -> (Option<DateFields>, &'static str) {
  match (o.year.shown(), o.month != Month::None, o.day.shown(), o.weekday.shown()) {
    (false, false, false, false) => (None, ""),
    (true, false, false, false) => (Some(DateFields::Y), ""),
    (false, true, false, false) => (Some(DateFields::M), ""),
    (true, true, false, false) => (Some(DateFields::YM), ""),
    (false, false, true, false) => (Some(DateFields::D), ""),
    (true, false, true, false) => (Some(DateFields::YMD), MONTH),
    (false, true, true, false) => (Some(DateFields::MD), ""),
    (true, true, true, false) => (Some(DateFields::YMD), ""),
    (false, false, false, true) => (Some(DateFields::E), ""),
    (true, false, false, true) => (Some(DateFields::YMDE), "MLd"),
    (false, true, false, true) => (Some(DateFields::MDE), "d"),
    (true, true, false, true) => (Some(DateFields::YMDE), "d"),
    (false, false, true, true) => (Some(DateFields::DE), ""),
    (true, false, true, true) => (Some(DateFields::YMDE), MONTH),
    (false, true, true, true) => (Some(DateFields::MDE), ""),
    (true, true, true, true) => (Some(DateFields::YMDE), ""),
  }
}

fn length(o: &DtOpts) -> Length {
  match (o.month, o.weekday) {
    (Month::Long, _) => Length::Long,
    (Month::Narrow | Month::Short, _) => Length::Medium,
    (Month::None, Text::Long) => Length::Long,
    (Month::None, Text::Narrow | Text::Short) => Length::Medium,
    _ => Length::Short,
  }
}

fn time_precision(o: &DtOpts) -> Option<TimePrecision> {
  if !o.hour.shown() {
    return None;
  }
  Some(match (o.second.shown(), o.fraction) {
    (true, 1) => TimePrecision::Subsecond(SubsecondDigits::S1),
    (true, 2) => TimePrecision::Subsecond(SubsecondDigits::S2),
    (true, 3) => TimePrecision::Subsecond(SubsecondDigits::S3),
    (true, _) => TimePrecision::Second,
    (false, _) if o.minute.shown() => TimePrecision::Minute,
    (false, _) => TimePrecision::Hour,
  })
}

fn base(locale: &Locale, o: &DtOpts, sample: &Zoned) -> Option<(Pattern, &'static str)> {
  let (fields, unwanted) = date_fields(o);
  let precision = time_precision(o);
  if fields.is_none() && precision.is_none() {
    return Some((Pattern::default(), unwanted));
  }
  let build = |date: Option<DateFields>, time: Option<TimePrecision>| {
    let mut builder = FieldSetBuilder::new();
    builder.length = Some(length(o));
    builder.date_fields = date;
    builder.time_precision = time;
    from_field_set(locale, builder, sample)
  };
  if let Some(pattern) = build(fields, precision) {
    return Some((pattern, unwanted));
  }
  let mut joined = build(fields, None)?;
  joined.0.push(Tok::lit(", "));
  joined.0.extend(build(None, precision)?.0);
  Some((joined, unwanted))
}

fn components(locale: &Locale, o: &DtOpts, sample: &Zoned) -> Option<Pattern> {
  let (mut pattern, unwanted) = base(locale, o, sample)?;
  pattern.remove(unwanted);
  if !o.era.shown() {
    pattern.remove("G");
  }
  set_widths(&mut pattern, o);
  if o.hour.shown() {
    add_fraction_without_seconds(&mut pattern, o);
  } else {
    add_time_without_hour(&mut pattern, o);
  }
  add_era(&mut pattern, o);
  add_day_period(&mut pattern, o);
  add_zone(&mut pattern, o);
  Some(pattern)
}

fn set_widths(pattern: &mut Pattern, o: &DtOpts) {
  pattern.set_width(YEAR, |_| if o.year == Numeric::TwoDigit { 2 } else { 1 });
  pattern.set_width(MONTH, |count| match o.month {
    Month::Numeric => count.min(2),
    Month::TwoDigit => 2,
    Month::Narrow => 5,
    Month::Short => 3,
    Month::Long | Month::None => 4,
  });
  pattern.set_width("d", |count| if o.day == Numeric::TwoDigit { 2 } else { count });
  pattern.set_width(WEEKDAY, |_| o.weekday.letters(3));
  pattern.set_width(HOUR, |count| count.max(o.hour.letters()));
}

fn add_time_without_hour(pattern: &mut Pattern, o: &DtOpts) {
  let mut time = Pattern::default();
  if o.minute.shown() {
    time.0.push(Tok::Field('m', if o.second.shown() { 2 } else { o.minute.letters() }));
  }
  if o.second.shown() {
    time.append(":", Tok::Field('s', if o.minute.shown() { 2 } else { o.second.letters() }));
  }
  if o.fraction != 0 {
    time.append(".", Tok::Field('S', o.fraction as usize));
  }
  if time.is_empty() {
    return;
  }
  if !pattern.is_empty() {
    pattern.0.push(Tok::lit(", "));
  }
  pattern.0.extend(time.0);
}

fn add_fraction_without_seconds(pattern: &mut Pattern, o: &DtOpts) {
  if o.fraction == 0 || o.second.shown() {
    return;
  }
  let at = pattern.find_last("hHKkm").map_or(pattern.0.len(), |i| i + 1);
  pattern.insert_after(at, ".", Tok::Field('S', o.fraction as usize));
}

fn add_era(pattern: &mut Pattern, o: &DtOpts) {
  if !o.era.shown() {
    return;
  }
  let width = o.era.letters(1);
  if pattern.has("G") {
    return pattern.set_width("G", |_| width);
  }
  let at = pattern.find(YEAR).or_else(|| pattern.find_last(DATE)).map_or(0, |i| i + 1);
  pattern.0.insert(at, Tok::Field('G', width));
  if at > 0 {
    pattern.0.insert(at, Tok::lit(" "));
  } else if pattern.0.len() > 1 {
    pattern.0.insert(1, Tok::lit(" "));
  }
}

fn add_day_period(pattern: &mut Pattern, o: &DtOpts) {
  if !o.day_period.shown() {
    return;
  }
  let field = Tok::Field('B', o.day_period.letters(1));
  if let Some(at) = pattern.find("ab") {
    pattern.0[at] = field;
    if at > 0 && matches!(&pattern.0[at - 1], Tok::Lit(text) if text.chars().all(char::is_whitespace)) {
      pattern.0[at - 1] = Tok::lit(" ");
    }
    return;
  }
  match pattern.find_last("hHKkmsS") {
    Some(last) => pattern.insert_after(last + 1, " ", field),
    None => pattern.append(", ", field),
  }
}

fn add_zone(pattern: &mut Pattern, o: &DtOpts) {
  let field = match o.zone {
    ZoneName::None => return,
    ZoneName::Short => Tok::Field('z', 1),
    ZoneName::Long => Tok::Field('z', 4),
    ZoneName::ShortOffset => Tok::Field('O', 1),
    ZoneName::LongOffset => Tok::Field('O', 4),
    ZoneName::ShortGeneric => Tok::Field('v', 1),
    ZoneName::LongGeneric => Tok::Field('v', 4),
  };
  pattern.append(if pattern.has(TIME) { " " } else { ", " }, field);
}
