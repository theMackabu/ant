use core::fmt;
use core::ops::Range;
use writeable::{Part, PartsWrite, Writeable};

pub const PART_LITERAL: u8 = 0;
pub const PART_ELEMENT: u8 = 1;
pub const PART_INTEGER: u8 = 2;
pub const PART_GROUP: u8 = 3;
pub const PART_DECIMAL: u8 = 4;
pub const PART_FRACTION: u8 = 5;
pub const PART_PLUS_SIGN: u8 = 6;
pub const PART_MINUS_SIGN: u8 = 7;
pub const PART_PERCENT_SIGN: u8 = 8;
pub const PART_CURRENCY: u8 = 9;
pub const PART_UNIT: u8 = 10;
pub const PART_COMPACT: u8 = 11;
pub const PART_EXPONENT_SEPARATOR: u8 = 12;
pub const PART_EXPONENT_MINUS_SIGN: u8 = 13;
pub const PART_EXPONENT_INTEGER: u8 = 14;
pub const PART_NAN: u8 = 15;
pub const PART_INFINITY: u8 = 16;
pub const PART_APPROXIMATELY_SIGN: u8 = 17;
pub const PART_ERA: u8 = 18;
pub const PART_YEAR: u8 = 19;
pub const PART_RELATED_YEAR: u8 = 20;
pub const PART_YEAR_NAME: u8 = 21;
pub const PART_MONTH: u8 = 22;
pub const PART_DAY: u8 = 23;
pub const PART_WEEKDAY: u8 = 24;
pub const PART_DAY_PERIOD: u8 = 25;
pub const PART_HOUR: u8 = 26;
pub const PART_MINUTE: u8 = 27;
pub const PART_SECOND: u8 = 28;
pub const PART_FRACTIONAL_SECOND: u8 = 29;
pub const PART_TIME_ZONE_NAME: u8 = 30;
pub const PART_AFFIX: u8 = 31;

pub const SOURCE_SHARED: u8 = 1;
pub const SOURCE_START: u8 = 2;
pub const SOURCE_END: u8 = 3;

#[derive(Clone, Copy)]
pub struct Segment {
  pub kind: u8,
  pub source: u8,
  pub start: u32,
  pub end: u32,
}

#[derive(Default)]
pub struct Out {
  pub text: String,
  pub parts: Vec<Segment>,
}

impl Out {
  pub fn into_raw(self) -> *mut Out {
    Box::into_raw(Box::new(self))
  }

  pub fn give(out: Option<Out>) -> *mut Out {
    out.map_or(core::ptr::null_mut(), Out::into_raw)
  }

  pub fn of_text(text: impl Into<String>) -> Out {
    Out { text: text.into(), parts: Vec::new() }
  }

  pub fn clear(&mut self) {
    self.text.clear();
    self.parts.clear();
  }

  pub fn slice(&self, part: &Segment) -> &str {
    &self.text[part.start as usize..part.end as usize]
  }

  pub fn pieces(&self) -> impl Iterator<Item = (&Segment, &str)> {
    self.parts.iter().map(|part| (part, self.slice(part)))
  }

  pub fn push(&mut self, kind: u8, s: &str) {
    self.push_source(kind, 0, s);
  }

  pub fn push_source(&mut self, kind: u8, source: u8, s: &str) {
    if s.is_empty() {
      return;
    }
    let start = self.text.len() as u32;
    self.text.push_str(s);
    let end = self.text.len() as u32;
    if let Some(last) = self.parts.last_mut() {
      if last.kind == kind && last.source == source && last.end == start {
        last.end = end;
        return;
      }
    }
    self.parts.push(Segment { kind, source, start, end });
  }

  pub fn push_around_word(&mut self, kind: u8, source: u8, text: &str) {
    let word = text.trim_matches(char::is_whitespace);
    if word.is_empty() {
      return self.push_source(PART_LITERAL, source, text);
    }
    let lead = text.len() - text.trim_start_matches(char::is_whitespace).len();
    self.push_source(PART_LITERAL, source, &text[..lead]);
    self.push_source(kind, source, word);
    self.push_source(PART_LITERAL, source, &text[lead + word.len()..]);
  }

