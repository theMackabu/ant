#include <compat.h> // IWYU pragma: keep

#include "ant.h"
#include "bootstrap.h"
#include "internal.h"

#include "modules/buffer.h"
#include "modules/atomics.h"
#include "modules/io.h"
#include "modules/crypto.h"
#include "modules/json.h"
#include "modules/request.h"
#include "modules/response.h"
#include "modules/events.h"
#include "modules/performance.h"
#include "modules/uri.h"
#include "modules/url.h"
#include "modules/reflect.h"
#include "modules/symbol.h"
#include "modules/date.h"
#include "modules/temporal.h"
#include "modules/math.h"
#include "modules/bigint.h"
#include "modules/regex.h"
#include "modules/textcodec.h"
#include "modules/navigator.h"
#include "modules/observable.h"
#include "modules/collections.h"
#include "modules/iterator.h"
#include "modules/generator.h"
#include "modules/domexception.h"
#include "modules/abort.h"
#include "modules/globals.h"
#include "modules/intl.h"
#include "modules/structured-clone.h"
#include "modules/headers.h"
#include "modules/blob.h"
#include "modules/formdata.h"
#include "streams/queuing.h"
#include "streams/readable.h"
#include "streams/writable.h"
#include "streams/transform.h"
#include "streams/codec.h"
#include "streams/compression.h"

#ifdef ANT_WASM_EMBED
#include "cfunc.h"
#include "modules/microtasks.h"
#define NATIVE_ONLY(call)
#else
#include "gc/objects.h"
#include "primordials.h"
#include "modules/builtin.h"
#include "modules/fs.h"
#include "modules/timer.h"
#include "modules/cron.h"
#include "modules/fetch.h"
#include "modules/process.h"
#include "modules/tty.h"
#include "modules/sessionstorage.h"
#include "modules/localstorage.h"
#include "modules/async_context.h"
#include "modules/websocket.h"
#include "modules/eventsource.h"
#ifdef ANT_HAVE_WASM
#include "wasm/wasm.h"
#endif
#include "modules/worker_threads.h"
#include "modules/message_port.h"
#define NATIVE_ONLY(call) call

void ant_bootstrap_realm_intrinsics(ant_t *js) {
  init_symbol_ctor(js);
  init_intrinsic_symbols(js);
  init_iterator_module(js);
  init_generator_module(js);
  init_intl_module(js);
  #ifdef ANT_HAVE_WASM
  init_wasm_module(js);
  #endif
  init_buffer_module(js);
  init_math_module(js);
  init_bigint_module(js);
  init_date_module(js);
  #ifdef ANT_HAVE_TEMPORAL
  init_temporal_module(js);
  #endif
  init_regex_module(js);
  init_collections_module(js);
  init_async_context_module(js);
  init_atomics_module(js);
  init_json_module(js);
  init_reflect_module(js);
  init_uri_module(js);
}

void ant_bootstrap_web_globals(ant_t *js) {
  init_domexception_module(js);
  init_event_classes(js);
  init_abort_module(js);
  init_structured_clone_module(js);
  init_textcodec_module(js);
  init_url_module(js);
  init_queuing_strategies_module(js);
  init_readable_stream_module(js);
  init_writable_stream_module(js);
  init_transform_stream_module(js);
  init_codec_stream_module(js);
  init_compression_stream_module(js);
  init_crypto_module(js);
}

static bool bootstrap_sealed(ant_t *js, bool web) {
  js->primordials = Ant_Value_Undefined;
  for (size_t i = 0; i < ANT_PRIMORDIAL_COUNT; i++) js->primordial_values[i] = Ant_Value_Undefined;
  
  js->Ant = Ant_Object_Create(js);
  js->modules.sealed = true;
  js->web_realms = web;

  init_well_known_symbols(js);
  js_init_function_has_instance(js);
  ant_bootstrap_realm_intrinsics(js);
  if (web) ant_bootstrap_web_globals(js);
  
  if (!js_realm_finish_intrinsics(js)) return false;
  if (is_err(ant_capture_primordials(js))) return false;

  init_console_module(js);
  init_builtin_bare_module(js);

  return !Ant_Exception_Pending(js);
}

bool ant_bootstrap_bare(ant_t *js) {
  return bootstrap_sealed(js, false);
}

bool ant_bootstrap_web(ant_t *js) {
  return bootstrap_sealed(js, true);
}

static inline void finish_bootstrap(ant_t *js) {
  if (is_err(ant_capture_primordials(js))) return;
  gc_pin_existing_objects(js);
  Ant_Builtin_Freeze(js);
}

#endif

void ant_bootstrap_modules(ant_t *js) {
  init_symbol_module(js);
  js_init_function_has_instance(js);
  init_intrinsic_symbols(js);
  #ifdef ANT_WASM_EMBED
  js_set_sym(js, js->Ant, js->sym.toStringTag_sym, Ant_String_FromLiteral(js, "Ant"));
  #endif
  init_iterator_module(js);
  init_generator_module(js);
  NATIVE_ONLY(init_timer_module(js));
  init_domexception_module(js);
  init_globals_module(js);
  init_intl_module(js);
  #ifdef ANT_HAVE_WASM
  init_wasm_module(js);
  #endif
  NATIVE_ONLY(init_builtin_module(js));
  init_buffer_module(js);
  init_structured_clone_module(js);
  init_headers_module(js);
  init_blob_module(js);
  init_formdata_module(js);
  init_math_module(js);
  init_bigint_module(js);
  init_date_module(js);
  NATIVE_ONLY(init_cron_module(js));
  #ifdef ANT_HAVE_TEMPORAL
  init_temporal_module(js);
  #endif
  init_regex_module(js);
  init_collections_module(js);
  NATIVE_ONLY(init_async_context_module(js));
  init_queuing_strategies_module(js);
  init_readable_stream_module(js);
  init_writable_stream_module(js);
  init_transform_stream_module(js);
  init_codec_stream_module(js);
  init_compression_stream_module(js);
  NATIVE_ONLY(init_fs_module(js));
  init_atomics_module(js);
  init_crypto_module(js);
  init_request_module(js);
  init_response_module(js);
  NATIVE_ONLY(init_fetch_module(js));
  init_console_module(js);
  init_json_module(js);
  NATIVE_ONLY(init_process_module(js));
  NATIVE_ONLY(init_tty_module(js));
  init_events_module(js);
  init_abort_module(js);
  NATIVE_ONLY(init_websocket_module(js));
  NATIVE_ONLY(init_message_port_module(js));
  NATIVE_ONLY(init_web_worker_module(js));
  init_performance_module(js);
  init_uri_module(js);
  init_url_module(js);
  init_reflect_module(js);
  init_textcodec_module(js);
  NATIVE_ONLY(init_eventsource_module(js));
  NATIVE_ONLY(init_sessionstorage_module(js));
  NATIVE_ONLY(init_localstorage_module(js));
  init_navigator_module(js);
  init_observable_module(js);
  #ifdef ANT_WASM_EMBED
  js_set(js, js_glob(js), "queueMicrotask", Ant_Function_CreateWithArity(js_queue_microtask, 1));
  #else
  finish_bootstrap(js);
  #endif
}
