use crate::intl::bits::{coded, Bits};
use calendrical_calculations::rata_die::RataDie;
use icu_calendar::{Date, Gregorian};
use icu_time::zone::{models, UtcOffset};
use icu_time::{DateTime, Time, TimeZone, TimeZoneInfo, ZonedDateTime};

pub(super) type Zoned = ZonedDateTime<Gregorian, TimeZoneInfo<models::AtTime>>;

coded! {
  enum Text { None, Narrow, Short, Long }
  enum Numeric { None, Numeric, TwoDigit }
  enum Month { None, Numeric, TwoDigit, Narrow, Short, Long }
  enum ZoneName { None, Short, Long, ShortOffset, LongOffset, ShortGeneric, LongGeneric }
  enum Style { None, Full, Long, Medium, Short }
}

impl Text {
  pub fn shown(self) -> bool {
    self != Text::None
  }

  pub fn letters(self, short: usize) -> usize {
    match self {
      Text::Narrow => 5,
      Text::Short => short,
      _ => 4,
    }
  }
}

impl Numeric {
  pub fn shown(self) -> bool {
    self != Numeric::None
  }

  pub fn letters(self) -> usize {
    self as usize
  }
}

#[derive(Clone, Copy)]
pub(super) struct DtOpts {
  pub weekday: Text,
  pub era: Text,
  pub year: Numeric,
  pub month: Month,
  pub day: Numeric,
  pub day_period: Text,
  pub hour: Numeric,
  pub minute: Numeric,
  pub second: Numeric,
  pub fraction: u8,
  pub zone: ZoneName,
  pub date_style: Style,
  pub time_style: Style,
}

impl DtOpts {
  pub fn unpack(packed: u64) -> DtOpts {
    let mut bits = Bits::new(packed);
    let opts = DtOpts {
      weekday: Text::from_code(bits.take(2)),
      era: Text::from_code(bits.take(2)),
      year: Numeric::from_code(bits.take(2)),
      month: Month::from_code(bits.take(3)),
      day: Numeric::from_code(bits.take(2)),
      day_period: Text::from_code(bits.take(2)),
      hour: Numeric::from_code(bits.take(2)),
      minute: Numeric::from_code(bits.take(2)),
      second: Numeric::from_code(bits.take(2)),
      fraction: bits.take(2),
      zone: ZoneName::from_code(bits.take(3)),
      date_style: Style::None,
      time_style: Style::None,
    };
    bits.skip(2);
    DtOpts { date_style: Style::from_code(bits.take(3)), time_style: Style::from_code(bits.take(3)), ..opts }
  }

  pub fn numeric_date(with_year: bool) -> DtOpts {
    DtOpts {
      weekday: Text::None,
      era: Text::None,
      year: if with_year { Numeric::Numeric } else { Numeric::None },
      month: Month::Numeric,
      day: Numeric::Numeric,
      day_period: Text::None,
      hour: Numeric::None,
      minute: Numeric::None,
      second: Numeric::None,
      fraction: 0,
      zone: ZoneName::None,
      date_style: Style::None,
      time_style: Style::None,
    }
  }

  pub fn styled(&self) -> bool {
    self.date_style != Style::None || self.time_style != Style::None
  }
}

#[derive(Clone, Copy, PartialEq)]
pub(crate) struct Fields {
  pub year: i32,
  pub month: u8,
  pub day: u8,
  pub hour: u8,
  pub minute: u8,
  pub second: u8,
  pub millisecond: u16,
  pub offset: i32,
}

impl Fields {
  pub const COUNT: usize = 8;

  pub unsafe fn read(raw: *const i32) -> Fields {
    Fields::from(*(raw as *const [i32; Fields::COUNT]))
  }

  pub fn date(&self) -> (i32, u8, u8) {
    (self.year, self.month, self.day)
  }

  fn rata_die(&self) -> i64 {
    let (y, m, d) = (self.year as i64 - (self.month <= 2) as i64, self.month as i64, self.day as i64);
    let era = y.div_euclid(400);
    let yoe = y.rem_euclid(400);
    let doy = (153 * (if m > 2 { m - 3 } else { m + 9 }) + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe - 719468 + 719163
  }

  pub fn zoned(&self, id: TimeZone) -> Option<Zoned> {
    let date = Date::from_rata_die(RataDie::new(self.rata_die()), Gregorian);
    let time = Time::try_new(self.hour, self.minute, self.second, self.millisecond as u32 * 1_000_000).ok()?;
    let zone = id.with_offset(UtcOffset::try_from_seconds(self.offset).ok()).at_date_time(DateTime { date, time });
    Some(ZonedDateTime { date, time, zone })
  }
}

impl From<[i32; Fields::COUNT]> for Fields {
  fn from(raw: [i32; Fields::COUNT]) -> Fields {
    let [year, month, day, hour, minute, second, millisecond, offset] = raw;
    Fields { year, month: month as u8, day: day as u8, hour: hour as u8, minute: minute as u8, second: second as u8, millisecond: millisecond as u16, offset }
  }
}