  pub fn copy(&mut self, from: &Out, range: Range<usize>, source: u8) {
    for part in &from.parts[range] {
      self.push_source(part.kind, source, from.slice(part));
    }
  }

  pub fn copy_all(&mut self, from: &Out, source: u8) {
    self.copy(from, 0..from.parts.len(), source);
  }

  pub fn append(&mut self, from: &Out) {
    for (part, text) in from.pieces() {
      self.push_source(part.kind, part.source, text);
    }
  }

  pub fn text_of(&self, range: Range<usize>) -> String {
    self.parts[range].iter().map(|part| self.slice(part)).collect()
  }

  pub fn write<W: Writeable + ?Sized>(&mut self, value: &W, map: PartMap) {
    self.write_source(value, map, 0);
  }

  pub fn write_source<W: Writeable + ?Sized>(&mut self, value: &W, map: PartMap, source: u8) {
    let _ = value.write_to_parts(&mut self.sink(map, source));
  }

  pub fn sink(&mut self, map: PartMap, source: u8) -> Sink<'_> {
    Sink { out: self, map, kind: PART_LITERAL, source }
  }
}

pub type PartMap = fn(Part) -> Option<u8>;

pub struct Sink<'a> {
  out: &'a mut Out,
  map: PartMap,
  kind: u8,
  source: u8,
}

impl fmt::Write for Sink<'_> {
  fn write_str(&mut self, s: &str) -> fmt::Result {
    self.out.push_source(self.kind, self.source, s);
    Ok(())
  }
}

impl PartsWrite for Sink<'_> {
  type SubPartsWrite = Self;

  fn with_part(&mut self, part: Part, mut f: impl FnMut(&mut Self::SubPartsWrite) -> fmt::Result) -> fmt::Result {
    let outer = self.kind;
    if let Some(kind) = (self.map)(part) {
      self.kind = kind;
    }
    let result = f(self);
    self.kind = outer;
    result
  }
}

#[no_mangle]
pub unsafe extern "C" fn ant_intl_out_text(out: *const Out, len: *mut usize) -> *const u8 {
  let out = &*out;
  *len = out.text.len();
  out.text.as_ptr()
}

#[no_mangle]
pub unsafe extern "C" fn ant_intl_out_part_count(out: *const Out) -> usize {
  (*out).parts.len()
}

#[no_mangle]
pub unsafe extern "C" fn ant_intl_out_part(out: *const Out, index: usize, start: *mut u32, end: *mut u32, source: *mut u8) -> u8 {
  let part = (&(*out).parts)[index];
  *start = part.start;
  *end = part.end;
  *source = part.source;
  part.kind
}

thread_local! {
  static SCRATCH: core::cell::UnsafeCell<Out> = core::cell::UnsafeCell::new(Out { text: String::new(), parts: Vec::new() });
}

pub fn scratch() -> *mut Out {
  SCRATCH.with(|cell| {
    let out = cell.get();
    unsafe { (*out).clear() };
    out
  })
}

fn is_scratch(out: *const Out) -> bool {
  SCRATCH.with(|cell| core::ptr::eq(cell.get() as *const Out, out))
}

#[no_mangle]
pub unsafe extern "C" fn ant_intl_out_free(out: *mut Out) {
  if !out.is_null() && !is_scratch(out) {
    drop(Box::from_raw(out));
  }
}

pub fn decimal_part(part: Part) -> Option<u8> {
  let value = part.value.as_bytes();
  Some(match (value.len(), value.first().copied().unwrap_or(0)) {
    (7, b'i') => PART_INTEGER,
    (8, b'f') => PART_FRACTION,
    (5, b'g') => PART_GROUP,
    (7, b'd') => PART_DECIMAL,
    (9, b'm') => PART_MINUS_SIGN,
    (8, b'p') => PART_PLUS_SIGN,
    _ => return None,
  })
}
