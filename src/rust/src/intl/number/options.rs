use crate::intl::bits::{coded, Bits};
use fixed_decimal::{SignedRoundingMode, UnsignedRoundingMode};
use icu_decimal::options::GroupingStrategy;

coded! {
  enum Rounding { Fraction, Significant, MorePrecision, LessPrecision }
  enum Mode { Ceil, Floor, Expand, Trunc, HalfCeil, HalfFloor, HalfExpand, HalfTrunc, HalfEven }
  enum Grouping { Never, Min2, Auto, Always }
  enum SignDisplay { Auto, Never, Always, ExceptZero, Negative }
  enum Notation { Standard, Scientific, Engineering, Compact }
  enum Style { Decimal, Percent, Currency, Unit }
  enum CurrencyDisplay { Symbol, NarrowSymbol, Code, Name }
  enum UnitDisplay { Short, Narrow, Long }
}

const INCREMENTS: [u16; 15] = [1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000];

#[derive(Clone, Copy)]
pub struct NumOpts {
  pub min_int: i16,
  pub min_frac: i16,
  pub max_frac: i16,
  pub min_sig: i16,
  pub max_sig: i16,
  pub rounding: Rounding,
  pub mode: Mode,
  pub increment: u16,
  pub strip_if_integer: bool,
  pub grouping: Grouping,
  pub sign_display: SignDisplay,
  pub notation: Notation,
  pub compact_long: bool,
  pub style: Style,
  pub currency_display: CurrencyDisplay,
  pub accounting: bool,
  pub unit_display: UnitDisplay,
}

impl NumOpts {
  pub const PLAIN: NumOpts = NumOpts {
    min_int: 1,
    min_frac: 0,
    max_frac: 3,
    min_sig: 1,
    max_sig: 21,
    rounding: Rounding::Fraction,
    mode: Mode::HalfExpand,
    increment: 1,
    strip_if_integer: false,
    grouping: Grouping::Auto,
    sign_display: SignDisplay::Auto,
    notation: Notation::Standard,
    compact_long: false,
    style: Style::Decimal,
    currency_display: CurrencyDisplay::Symbol,
    accounting: false,
    unit_display: UnitDisplay::Short,
  };

  pub fn unpack(packed: u64) -> NumOpts {
    let mut bits = Bits::new(packed);
    NumOpts {
      min_int: bits.take(5) as i16,
      min_frac: bits.take(7) as i16,
      max_frac: bits.take(7) as i16,
      min_sig: bits.take(5) as i16,
      max_sig: bits.take(5) as i16,
      rounding: Rounding::from_code(bits.take(2)),
      mode: Mode::from_code(bits.take(4)),
      increment: INCREMENTS[(bits.take(4) as usize).min(INCREMENTS.len() - 1)],
      strip_if_integer: bits.flag(),
      grouping: Grouping::from_code(bits.take(2)),
      sign_display: SignDisplay::from_code(bits.take(3)),
      notation: Notation::from_code(bits.take(2)),
      compact_long: bits.flag(),
      style: Style::from_code(bits.take(2)),
      currency_display: CurrencyDisplay::from_code(bits.take(2)),
      accounting: bits.flag(),
      unit_display: UnitDisplay::from_code(bits.take(2)),
    }
  }

  pub fn rounding_mode(&self) -> SignedRoundingMode {
    use SignedRoundingMode::Unsigned;
    match self.mode {
      Mode::Ceil => SignedRoundingMode::Ceil,
      Mode::Floor => SignedRoundingMode::Floor,
      Mode::Expand => Unsigned(UnsignedRoundingMode::Expand),
      Mode::Trunc => Unsigned(UnsignedRoundingMode::Trunc),
      Mode::HalfCeil => SignedRoundingMode::HalfCeil,
      Mode::HalfFloor => SignedRoundingMode::HalfFloor,
      Mode::HalfExpand => Unsigned(UnsignedRoundingMode::HalfExpand),
      Mode::HalfTrunc => Unsigned(UnsignedRoundingMode::HalfTrunc),
      Mode::HalfEven => Unsigned(UnsignedRoundingMode::HalfEven),
    }
  }

  pub fn grouping_strategy(&self) -> GroupingStrategy {
    match self.grouping {
      Grouping::Never => GroupingStrategy::Never,
      Grouping::Min2 => GroupingStrategy::Min2,
      Grouping::Auto => GroupingStrategy::Auto,
      Grouping::Always => GroupingStrategy::Always,
    }
  }
}
