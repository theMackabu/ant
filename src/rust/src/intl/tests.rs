use super::collator::{ascii_ranks, build, ASCII};
use super::datetime::{Fields, Formatter};
use super::out::Out;

struct Random(u64);

impl Random {
  fn next(&mut self) -> u64 {
    self.0 ^= self.0 << 13;
    self.0 ^= self.0 >> 7;
    self.0 ^= self.0 << 17;
    self.0
  }

  fn below(&mut self, limit: u64) -> u64 {
    self.next() % limit
  }
}

fn compare_by_ranks(ranks: &[u8; ASCII], a: &[u8], b: &[u8]) -> i32 {
  let rank = |c: &u8| ranks[*c as usize];
  a.iter().map(rank).cmp(b.iter().map(rank)).then(b.cmp(a)) as i32
}

#[test]
fn ascii_ranks_match_collator() {
  let ranks = ascii_ranks().unwrap();
  let collator = build(b"en-US", 3).unwrap();
  let collator = collator.as_borrowed();
  let printable: Vec<u8> = (0x20u8..0x7F).collect();
  let confusable = b"aAbB1 2-_.zZ";
  let mut random = Random(0x2545F4914F6CDD1D);
  for round in 0..200_000 {
    let pool: &[u8] = if round % 2 == 0 { &printable } else { confusable };
    let word = |random: &mut Random| -> Vec<u8> { (0..random.below(7)).map(|_| pool[random.below(pool.len() as u64) as usize]).collect() };
    let a = word(&mut random);
    let b = if round % 5 == 0 {
      a.iter().map(|c| if random.below(2) == 0 { c.to_ascii_uppercase() } else { c.to_ascii_lowercase() }).collect()
    } else {
      word(&mut random)
    };
    let expected = collator.compare_utf8(&a, &b) as i32;
    assert_eq!(compare_by_ranks(&ranks, &a, &b), expected, "{:?} vs {:?}", String::from_utf8_lossy(&a), String::from_utf8_lossy(&b));
  }
}

const fn components(year: u64, month: u64, day: u64, hour: u64, minute: u64, second: u64, fraction: u64) -> u64 {
  year << 4 | month << 6 | day << 9 | hour << 13 | minute << 15 | second << 17 | fraction << 19
}

const fn styles(date: u64, time: u64) -> u64 {
  date << 26 | time << 29
}

fn format_date(locale: &str, opts: u64, fields: [i32; Fields::COUNT], numeric: bool) -> Option<String> {
  let mut formatter = Formatter::new(locale.as_bytes(), opts, b"UTC");
  formatter.numeric_allowed = numeric;
  let mut out = Out::default();
  formatter.format(&mut out, &Fields::from(fields))?;
  Some(formatter.tidy(out).text)
}

#[test]
fn numeric_dates_match_icu() {
  const SHORT: u64 = 4;
  const MEDIUM: u64 = 3;
  let locales = ["en-US", "en-GB", "en-AU", "en-CA", "en-IN", "en-US-u-hc-h23", "en-US-u-hc-h11", "en-GB-u-hc-h12", "en"];
  let options = [
    components(1, 1, 1, 0, 0, 0, 0),
    components(0, 0, 0, 1, 1, 1, 0),
    components(1, 1, 1, 1, 1, 1, 0),
    components(2, 2, 2, 2, 2, 2, 0),
    components(0, 0, 0, 1, 1, 0, 0),
    components(0, 0, 0, 1, 0, 0, 0),
    components(0, 0, 0, 1, 1, 1, 3),
    components(0, 0, 0, 0, 2, 2, 2),
    components(1, 2, 0, 0, 0, 0, 0),
    components(0, 1, 1, 0, 0, 0, 0),
    styles(SHORT, 0),
    styles(SHORT, SHORT),
    styles(0, MEDIUM),
  ];
  let mut random = Random(0x9E3779B97F4A7C15);
  let mut below = |limit: u64| random.below(limit) as i32;
  for locale in locales {
    for opts in options {
      for _ in 0..300 {
        let fields = [1 + below(9999), 1 + below(12), 1 + below(28), below(24), below(60), below(60), below(1000), 0];
        let numeric = format_date(locale, opts, fields, true);
        let icu = format_date(locale, opts, fields, false);
        assert!(numeric.is_some(), "{locale} {opts:#x} {fields:?}");
        assert_eq!(numeric, icu, "{locale} {opts:#x} {fields:?}");
      }
    }
  }
}
