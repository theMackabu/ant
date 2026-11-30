pub(crate) struct Bits(u64);

impl Bits {
  pub fn new(packed: u64) -> Bits {
    Bits(packed)
  }

  pub fn take(&mut self, width: u32) -> u8 {
    let value = (self.0 & ((1u64 << width) - 1)) as u8;
    self.0 >>= width;
    value
  }

  pub fn flag(&mut self) -> bool {
    self.take(1) != 0
  }

  pub fn skip(&mut self, width: u32) {
    self.0 >>= width;
  }
}

macro_rules! coded {
  ($(enum $name:ident { $first:ident $(, $rest:ident)* $(,)? })+) => {
    $(
      #[derive(Clone, Copy, PartialEq, Eq, Debug)]
      #[repr(u8)]
      pub enum $name {
        $first,
        $($rest,)*
      }

      impl $name {
        pub fn from_code(code: u8) -> $name {
          const ALL: &[$name] = &[$name::$first $(, $name::$rest)*];
          ALL.get(code as usize).copied().unwrap_or($name::$first)
        }
      }
    )+
  };
}

pub(crate) use coded;
