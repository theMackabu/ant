use super::ffi::export;
use super::number::{Num, NumberFormatter, Request};
use super::out::*;
use super::IntlData;
use fixed_decimal::{Decimal, Sign};
use icu_decimal::options::DecimalFormatterOptions;
use icu_decimal::DecimalFormatter;
use icu_experimental::relativetime::provider::*;
use icu_locale_core::Locale;
use icu_plurals::PluralRules;
use icu_provider::marker::ErasedMarker;
use icu_provider::prelude::*;

type Patterns = DataPayload<ErasedMarker<RelativeTimePatternData<'static>>>;

fn load<M>(locale: &Locale) -> Option<Patterns>
where
  M: DataMarker<DataStruct = RelativeTimePatternData<'static>>,
  IntlData: DataProvider<M>,
{
  let locale = M::make_locale(locale.into());
  let request = DataRequest { id: DataIdentifierBorrowed::for_locale(&locale), ..Default::default() };
  DataProvider::<M>::load(&IntlData, request).ok().map(|response| response.payload.cast())
}

type Loader = fn(&Locale) -> Option<Patterns>;

const UNITS: usize = 8;
const BY_STYLE: [[Loader; UNITS]; 3] = [
  [
    load::<LongSecondRelativeV1>, load::<LongMinuteRelativeV1>, load::<LongHourRelativeV1>, load::<LongDayRelativeV1>,
    load::<LongWeekRelativeV1>, load::<LongMonthRelativeV1>, load::<LongQuarterRelativeV1>, load::<LongYearRelativeV1>,
  ],
  [
    load::<ShortSecondRelativeV1>, load::<ShortMinuteRelativeV1>, load::<ShortHourRelativeV1>, load::<ShortDayRelativeV1>,
    load::<ShortWeekRelativeV1>, load::<ShortMonthRelativeV1>, load::<ShortQuarterRelativeV1>, load::<ShortYearRelativeV1>,
  ],
  [
    load::<NarrowSecondRelativeV1>, load::<NarrowMinuteRelativeV1>, load::<NarrowHourRelativeV1>, load::<NarrowDayRelativeV1>,
    load::<NarrowWeekRelativeV1>, load::<NarrowMonthRelativeV1>, load::<NarrowQuarterRelativeV1>, load::<NarrowYearRelativeV1>,
  ],
];

fn patterns(style: u8, unit: u8, locale: &Locale) -> Option<Patterns> {
  BY_STYLE.get(style as usize)?.get(unit as usize)?(locale)
}

fn format(number: &NumberFormatter, style: u8, numeric_auto: bool, unit: u8, value: Decimal) -> Option<Out> {
  let locale = &number.locale;
  let data = patterns(style, unit, locale)?;
  let data = data.get();
  let rules = PluralRules::try_new_cardinal_unstable(&IntlData, locale.into()).ok()?;
  let decimal = DecimalFormatter::try_new_unstable(&IntlData, locale.into(), DecimalFormatterOptions::default()).ok()?;
  let negative = value.sign() == Sign::Negative;
  let (mut rounded, _) = number.rounded(&value);
  rounded.set_sign(Sign::None);
  let mut out = Out::default();
  if numeric_auto && rounded.absolute.magnitude_range() == (0..=0) {
    let digit = rounded.absolute.digit_at(0) as i8;
    if let Some(text) = data.relatives.get(&if negative { -digit } else { digit }) {
      out.push(PART_LITERAL, text);
      return Some(out);
    }
  }
  let pattern = if negative { &data.past } else { &data.future }.get((&rounded.absolute).into(), &rules);
  out.write(&pattern.interpolate((decimal.format(&rounded),)), decimal_part);
  number.digits.apply(&mut out);
  Some(out)
}

export! {
  fn ant_intl_relative_format(locale: &[u8], opts: u64, style: u8, numeric_auto: bool, unit: u8, value: &[u8]) -> *mut Out {
    let Some(Num::Finite(value)) = Num::parse(value) else {
      return core::ptr::null_mut();
    };
    Out::give(Request::plain(locale, opts).with(|number| format(number, style, numeric_auto, unit, value)).flatten())
  }
}
