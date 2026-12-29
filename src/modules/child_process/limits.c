#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <string.h>

#include "modules/abort.h"
#include "modules/microtasks.h"
#include "silver/engine.h"
#include "child_process_internal.h"

int child_signal(child_process_t *cp, int signal) {
  int result = ant_process_stage_kill(&cp->process, signal);
  if (result == 0) js_set(cp->js, cp->child_obj, "killed", Ant_Value_True);
  return result;
}

static void child_stop(child_process_t *cp) {
  child_signal(cp, cp->kill_signal);
  if (!cp->collect_output) return;

  close_child_pipe(cp, CHILD_STREAM_STDOUT, true);
  close_child_pipe(cp, CHILD_STREAM_STDERR, true);
  child_check_completion(cp);
}

static void child_timed_out(uv_timer_t *timer) {
  child_process_t *cp = timer->data;
  ANT_HOST_CALLBACK(cp->js, cp->child_obj);
  child_stop(cp);
}

static ant_value_t child_aborted(ant_params_t) {
  child_process_t *cp = get_child_process(js_func_data(call_func));
  if (!cp || cp->exited || child_signal(cp, cp->kill_signal) != 0) return Ant_Value_Undefined;

  eventemitter_report_error(js, cp->child_obj, abort_signal_make_error(js, cp->abort_signal));
  if ((cp = get_child_process(js_func_data(call_func)))) child_stop(cp);
  return Ant_Value_Undefined;
}

void child_limits_start(child_process_t *cp, const child_options_t *options) {
  ant_t *js = cp->js;
  cp->kill_signal = options->kill_signal;
  cp->max_buffer = options->max_buffer;

  if (options->timeout > 0) {
    uv_timer_init(js->loop, &cp->timer);
    cp->timer.data = cp;
    cp->timer_open = true;
    uv_timer_start(&cp->timer, child_timed_out, options->timeout, 0);
  }

  if (is_undefined(options->signal)) return;
  cp->abort_signal = options->signal;
  cp->abort_listener = js_heavy_mkfun(js, child_aborted, cp->child_obj);
  if (abort_signal_is_aborted(cp->abort_signal)) queue_next_tick(js, cp->abort_listener);
  else abort_signal_add_listener(js, cp->abort_signal, cp->abort_listener);
}

void child_timer_stop(child_process_t *cp) {
  if (!cp->timer_open) return;
  cp->timer_open = false;
  uv_timer_stop(&cp->timer);
  child_close_handle(cp, (uv_handle_t *)&cp->timer);
}

void child_abort_stop(child_process_t *cp) {
  if (is_undefined(cp->abort_signal)) return;
  abort_signal_remove_listener(cp->js, cp->abort_signal, cp->abort_listener);
  cp->abort_signal = Ant_Value_Undefined;
  cp->abort_listener = Ant_Value_Undefined;
}

static size_t text_prefix(const char *bytes, size_t len, size_t limit) {
  size_t units = 0, i = 0;
  for (; i < len; i++) {
    unsigned char byte = (unsigned char)bytes[i];
    units += ((byte & 0xC0) != 0x80) + (byte >= 0xF0);
    if (units > limit) break;
  }
  return i;
}

bool child_limit_output(child_process_t *cp, child_stream_kind_t kind, size_t added) {
  bool is_stdout = kind == CHILD_STREAM_STDOUT;
  size_t *len = is_stdout ? &cp->stdout_len : &cp->stderr_len;
  if (!cp->collect_output || *len <= cp->max_buffer) return false;

  bool text = !strcasecmp(cp->output_encoding, "utf8") || !strcasecmp(cp->output_encoding, "utf-8");
  const char *bytes = is_stdout ? cp->stdout_buf : cp->stderr_buf;
  size_t before = *len - added, room = cp->max_buffer - before;
  *len = before + (text ? text_prefix(bytes + before, added, room) : room);

  char message[64];
  snprintf(message, sizeof(message), "%s maxBuffer length exceeded", is_stdout ? "stdout" : "stderr");
  ant_value_t props = Ant_Object_CreateBare(cp->js);
  js_set(cp->js, props, "code", Ant_String_FromLiteral(cp->js, "ERR_CHILD_PROCESS_STDIO_MAXBUFFER"));
  cp->exec_spawn_error = Ant_Error_CreateWithProps(cp->js, JS_ERR_RANGE, props, message);

  child_stop(cp);
  return true;
}
