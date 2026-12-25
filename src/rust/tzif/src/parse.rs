use crate::data::{posix::*, time::Seconds, tzif::*};
use crate::Error;

const HOUR: i64 = 3600;
const MIN_TRANSITION_TIME: i64 = -(1 << 59);
const MIN_LEAP_SECOND_GAP: i64 = 2_419_199;

fn ensure(condition: bool) -> Result<(), Error> {
  condition.then_some(()).ok_or(Error)
}

struct Reader<'a>(&'a [u8]);

impl<'a> Reader<'a> {
  fn take(&mut self, len: usize) -> Result<&'a [u8], Error> {
    let (head, rest) = self.0.split_at_checked(len).ok_or(Error)?;
    self.0 = rest;
    Ok(head)
  }

  fn records(&mut self, count: usize, size: usize) -> Result<std::slice::ChunksExact<'a, u8>, Error> {
    Ok(self.take(count.checked_mul(size).ok_or(Error)?)?.chunks_exact(size))
  }

  fn count(&mut self) -> Result<usize, Error> {
    Ok(int(self.take(4)?) as u32 as usize)
  }

  fn accept(&mut self, byte: u8) -> bool {
    let found = self.0.first() == Some(&byte);
    if found {
      self.0 = &self.0[1..];
    }
    found
  }

  fn expect(&mut self, byte: u8) -> Result<(), Error> {
    ensure(self.accept(byte))
  }

  fn take_while(&mut self, matches: fn(&u8) -> bool) -> &'a [u8] {
    let len = self.0.iter().position(|byte| !matches(byte)).unwrap_or(self.0.len());
    let (head, rest) = self.0.split_at(len);
    self.0 = rest;
    head
  }

  fn number(&mut self, min: i64, max: i64) -> Result<i64, Error> {
    let digits = self.take_while(u8::is_ascii_digit);
    ensure(!digits.is_empty())?;
    let value = digits.iter().fold(0i64, |value, digit| value.saturating_mul(10).saturating_add(i64::from(digit - b'0')));
    ensure((min..=max).contains(&value))?;
    Ok(value)
  }

  fn time(&mut self, max_hours: i64) -> Result<Seconds, Error> {
    let negative = !self.accept(b'+') && self.accept(b'-');
    let hours = self.number(0, max_hours)?;
    let mut rest = 0;
    if self.accept(b':') {
      rest += self.number(0, 59)? * 60;
    }
    if self.accept(b':') {
      rest += self.number(0, 59)?;
    }
    Ok(Seconds(if negative && hours != 0 { -(hours * HOUR + rest) } else { hours * HOUR + rest }))
  }

  fn zone_name(&mut self) -> Result<String, Error> {
    let name = if self.accept(b'<') {
      let name = self.take_while(|&byte| byte != b'>');
      self.expect(b'>')?;
      name
    } else {
      self.take_while(u8::is_ascii_alphabetic)
    };
    let name = String::from_utf8_lossy(name).into_owned();
    ensure(name.len() >= 3 && !name.starts_with(':'))?;
    Ok(name)
  }

  fn transition_date(&mut self) -> Result<TransitionDate, Error> {
    self.expect(b',')?;
    let day = if self.accept(b'M') {
      let month = self.number(1, 12)?;
      self.expect(b'.')?;
      let week = self.number(1, 5)?;
      self.expect(b'.')?;
      TransitionDay::Mwd(month as u16, week as u16, self.number(0, 6)? as u16)
    } else if self.accept(b'J') {
      TransitionDay::NoLeap(self.number(1, 365)? as u16)
    } else {
      TransitionDay::WithLeap(self.number(0, 365)? as u16)
    };
    let time = if self.accept(b'/') { self.time(167)? } else { Seconds(2 * HOUR) };
    Ok(TransitionDate { day, time })
  }

  fn footer(&mut self) -> Result<PosixTzString, Error> {
    self.expect(b'\n')?;
    let std_info = TimeZoneVariantInfo { name: self.zone_name()?, offset: self.time(24)? };
    if self.accept(b'\n') {
      return Ok(PosixTzString { std_info, dst_info: None });
    }
    let name = self.zone_name()?;
    let offset = if self.0.first() == Some(&b',') { std_info.offset - Seconds(HOUR) } else { self.time(24)? };
    let dst_info = DstTransitionInfo {
      variant_info: TimeZoneVariantInfo { name, offset },
      start_date: self.transition_date()?,
      end_date: self.transition_date()?,
    };
    self.expect(b'\n')?;
    Ok(PosixTzString { std_info, dst_info: Some(dst_info) })
  }

  fn header(&mut self) -> Result<TzifHeader, Error> {
    ensure(self.take(4)? == b"TZif")?;
    let version = match self.take(1)?[0] {
      0 => 1,
      b'2' => 2,
      b'3' => 3,
      _ => return Err(Error),
    };
    self.take(15)?;
    let header = TzifHeader {
      version,
      isutcnt: self.count()?,
      isstdcnt: self.count()?,
      leapcnt: self.count()?,
      timecnt: self.count()?,
      typecnt: self.count()?,
      charcnt: self.count()?,
    };
    ensure(header.typecnt != 0 && header.charcnt != 0)?;
    ensure([0, header.typecnt].contains(&header.isutcnt) && [0, header.typecnt].contains(&header.isstdcnt))?;
    Ok(header)
  }

  fn data_block(&mut self, header: &TzifHeader, time_size: usize) -> Result<DataBlock, Error> {
    let transition_times: Vec<_> = self.records(header.timecnt, time_size)?.map(|time| Seconds(int(time))).collect();
    ensure(transition_times.is_sorted() && transition_times.first().is_none_or(|first| first.0 >= MIN_TRANSITION_TIME))?;

    let transition_types: Vec<_> = self.take(header.timecnt)?.iter().map(|&index| usize::from(index)).collect();
    ensure(transition_types.iter().all(|&index| index < header.typecnt))?;

    let local_time_type_records = self.records(header.typecnt, 6)?.map(|record| {
      let utoff = int(&record[..4]);
      let idx = usize::from(record[5]);
      ensure(utoff != i64::from(i32::MIN) && idx < header.charcnt)?;
      Ok(LocalTimeTypeRecord { utoff: Seconds(utoff), is_dst: boolean(record[4])?, idx })
    }).collect::<Result<_, Error>>()?;

    let time_zone_designations = self.take(header.charcnt)?
      .split_inclusive(|&byte| byte == 0)
      .map(|name| String::from_utf8_lossy(&name[..name.len() - 1]).into_owned())
      .collect();

    let leap_second_records: Vec<_> = self.records(header.leapcnt, time_size + 4)?.map(|record| {
      let (occurrence, correction) = record.split_at(time_size);
      LeapSecondRecord { occurrence: Seconds(int(occurrence)), correction: int(correction) as i32 }
    }).collect();
    ensure(leap_second_records.first().is_none_or(|first| first.occurrence.0 >= 0 && matches!(first.correction, 1 | -1)))?;
    ensure(leap_second_records.windows(2).all(|pair| {
      pair[1].occurrence.0.wrapping_sub(pair[0].occurrence.0) >= MIN_LEAP_SECOND_GAP
        && matches!(pair[1].correction.wrapping_sub(pair[0].correction), 1 | -1)
    }))?;

    let standard_wall_indicators = self.take(header.isstdcnt)?.iter().map(|&byte| {
      Ok(if boolean(byte)? { StandardWallIndicator::Standard } else { StandardWallIndicator::Wall })
    }).collect::<Result<_, Error>>()?;
    let ut_local_indicators = self.take(header.isutcnt)?.iter().map(|&byte| {
      Ok(if boolean(byte)? { UtLocalIndicator::Ut } else { UtLocalIndicator::Local })
    }).collect::<Result<_, Error>>()?;

    Ok(DataBlock {
      transition_times,
      transition_types,
      local_time_type_records,
      time_zone_designations,
      leap_second_records,
      standard_wall_indicators,
      ut_local_indicators,
    })
  }
}

fn int(bytes: &[u8]) -> i64 {
  let sign = if bytes[0] & 0x80 == 0 { 0 } else { -1 };
  bytes.iter().fold(sign, |value, &byte| value << 8 | i64::from(byte))
}

fn boolean(byte: u8) -> Result<bool, Error> {
  match byte {
    0 => Ok(false),
    1 => Ok(true),
    _ => Err(Error),
  }
}

pub mod tzif {
  use super::*;

  pub struct TzifParser;

  pub fn tzif() -> TzifParser {
    TzifParser
  }

  impl TzifParser {
    pub fn parse(self, bytes: &[u8]) -> Result<(TzifData, &[u8]), Error> {
      let mut reader = Reader(bytes);
      let header1 = reader.header()?;
      let data_block1 = reader.data_block(&header1, 4)?;
      let mut data = TzifData { header1, data_block1, header2: None, data_block2: None, footer: None };
      if header1.version != 1 {
        let header2 = reader.header()?;
        data.header2 = Some(header2);
        data.data_block2 = Some(reader.data_block(&header2, 8)?);
        data.footer = Some(reader.footer()?);
      }
      Ok((data, reader.0))
    }
  }
}
