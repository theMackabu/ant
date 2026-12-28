#include <stdint.h>
#include <stdlib.h>

#include "errors.h"
#include "esm/exports.h"
#include "esm/links.h"
#include "esm/library.h"
#include "esm/loader.h"
#include "modules/globals.h"
#include "modules/process.h"
#include "modules/vm.h"
#include "value.h"

void js_esm_cleanup_module_cache(ant_t *js) {}
void ant_host_modules_destroy(ant_t *js) {}

bool js_is_namespace_object(ant_value_t obj) { return false; }
bool esm_has_export(ant_t *js, ant_value_t ns, const char *name, size_t len) { return false; }
ant_value_t esm_check_initialized(ant_t *js, ant_value_t obj, const char *interned) { return Ant_Value_Undefined; }
ant_value_t esm_missing_export_error(ant_t *js, ant_value_t ns, const char *name, size_t len) { return Ant_Value_Undefined; }
ant_value_t esm_import_default(ant_t *js, ant_value_t ns) { return ns; }
ant_value_t esm_import_undefined(ant_t *js, ant_value_t ns, const char *name, uint32_t len) { return Ant_Value_Undefined; }
ant_value_t esm_link_export(ant_t *js, ant_value_t source, ant_value_t target, const esm_link_t *link, bool loaded) { return Ant_Value_Undefined; }
ant_value_t esm_export_write_interned(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value) { return Ant_Value_Undefined; }
ant_value_t esm_export_write(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value) { return Ant_Value_Undefined; }

void esm_predeclare_exports(ant_t *js, sv_ast_t *program, ant_value_t ns) {}
void emit_process_event(ant_t *js, const char *event_type, ant_value_t *args, int nargs) {}
void process_exit_with(ant_t *js, int status) { exit(status); }
uint32_t process_env_generation(void) { return 0; }

bool process_has_event_listeners(ant_t *js, const char *event_type) { return false; }
bool process_report_uncaught_exception(ant_t *js) { return false; }
bool process_report_unhandled_rejection(ant_t *js, ant_value_t promise, ant_value_t reason) { return false; }
void process_report_rejection_handled(ant_t *js, ant_value_t promise, ant_value_t reason) { js_fire_rejection_handled(js, promise, reason); }

int process_run_exit_handlers(ant_t *js, int status) { return status; }
uint64_t ant_worker_thread_id(ant_t *js) { return 0; }

ant_value_t js_esm_import_sync(ant_t *js, ant_value_t specifier) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "module imports are not available in @antjs.org/wasm");
}

ant_value_t js_esm_import_sync_typed(ant_t *js, ant_value_t specifier, const char *type, size_t type_len) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "module imports are not available in @antjs.org/wasm");
}

ant_value_t js_esm_import_dynamic_ex(
  ant_t *js, ant_value_t specifier, const char *base_path, ant_value_t attrs, ant_value_t *out_tla_promise
) {
  *out_tla_promise = Ant_Value_Undefined;
  return js_mkerr_typed(js, JS_ERR_TYPE, "module imports are not available in @antjs.org/wasm" );
}

ant_value_t js_esm_resolve_specifier(ant_t *js, ant_value_t specifier, const char *base_path) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "module imports are not available in @antjs.org/wasm");
}

ant_value_t js_vm_dynamic_import(
  ant_t *js, sv_code_unit_t *unit, ant_value_t specifier, ant_value_t options
) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "module imports are not available in @antjs.org/wasm");
}
