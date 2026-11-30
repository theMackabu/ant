intl_groups! {
  CASE {
    Singleton casemap::provider::CaseMapV1,
  }
  COLLATE {
    Root collator::provider::CollationDiacriticsV1,
    Singleton collator::provider::CollationJamoV1,
    Fallback collator::provider::CollationMetadataV1,
    Fallback collator::provider::CollationReorderingV1,
    Singleton collator::provider::CollationRootV1,
    Singleton collator::provider::CollationSpecialPrimariesV1,
    Singleton normalizer::provider::NormalizerNfdDataV1,
    Singleton normalizer::provider::NormalizerNfdTablesV1,
  }
  DATE {
    Fallback datetime::provider::names::DatetimeNamesDayperiodV1,
    Fallback datetime::provider::names::DatetimeNamesMonthGregorianV1,
    Fallback datetime::provider::names::DatetimeNamesWeekdayV1,
    Fallback datetime::provider::names::DatetimeNamesYearGregorianV1,
    Fallback datetime::provider::semantic_skeletons::DatetimePatternsDateGregorianV1,
    Fallback datetime::provider::semantic_skeletons::DatetimePatternsGlueV1,
    Fallback datetime::provider::semantic_skeletons::DatetimePatternsTimeV1,
  }
  LIST {
    Fallback list::provider::ListAndV1,
    Fallback list::provider::ListOrV1,
    Fallback list::provider::ListUnitV1,
  }
  LOCALE {
    Singleton locale::provider::LocaleAliasesV1,
    Singleton locale::provider::LocaleLikelySubtagsExtendedV1,
    Singleton locale::provider::LocaleLikelySubtagsLanguageV1,
    Singleton locale::provider::LocaleLikelySubtagsScriptRegionV1,
    Singleton locale::provider::LocaleScriptDirectionV1,
  }
  MISC {
    Fallback calendar::provider::CalendarWeekV1,
    Fallback plurals::provider::PluralsCardinalV1,
    Fallback plurals::provider::PluralsOrdinalV1,
    Fallback plurals::provider::PluralsRangesV1,
  }
  NAMES {
    Fallback experimental::dimension::provider::currency::displayname::CurrencyDisplaynameV1,
    Fallback experimental::displaynames::provider::LanguageDisplayNamesV1,
    Fallback experimental::displaynames::provider::LocaleDisplayNamesV1,
    Fallback experimental::displaynames::provider::RegionDisplayNamesV1,
    Fallback experimental::displaynames::provider::ScriptDisplayNamesV1,
    Fallback experimental::displaynames::provider::VariantDisplayNamesV1,
  }
  NUMBER {
    Fallback experimental::dimension::provider::currency::essentials::CurrencyEssentialsV1,
    Fallback experimental::dimension::provider::currency::extended::CurrencyExtendedDataV1,
    Root experimental::dimension::provider::currency::patterns::CurrencyPatternsDataV1,
    Fallback decimal::provider::DecimalCompactLongV1,
    Fallback decimal::provider::DecimalCompactShortV1,
    Root decimal::provider::DecimalDigitsV1,
    Fallback decimal::provider::DecimalSymbolsV1,
    Fallback experimental::dimension::provider::units::display_names::UnitsDisplayNamesV1,
  }
  RELATIVE {
    Fallback experimental::relativetime::provider::LongDayRelativeV1,
    Fallback experimental::relativetime::provider::LongHourRelativeV1,
    Fallback experimental::relativetime::provider::LongMinuteRelativeV1,
    Fallback experimental::relativetime::provider::LongMonthRelativeV1,
    Fallback experimental::relativetime::provider::LongQuarterRelativeV1,
    Fallback experimental::relativetime::provider::LongSecondRelativeV1,
    Fallback experimental::relativetime::provider::LongWeekRelativeV1,
    Fallback experimental::relativetime::provider::LongYearRelativeV1,
    Fallback experimental::relativetime::provider::NarrowDayRelativeV1,
    Fallback experimental::relativetime::provider::NarrowHourRelativeV1,
    Fallback experimental::relativetime::provider::NarrowMinuteRelativeV1,
    Fallback experimental::relativetime::provider::NarrowMonthRelativeV1,
    Fallback experimental::relativetime::provider::NarrowQuarterRelativeV1,
    Fallback experimental::relativetime::provider::NarrowSecondRelativeV1,
    Fallback experimental::relativetime::provider::NarrowWeekRelativeV1,
    Fallback experimental::relativetime::provider::NarrowYearRelativeV1,
    Fallback experimental::relativetime::provider::ShortDayRelativeV1,
    Fallback experimental::relativetime::provider::ShortHourRelativeV1,
    Fallback experimental::relativetime::provider::ShortMinuteRelativeV1,
    Fallback experimental::relativetime::provider::ShortMonthRelativeV1,
    Fallback experimental::relativetime::provider::ShortQuarterRelativeV1,
    Fallback experimental::relativetime::provider::ShortSecondRelativeV1,
    Fallback experimental::relativetime::provider::ShortWeekRelativeV1,
    Fallback experimental::relativetime::provider::ShortYearRelativeV1,
  }
  SEGMENT {
    Singleton segmenter::provider::SegmenterBreakGraphemeClusterV1,
    Exact segmenter::provider::SegmenterBreakSentenceOverrideV1,
    Singleton segmenter::provider::SegmenterBreakSentenceV1,
    Exact segmenter::provider::SegmenterBreakWordOverrideV1,
    Singleton segmenter::provider::SegmenterBreakWordV1,
  }
  TAILOR {
    Root collator::provider::CollationTailoringV1,
  }
  ZONE {
    Singleton time::provider::iana::TimezoneIdentifiersIanaCoreV1,
    Singleton time::provider::iana::TimezoneIdentifiersIanaExtendedV1,
    Fallback datetime::provider::time_zones::TimezoneNamesCitiesOverrideV1,
    Root datetime::provider::time_zones::TimezoneNamesCitiesRootV1,
    Root datetime::provider::time_zones::TimezoneNamesEssentialsV1,
    Fallback datetime::provider::time_zones::TimezoneNamesGenericLongV1,
    Fallback datetime::provider::time_zones::TimezoneNamesGenericShortV1,
    Fallback datetime::provider::time_zones::TimezoneNamesLocationsOverrideV1,
    Root datetime::provider::time_zones::TimezoneNamesLocationsRootV1,
    Fallback datetime::provider::time_zones::TimezoneNamesSpecificLongV1,
    Fallback datetime::provider::time_zones::TimezoneNamesSpecificShortV1,
    Fallback datetime::provider::time_zones::TimezoneNamesStandardLongV1,
    Singleton time::provider::TimezonePeriodsV1,
  }
}
