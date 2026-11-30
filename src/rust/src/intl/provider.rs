use icu_calendar as calendar;
use icu_casemap as casemap;
use icu_collator as collator;
use icu_datetime as datetime;
use icu_decimal as decimal;
use icu_experimental as experimental;
use icu_list as list;
use icu_locale as locale;
use icu_normalizer as normalizer;
use icu_plurals as plurals;
use icu_segmenter as segmenter;
use icu_time as time;

use icu_locale::fallback::LocaleFallbacker;
use icu_provider::buf::{BufferFormat, BufferMarker};
use icu_provider::prelude::*;
use icu_provider_blob::BlobDataProvider;
use std::any::{Any, TypeId};
use std::collections::{BTreeSet, HashMap, hash_map::Entry};
use std::sync::{LazyLock, Mutex, OnceLock};

pub(crate) struct IntlData;
icu_provider::marker::impl_data_provider_never_marker!(IntlData);

#[cfg(not(test))]
fn decompress(input: &[u8], output: &mut [u8]) -> bool {
  extern "C" {
    fn brotli_decoder_tables_init();
    fn BrotliDecoderDecompress(len: usize, src: *const u8, size: *mut usize, dest: *mut u8) -> i32;
  }
  let mut size = output.len();
  unsafe {
    brotli_decoder_tables_init();
    BrotliDecoderDecompress(input.len(), input.as_ptr(), &mut size, output.as_mut_ptr()) == 1 && size == output.len()
  }
}

#[cfg(test)]
fn decompress(mut input: &[u8], mut output: &mut [u8]) -> bool {
  brotli_decompressor::BrotliDecompress(&mut input, &mut output).is_ok() && output.is_empty()
}

struct Group {
  compressed: &'static [u8],
  provider: OnceLock<Result<BlobDataProvider, DataError>>,
}

impl Group {
  const fn new(compressed: &'static [u8]) -> Self {
    Self { compressed, provider: OnceLock::new() }
  }

  fn open(&self) -> Result<&BlobDataProvider, DataError> {
    self.provider.get_or_init(|| {
      let (size, compressed) = self.compressed.split_first_chunk::<4>().ok_or(DataError::custom("missing Intl blob size"))?;
      let mut data = vec![0; u32::from_le_bytes(*size) as usize].into_boxed_slice();
      if !decompress(compressed, &mut data) {
        return Err(DataError::custom("invalid compressed Intl blob"));
      }
      BlobDataProvider::try_new_from_blob(data)
    }).as_ref().map_err(|err| *err)
  }
}

#[derive(Clone, Copy, PartialEq)]
enum LocaleMode {
  Exact,
  Root,
  Fallback,
}

struct Lookup {
  group: &'static Group,
  mode: LocaleMode,
}

impl DynamicDataProvider<BufferMarker> for Lookup {
  fn load_data(&self, marker: DataMarkerInfo, mut req: DataRequest) -> Result<DataResponse<BufferMarker>, DataError> {
    let provider = self.group.open()?;
    if self.mode == LocaleMode::Root {
      req.id.locale = Default::default();
    }
    match provider.load_data(marker, req) {
      Err(err) if self.mode == LocaleMode::Fallback && err.kind == DataErrorKind::IdentifierNotFound && !req.id.locale.is_unknown() => {}
      result => return result,
    }
    let mut locales = LocaleFallbacker::new().for_config(marker.fallback_config).fallback_for(*req.id.locale);
    loop {
      locales.step();
      let id = DataIdentifierBorrowed::for_marker_attributes_and_locale(req.id.marker_attributes, locales.get());
      match provider.load_data(marker, DataRequest { id, ..req }) {
        Ok(mut response) => {
          response.metadata.locale = Some(locales.take());
          return Ok(response);
        }
        Err(err) if err.kind == DataErrorKind::IdentifierNotFound && !locales.get().is_unknown() => {}
        Err(err) => return Err(err),
      }
    }
  }
}

type StoredPayload = &'static (dyn Any + Send + Sync);
type Buffer = DataPayload<BufferMarker>;
type RecordKey = (TypeId, usize, usize);
type Decode = fn(Buffer) -> Result<StoredPayload, DataError>;

#[inline(never)]
fn load_record(
  group: &'static Group, mode: LocaleMode, info: DataMarkerInfo, marker: TypeId, decode: Decode, req: DataRequest,
) -> Result<(DataResponseMetadata, StoredPayload), DataError> {
  static RECORDS: LazyLock<Mutex<HashMap<RecordKey, StoredPayload>>> = LazyLock::new(Default::default);
  let response = Lookup { group, mode }.load_data(info, req)?;
  let bytes = response.payload.get();
  let key = (marker, bytes.as_ptr() as usize, bytes.len());
  let mut records = RECORDS.lock().unwrap();
  let record = match records.entry(key) {
    Entry::Occupied(entry) => *entry.get(),
    Entry::Vacant(entry) => *entry.insert(decode(response.payload)?),
  };
  Ok((response.metadata, record))
}

macro_rules! impl_marker {
  ($group:ident, Singleton, $marker:path) => {
    impl_marker!($group, Exact, $marker);
  };
  ($group:ident, $mode:ident, $marker:path) => {
    impl DataProvider<$marker> for IntlData {
      #[inline(always)]
      fn load(&self, req: DataRequest) -> Result<DataResponse<$marker>, DataError> {
        fn decode(raw: Buffer) -> Result<StoredPayload, DataError> {
          let record: DataPayload<$marker> = raw.into_deserialized(BufferFormat::Postcard1)?;
          Ok(Box::leak(Box::new(record)))
        }
        let (metadata, record) = load_record(&$group, LocaleMode::$mode, <$marker>::INFO, TypeId::of::<$marker>(), decode, req)?;
        let payload = unsafe { &*(record as *const (dyn Any + Send + Sync) as *const DataPayload<$marker>) };
        Ok(DataResponse { metadata, payload: DataPayload::from_static_ref(payload.get()) })
      }
    }
  };
}

macro_rules! intl_groups {
  ($($group:ident { $($mode:ident $marker:path,)+ })+) => {
    $(
      static $group: Group = Group::new(include_bytes!(concat!(env!("OUT_DIR"), "/", stringify!($group), ".br")));
      $(impl_marker!($group, $mode, $marker);)+
    )+
  };
}

include!("markers.rs");

use experimental::dimension::provider::currency::displayname::CurrencyDisplaynameV1;
impl IterableDataProvider<CurrencyDisplaynameV1> for IntlData {
  fn iter_ids(&self) -> Result<BTreeSet<DataIdentifierCow<'_>>, DataError> {
    NAMES.open()?.iter_ids_for_marker(CurrencyDisplaynameV1::INFO)
  }
}
