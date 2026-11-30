use super::ffi::export;
use super::out::Out;
use super::IntlData;
use icu_time::zone::iana::IanaParserExtended;

const LOCATION_ID_LEN: usize = 5;
const UTC_ALIASES: [&str; 9] = ["Etc/Unknown", "Etc/GMT", "Etc/UTC", "GMT", "Etc/GMT0", "Etc/Greenwich", "Etc/UCT", "Etc/Universal", "Etc/Zulu"];

export! {
  fn ant_intl_time_zones() -> *mut Out {
    let Ok(parser) = IanaParserExtended::try_new_unstable(&IntlData) else {
      return core::ptr::null_mut();
    };
    let mut ids: Vec<String> = parser.as_borrowed().iter().map(|zone| zone.canonical.to_owned()).collect();
    ids.retain(|id| !UTC_ALIASES.contains(&id.as_str()));
    ids.push("UTC".to_owned());
    ids.sort();
    ids.dedup();
    Out::of_text(ids.join("\n")).into_raw()
  }

  fn ant_intl_region_time_zones(region: &[u8]) -> *mut Out {
    let Ok(parser) = IanaParserExtended::try_new_unstable(&IntlData) else {
      return core::ptr::null_mut();
    };
    let prefix = region.to_ascii_lowercase();
    let in_region = |id: &str| id.len() == LOCATION_ID_LEN && id.as_bytes().starts_with(&prefix);
    let mut ids: Vec<&str> = parser.as_borrowed().iter().filter(|zone| in_region(zone.time_zone.as_str())).map(|zone| zone.canonical).collect();
    ids.sort();
    ids.dedup();
    Out::of_text(ids.join("\n")).into_raw()
  }

  fn ant_intl_time_zone_normalize(id: &[u8], canonical: bool) -> *mut Out {
    let Ok(parser) = IanaParserExtended::try_new_unstable(&IntlData) else {
      return core::ptr::null_mut();
    };
    let parsed = parser.as_borrowed().parse_from_utf8(id);
    if parsed.time_zone.is_unknown() {
      return core::ptr::null_mut();
    }
    Out::of_text(if canonical { parsed.canonical } else { parsed.normalized }).into_raw()
  }
}
