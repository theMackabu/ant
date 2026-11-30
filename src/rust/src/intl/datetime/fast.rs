use super::options::Fields;
use super::pattern::Tok;
use super::quirks::plain_spaces;
use super::Names;
use crate::intl::out::*;
use icu_datetime::pattern::DayPeriodNameLength;

enum Op {
  Lit(String),
  Year(usize),
  Month(usize),
  Day(usize),
  Hour12(usize),
  Hour11(usize),
  Hour23(usize),
  Minute(usize),
  Second(usize),
  Fraction(usize),
  Period(String, String),
}

pub(super) struct Numeric(Vec<Op>);

impl Numeric {
  pub fn compile(toks: &[Tok], names: &Names) -> Option<Numeric> {
    let ops = toks.iter().map(|tok| {
      Some(match tok {
        Tok::Lit(text) => Op::Lit(plain_spaces(text).into_owned()),
        Tok::Field('y', count @ 1..=2) => Op::Year(*count),
        Tok::Field('M', count @ 1..=2) => Op::Month(*count),
        Tok::Field('d', count @ 1..=2) => Op::Day(*count),
        Tok::Field('h', count @ 1..=2) => Op::Hour12(*count),
        Tok::Field('K', count @ 1..=2) => Op::Hour11(*count),
        Tok::Field('H', count @ 1..=2) => Op::Hour23(*count),
        Tok::Field('m', count @ 1..=2) => Op::Minute(*count),
        Tok::Field('s', count @ 1..=2) => Op::Second(*count),
        Tok::Field('S', count @ 1..=3) => Op::Fraction(*count),
        Tok::Field('a', 1..=3) => {
          let length = DayPeriodNameLength::Abbreviated;
          Op::Period(names.get_am(length)?.to_owned(), names.get_pm(length)?.to_owned())
        }
        _ => return None,
      })
    });
    ops.collect::<Option<Vec<Op>>>().map(Numeric)
  }

  pub fn run(&self, out: &mut Out, f: &Fields, source: u8) {
    for op in &self.0 {
      let (kind, value, width) = match op {
        Op::Lit(text) => {
          out.push_source(PART_LITERAL, source, text);
          continue;
        }
        Op::Period(am, pm) => {
          out.push_source(PART_DAY_PERIOD, source, if f.hour < 12 { am } else { pm });
          continue;
        }
        Op::Year(2) => (PART_YEAR, (f.year % 100) as u32, 2),
        Op::Year(_) => (PART_YEAR, f.year as u32, 1),
        Op::Month(width) => (PART_MONTH, f.month as u32, *width),
        Op::Day(width) => (PART_DAY, f.day as u32, *width),
        Op::Hour12(width) => (PART_HOUR, if f.hour % 12 == 0 { 12 } else { (f.hour % 12) as u32 }, *width),
        Op::Hour11(width) => (PART_HOUR, (f.hour % 12) as u32, *width),
        Op::Hour23(width) => (PART_HOUR, f.hour as u32, *width),
        Op::Minute(width) => (PART_MINUTE, f.minute as u32, *width),
        Op::Second(width) => (PART_SECOND, f.second as u32, *width),
        Op::Fraction(count) => (PART_FRACTIONAL_SECOND, f.millisecond as u32 / 10u32.pow(3 - *count as u32), *count),
      };
      digits(out, kind, source, value, width);
    }
  }
}

fn digits(out: &mut Out, kind: u8, source: u8, value: u32, width: usize) {
  let mut buf = [b'0'; 10];
  let mut at = buf.len();
  let mut rest = value;
  loop {
    at -= 1;
    buf[at] = b'0' + (rest % 10) as u8;
    rest /= 10;
    if rest == 0 {
      break;
    }
  }
  let start = at.min(buf.len() - width.min(buf.len()));
  out.push_source(kind, source, unsafe { core::str::from_utf8_unchecked(&buf[start..]) });
}
