#[cfg(any(feature = "silverfir", feature = "silverfir-interp"))]
pub mod wasm;

#[cfg(feature = "temporal")]
pub use temporal_capi as _temporal;

#[cfg(feature = "encoding")]
pub use encoding_c as _encoding;

#[cfg(feature = "sandbox-wire")]
pub mod sandbox;

#[cfg(feature = "intl")]
pub mod intl;

#[cfg(all(target_arch = "wasm32", target_os = "unknown"))]
#[path = "../../../packages/wasm/src/bindings.rs"]
mod bindings;
