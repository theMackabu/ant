pub mod time {
  use std::ops::{Add, Sub};

  #[derive(Debug, Default, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
  pub struct Seconds(pub i64);

  impl Add for Seconds {
    type Output = Self;

    fn add(self, rhs: Self) -> Self {
      Self(self.0 + rhs.0)
    }
  }

  impl Sub for Seconds {
    type Output = Self;

    fn sub(self, rhs: Self) -> Self {
      Self(self.0 - rhs.0)
    }
  }
}

pub mod posix {
  use super::time::Seconds;

  #[derive(Debug, Clone, PartialEq, Eq)]
  pub struct TimeZoneVariantInfo {
    pub name: String,
    pub offset: Seconds,
  }

  #[derive(Debug, Clone, Copy, PartialEq, Eq)]
  pub struct TransitionDate {
    pub day: TransitionDay,
    pub time: Seconds,
  }

  #[derive(Debug, Clone, Copy, PartialEq, Eq)]
  pub enum TransitionDay {
    NoLeap(u16),
    WithLeap(u16),
    Mwd(u16, u16, u16),
  }

  #[derive(Debug, Clone, PartialEq, Eq)]
  pub struct DstTransitionInfo {
    pub variant_info: TimeZoneVariantInfo,
    pub start_date: TransitionDate,
    pub end_date: TransitionDate,
  }

  #[derive(Debug, Clone, PartialEq, Eq)]
  pub struct PosixTzString {
    pub std_info: TimeZoneVariantInfo,
    pub dst_info: Option<DstTransitionInfo>,
  }
}

pub mod tzif {
  use super::{posix::PosixTzString, time::Seconds};

  #[derive(Debug, Clone, Copy, PartialEq, Eq)]
  pub struct TzifHeader {
    pub version: usize,
    pub isutcnt: usize,
    pub isstdcnt: usize,
    pub leapcnt: usize,
    pub timecnt: usize,
    pub typecnt: usize,
    pub charcnt: usize,
  }

  #[derive(Debug)]
  pub struct TzifData {
    pub header1: TzifHeader,
    pub data_block1: DataBlock,
    pub header2: Option<TzifHeader>,
    pub data_block2: Option<DataBlock>,
    pub footer: Option<PosixTzString>,
  }

  #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
  pub struct LocalTimeTypeRecord {
    pub utoff: Seconds,
    pub is_dst: bool,
    pub idx: usize,
  }

  #[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
  pub struct LeapSecondRecord {
    pub occurrence: Seconds,
    pub correction: i32,
  }

  #[derive(Debug, Clone, Copy, PartialEq, Eq)]
  pub enum StandardWallIndicator {
    Standard,
    Wall,
  }

  #[derive(Debug, Clone, Copy, PartialEq, Eq)]
  pub enum UtLocalIndicator {
    Ut,
    Local,
  }

  #[derive(Debug, Clone, Default)]
  pub struct DataBlock {
    pub transition_times: Vec<Seconds>,
    pub transition_types: Vec<usize>,
    pub local_time_type_records: Vec<LocalTimeTypeRecord>,
    pub time_zone_designations: Vec<String>,
    pub leap_second_records: Vec<LeapSecondRecord>,
    pub standard_wall_indicators: Vec<StandardWallIndicator>,
    pub ut_local_indicators: Vec<UtLocalIndicator>,
  }
}
