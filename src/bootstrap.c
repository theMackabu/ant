#include <compat.h> // IWYU pragma: keep

#include "ant.h"
#include "bootstrap.h"
#include "gc/objects.h"
#include "internal.h"
#include "primordials.h"

#include "modules/builtin.h"
#include "modules/buffer.h"
#include "modules/atomics.h"
#include "modules/io.h"
#include "modules/fs.h"
#include "modules/crypto.h"
#include "modules/timer.h"
#include "modules/cron.h"
#include "modules/json.h"
#include "modules/fetch.h"
#include "modules/request.h"
#include "modules/response.h"
#include "modules/process.h"
#include "modules/tty.h"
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
#include "modules/sessionstorage.h"
#include "modules/localstorage.h"
#include "modules/navigator.h"
#include "modules/observable.h"
#include "modules/collections.h"
#include "modules/microtasks.h"
#include "modules/iterator.h"
#include "modules/generator.h"
#include "modules/websocket.h"
#include "modules/eventsource.h"
#include "modules/domexception.h"
#include "modules/abort.h"
#include "modules/globals.h"
#include "modules/intl.h"
#include "wasm/wasm.h"
#include "modules/structured-clone.h"
#include "modules/worker_threads.h"
#include "modules/message_port.h"
#include "modules/headers.h"
#include "modules/blob.h"
#include "modules/formdata.h"
#include "streams/queuing.h"
#include "streams/readable.h"
#include "streams/writable.h"
#include "streams/transform.h"
#include "streams/codec.h"
#include "streams/compression.h"

void ant_bootstrap_realm_intrinsics(ant_t *js) {
  init_symbol_ctor(js);
  init_intrinsic_symbols(js);
  init_iterator_module(js);
  init_generator_module(js);
  init_intl_module(js);
  init_wasm_module(js);
  init_buffer_module(js);
  init_math_module(js);
  init_bigint_module(js);
  init_date_module(js);
  #ifdef ANT_HAVE_TEMPORAL
  init_temporal_module(js);
  #endif
  init_regex_module(js);
  init_collections_module(js);
  init_atomics_module(js);
  init_json_module(js);
  init_reflect_module(js);
  init_uri_module(js);
}

static ant_value_t bare_get_async_context(ant_params_t) {
  return js->async_context;
}

static ant_value_t bare_set_async_context(ant_params_t) {
  js->async_context = nargs ? args[0] : Ant_Value_Undefined;
  return Ant_Value_Undefined;
}

static ant_value_t bare_queue_next_tick(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0])) return js_mkerr(js, "next tick requires a callback");
  queue_next_tick(js, args[0]);
  return Ant_Value_Undefined;
}

bool ant_bootstrap_bare(ant_t *js) {
  js->primordials = Ant_Value_Undefined;
  for (size_t i = 0; i < ANT_PRIMORDIAL_COUNT; i++) js->primordial_values[i] = Ant_Value_Undefined;
  
  js->Ant = Ant_Object_Create(js);
  js->modules.sealed = true;

  init_well_known_symbols(js);
  js_init_function_has_instance(js);
  ant_bootstrap_realm_intrinsics(js);
  
  if (!js_realm_finish_intrinsics(js)) return false;
  if (is_err(ant_capture_primordials(js))) return false;

  init_console_module(js);
  js_set_global_builtin(js, "__antGetAsyncContext", Ant_Function_Create(bare_get_async_context));
  js_set_global_builtin(js, "__antSetAsyncContext", Ant_Function_Create(bare_set_async_context));
  js_set_global_builtin(js, "__antQueueNextTick", Ant_Function_Create(bare_queue_next_tick));
  return !Ant_Exception_Pending(js);
}

static inline void finish_bootstrap(ant_t *js) {
  if (is_err(ant_capture_primordials(js))) return;
  gc_pin_existing_objects(js);
  builtin_object_freeze(js, &js->Ant, 1, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);
}

void ant_bootstrap_modules(ant_t *js) {
  init_symbol_module(js);
  js_init_function_has_instance(js);
  init_intrinsic_symbols(js);
  init_iterator_module(js);
  init_generator_module(js);
  init_timer_module(js);
  init_domexception_module(js);
  init_globals_module(js);
  init_intl_module(js);
  init_wasm_module(js);
  init_builtin_module(js);
  init_buffer_module(js);
  init_structured_clone_module(js);
  init_headers_module(js);
  init_blob_module(js);
  init_formdata_module(js);
  init_math_module(js);
  init_bigint_module(js);
  init_date_module(js);
  init_cron_module(js);
  #ifdef ANT_HAVE_TEMPORAL
  init_temporal_module(js);
  #endif
  init_regex_module(js);
  init_collections_module(js);
  init_queuing_strategies_module(js);
  init_readable_stream_module(js);
  init_writable_stream_module(js);
  init_transform_stream_module(js);
  init_codec_stream_module(js);
  init_compression_stream_module(js);
  init_fs_module(js);
  init_atomics_module(js);
  init_crypto_module(js);
  init_request_module(js);
  init_response_module(js);
  init_fetch_module(js);
  init_console_module(js);
  init_json_module(js);
  init_process_module(js);
  init_tty_module(js);
  init_events_module(js);
  init_abort_module(js);
  init_websocket_module(js);
  init_message_port_module(js);
  init_web_worker_module(js);
  init_performance_module(js);
  init_uri_module(js);
  init_url_module(js);
  init_reflect_module(js);
  init_textcodec_module(js);
  init_eventsource_module(js);
  init_sessionstorage_module(js);
  init_localstorage_module(js);
  init_navigator_module(js);
  init_observable_module(js);
  finish_bootstrap(js);
}
