#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "ptr.h"
#include "errors.h"
#include "internal.h"
#include "descriptors.h"
#include "silver/vm.h"

#include "modules/iterator.h"
#include "modules/assert.h"
#include "modules/microtasks.h"

#include "streams/queue.h"
#include "streams/readable.h"
#include "streams/pipes.h"

bool rs_is_stream(ant_value_t obj) {
  return js_check_brand(obj, BRAND_READABLE_STREAM)
    && rs_get_stream(obj) != NULL;
}

bool rs_is_reader(ant_value_t obj) {
  return js_check_brand(obj, BRAND_READABLE_STREAM_READER)
    && vtype(js_get_slot(obj, SLOT_RS_CLOSED)) == kTypePromise
    && vtype(js_get_slot(obj, SLOT_AUX)) == kTypeArray;
}

bool rs_stream_locked(ant_value_t stream_obj) {
  return rs_is_stream(stream_obj) && rs_is_reader(rs_stream_reader(stream_obj));
}

bool rs_stream_disturbed(ant_value_t stream_obj) {
  rs_stream_t *stream = rs_get_stream(stream_obj);
  return stream && stream->disturbed;
}

bool rs_stream_unusable(ant_value_t stream_obj) {
  return rs_stream_locked(stream_obj) || rs_stream_disturbed(stream_obj);
}

rs_stream_t *rs_get_stream(ant_value_t obj) {
  return (rs_stream_t *)js_get_native(obj, RS_STREAM_NATIVE_TAG);
}

rs_controller_t *rs_get_controller(ant_value_t obj) {
  return (rs_controller_t *)js_get_native(obj, RS_CONTROLLER_NATIVE_TAG);
}

static void rs_stream_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  free(js_get_native(value, RS_STREAM_NATIVE_TAG));
  js_clear_native(value, RS_STREAM_NATIVE_TAG);
}

static void rs_controller_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  rs_controller_t *ctrl = (rs_controller_t *)js_get_native(value, RS_CONTROLLER_NATIVE_TAG);
  if (!ctrl) return;
  free(ctrl->queue_sizes);
  free(ctrl);
  js_clear_native(value, RS_CONTROLLER_NATIVE_TAG);
}

ant_value_t rs_stream_controller(ant_t *js, ant_value_t stream_obj) {
  return js_get_slot(stream_obj, SLOT_ENTRIES);
}

ant_value_t rs_stream_reader(ant_value_t stream_obj) {
  return js_get_slot(stream_obj, SLOT_CTOR);
}

ant_value_t rs_stream_error(ant_value_t stream_obj) {
  return js_get_slot(stream_obj, SLOT_AUX);
}

static inline ant_value_t rs_ctrl_stream(ant_value_t ctrl_obj) {
  return js_get_slot(ctrl_obj, SLOT_ENTRIES);
}

static inline ant_value_t rs_ctrl_pull(ant_value_t ctrl_obj) {
  return js_get_slot(ctrl_obj, SLOT_RS_PULL);
}

static inline ant_value_t rs_ctrl_cancel(ant_value_t ctrl_obj) {
  return js_get_slot(ctrl_obj, SLOT_RS_CANCEL);
}

ant_value_t rs_ctrl_size(ant_value_t ctrl_obj) {
  return js_get_slot(ctrl_obj, SLOT_RS_SIZE);
}

static inline ant_value_t rs_ctrl_queue(ant_t *js, ant_value_t ctrl_obj) {
  return js_get_slot(ctrl_obj, SLOT_AUX);
}

ant_value_t rs_reader_stream(ant_value_t reader_obj) {
  return js_get_slot(reader_obj, SLOT_ENTRIES);
}

ant_value_t rs_reader_closed(ant_value_t reader_obj) {
  return js_get_slot(reader_obj, SLOT_RS_CLOSED);
}

ant_value_t rs_reader_reqs(ant_value_t reader_obj) {
  return js_get_slot(reader_obj, SLOT_AUX);
}

bool rs_reader_has_reqs(ant_t *js, ant_value_t reader_obj) {
  rs_stream_t *stream = rs_get_stream(rs_reader_stream(reader_obj));
  return stream && stream->pending_reads > 0;
}

void rs_ctrl_queue_push(ant_t *js, ant_value_t ctrl_obj, rs_controller_t *ctrl, ant_value_t value) {
  ant_value_t arr = rs_ctrl_queue(js, ctrl_obj);
  if (vtype(arr) != kTypeArray) return;
  js_arr_push(js, arr, value);
  ctrl->queue_count++;
}

ant_offset_t rs_ctrl_queue_len(ant_t *js, ant_value_t ctrl_obj) {
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  return ctrl ? ctrl->queue_count : 0;
}

static void rs_reader_reqs_push(ant_t *js, rs_stream_t *stream, ant_value_t reader_obj, ant_value_t promise) {
  ant_value_t arr = rs_reader_reqs(reader_obj);
  if (vtype(arr) != kTypeArray) return;
  js_arr_push(js, arr, promise);
  stream->pending_reads++;
}

void rs_default_controller_call_pull_if_needed(ant_t *js, ant_value_t controller_obj);
bool rs_default_controller_can_close_or_enqueue(rs_controller_t *ctrl, rs_stream_t *stream);

void rs_default_controller_clear_algorithms(ant_value_t ctrl_obj) {
  js_set_slot(ctrl_obj, SLOT_RS_PULL, Ant_Value_Undefined);
  js_set_slot(ctrl_obj, SLOT_RS_CANCEL, Ant_Value_Undefined);
  js_set_slot(ctrl_obj, SLOT_RS_SIZE, Ant_Value_Undefined);
}

static double rs_default_controller_get_desired_size(rs_controller_t *ctrl, rs_stream_t *stream) {
  if (!stream) return 0;
  if (stream->state == RS_STATE_ERRORED) return -1;
  if (stream->state == RS_STATE_CLOSED) return 0;
  return ctrl->strategy_hwm - ctrl->queue_total_size;
}

static bool rs_default_controller_wants_chunk(rs_controller_t *ctrl, rs_stream_t *stream) {
  if (!rs_default_controller_can_close_or_enqueue(ctrl, stream)) return false;
  return stream->pending_reads > 0 || rs_default_controller_get_desired_size(ctrl, stream) > 0;
}

static bool rs_default_controller_should_call_pull(ant_t *js, rs_controller_t *ctrl, rs_stream_t *stream, ant_value_t ctrl_obj) {
  return ctrl->started && rs_default_controller_wants_chunk(ctrl, stream);
}

bool rs_controller_wants_chunk(ant_value_t ctrl_obj) {
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  return ctrl && rs_default_controller_wants_chunk(ctrl, rs_get_stream(rs_ctrl_stream(ctrl_obj)));
}

bool rs_default_controller_can_close_or_enqueue(rs_controller_t *ctrl, rs_stream_t *stream) {
  if (!ctrl || !stream) return false;
  if (ctrl->close_requested) return false;
  if (stream->state != RS_STATE_READABLE) return false;
  return true;
}

void rs_fulfill_read_request(ant_t *js, ant_value_t stream_obj, ant_value_t chunk, bool done) {
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream || stream->pending_reads == 0) return;

  ant_value_t reader_obj = rs_stream_reader(stream_obj);
  if (!rs_is_reader(reader_obj)) return;
  
  ant_value_t promise = Stream_Queue_Shift(rs_reader_reqs(reader_obj), &stream->read_reqs_head);
  if (vtype(promise) == kTypeUndefined) return;
  stream->pending_reads--;
  
  ant_value_t result = js_iter_result(js, !done, chunk);
  js_resolve_promise(js, promise, result);
}

void rs_default_reader_error_read_requests(ant_t *js, ant_value_t reader_obj, ant_value_t e) {
  rs_stream_t *stream = rs_get_stream(rs_reader_stream(reader_obj));
  if (!stream) return;

  ant_value_t arr = rs_reader_reqs(reader_obj);
  uint32_t len = Stream_Queue_Len(arr, stream->read_reqs_head);
  for (uint32_t i = 0; i < len; i++)
    js_reject_promise(js, Stream_Queue_At(arr, stream->read_reqs_head, i), e);

  Stream_Queue_Clear(arr, &stream->read_reqs_head);
  stream->pending_reads = 0;
}

static inline ant_value_t rs_release_reader_lock(ant_t *js, ant_value_t reader_obj) {
  ant_value_t stream_obj = rs_reader_stream(reader_obj);
  if (!rs_is_stream(stream_obj)) return Ant_Value_Undefined;
  rs_stream_t *stream = rs_get_stream(stream_obj);

  if (rs_reader_has_reqs(js, reader_obj)) {
    ant_value_t release_err = Ant_Error_Create(js, JS_ERR_TYPE, "Reader was released");
    rs_default_reader_error_read_requests(js, reader_obj, release_err);
  }

  ant_value_t new_closed = js_mkpromise(js);
  ant_value_t release_err = Ant_Error_Create(js, JS_ERR_TYPE, "Reader was released");

  if (stream->state == RS_STATE_READABLE) {
    ant_value_t old_closed = rs_reader_closed(reader_obj);
    js_reject_promise(js, old_closed, release_err);
    promise_mark_handled(old_closed);
  }

  js_reject_promise(js, new_closed, release_err);
  promise_mark_handled(new_closed);
  js_set_slot_wb(js, reader_obj, SLOT_RS_CLOSED, new_closed);

  js_set_slot(stream_obj, SLOT_CTOR, Ant_Value_Undefined);
  js_set_slot(reader_obj, SLOT_ENTRIES, Ant_Value_Undefined);

  return Ant_Value_Undefined;
}

static ant_value_t rs_async_iter_release(ant_params_t) {
  return rs_release_reader_lock(js, args[0]);
}

static void rs_finish_iter_read(ant_t *js, ant_value_t reader) {
  if (js_get_slot(reader, SLOT_ITER_STATE) != Ant_Value_True) return;
  js_set_slot(reader, SLOT_ITER_STATE, Ant_Value_False);
  queue_microtask_with_args(js, Ant_Function_Create(rs_async_iter_release), &reader, 1);
}

void readable_stream_close(ant_t *js, ant_value_t stream_obj) {
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream) return;
  stream->state = RS_STATE_CLOSED;

  ant_value_t reader_obj = rs_stream_reader(stream_obj);
  if (rs_is_reader(reader_obj)) {
    ant_value_t arr = rs_reader_reqs(reader_obj);
    uint32_t len = Stream_Queue_Len(arr, stream->read_reqs_head);
    if (len) rs_finish_iter_read(js, reader_obj);
    
    for (uint32_t i = 0; i < len; i++) {
      ant_value_t result = js_iter_result(js, false, Ant_Value_Undefined);
      js_resolve_promise(js, Stream_Queue_At(arr, stream->read_reqs_head, i), result);
    }
    
    Stream_Queue_Clear(arr, &stream->read_reqs_head);
    stream->pending_reads = 0;
    js_resolve_promise(js, rs_reader_closed(reader_obj), Ant_Value_Undefined);
  }
}

void readable_stream_error(ant_t *js, ant_value_t stream_obj, ant_value_t e) {
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream || stream->state != RS_STATE_READABLE) return;
  
  stream->state = RS_STATE_ERRORED;
  js_set_slot_wb(js, stream_obj, SLOT_AUX, e);

  ant_value_t reader_obj = rs_stream_reader(stream_obj);
  if (rs_is_reader(reader_obj)) {
    if (stream->pending_reads) rs_finish_iter_read(js, reader_obj);
    js_reject_promise(js, rs_reader_closed(reader_obj), e);
    rs_default_reader_error_read_requests(js, reader_obj, e);
  }
}

ant_value_t rs_cancel_resolve(ant_params_t) {
  ant_value_t p = js_get_slot(call_func, SLOT_DATA);
  js_resolve_promise(js, p, Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

ant_value_t rs_cancel_reject(ant_params_t) {
  ant_value_t p = js_get_slot(call_func, SLOT_DATA);
  js_reject_promise(js, p, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

ant_value_t readable_stream_cancel(ant_t *js, ant_value_t stream_obj, ant_value_t reason) {
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream) return Ant_Value_Undefined;
  stream->disturbed = true;

  if (stream->state == RS_STATE_CLOSED) {
    ant_value_t p = js_mkpromise(js);
    js_resolve_promise(js, p, Ant_Value_Undefined);
    return p;
  }
  if (stream->state == RS_STATE_ERRORED) {
    ant_value_t p = js_mkpromise(js);
    js_reject_promise(js, p, rs_stream_error(stream_obj));
    return p;
  }

  readable_stream_close(js, stream_obj);

  ant_value_t ctrl_obj = rs_stream_controller(js, stream_obj);
  ant_value_t cancel_fn = rs_ctrl_cancel(ctrl_obj);
  ant_value_t result = Ant_Value_Undefined;
  if (is_callable(cancel_fn)) {
    ant_value_t cancel_args[1] = { reason };
    result = sv_vm_call(js->vm, js, cancel_fn, ctrl_obj, cancel_args, 1, NULL, Ant_Value_Undefined);
  }
  
  rs_default_controller_clear_algorithms(ctrl_obj);
  ant_value_t p = js_mkpromise(js);

  result = js_promise_adopt_thenable(js, result);
  if (is_err(result)) js_reject_promise(js, p, result);
  else if (vtype(result) == kTypePromise) {
    ant_value_t res_fn = js_heavy_mkfun(js, rs_cancel_resolve, p);
    ant_value_t rej_fn = js_heavy_mkfun(js, rs_cancel_reject, p);
    Ant_Promise_Observe(js, result, res_fn, rej_fn);
  } else js_resolve_promise(js, p, Ant_Value_Undefined);

  return p;
}

static ant_value_t rs_pull_resolve_handler(ant_params_t) {
  ant_value_t ctrl_obj = js_get_slot(call_func, SLOT_DATA);
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return Ant_Value_Undefined;
  ctrl->pulling = false;
  if (ctrl->pull_again) {
    ctrl->pull_again = false;
    rs_default_controller_call_pull_if_needed(js, ctrl_obj);
  }
  return Ant_Value_Undefined;
}

static ant_value_t rs_pull_reject_handler(ant_params_t) {
  ant_value_t ctrl_obj = js_get_slot(call_func, SLOT_DATA);
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return Ant_Value_Undefined;
  ant_value_t stream_obj = rs_ctrl_stream(ctrl_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (stream && stream->state == RS_STATE_READABLE)
    readable_stream_error(js, stream_obj, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

void rs_default_controller_call_pull_if_needed(ant_t *js, ant_value_t controller_obj) {
  rs_controller_t *ctrl = rs_get_controller(controller_obj);
  if (!ctrl) return;
  
  ant_value_t stream_obj = rs_ctrl_stream(controller_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream) return;

  if (!rs_default_controller_should_call_pull(js, ctrl, stream, controller_obj)) return;
  if (ctrl->pulling) { ctrl->pull_again = true; return; }
  ctrl->pulling = true;

  ant_value_t pull_fn = rs_ctrl_pull(controller_obj);
  if (is_callable(pull_fn)) {
    ant_value_t args[1] = { controller_obj };
    ant_value_t result = sv_vm_call(js->vm, js, pull_fn, Ant_Value_Undefined, args, 1, NULL, Ant_Value_Undefined);

    result = js_promise_adopt_thenable(js, result);
    if (vtype(result) == kTypePromise) {
      ant_value_t resolve_fn = js_heavy_mkfun(js, rs_pull_resolve_handler, controller_obj);
      ant_value_t reject_fn = js_heavy_mkfun(js, rs_pull_reject_handler, controller_obj);
      Ant_Promise_Observe(js, result, resolve_fn, reject_fn);
    } else if (is_err(result)) {
      ant_value_t err = js_take_thrown(js, result);
      if (stream->state == RS_STATE_READABLE) readable_stream_error(js, stream_obj, err);
    } else {
      ant_value_t resolved = js_mkpromise(js);
      js_resolve_promise(js, resolved, Ant_Value_Undefined);
      ant_value_t resolve_fn = js_heavy_mkfun(js, rs_pull_resolve_handler, controller_obj);
      ant_value_t reject_fn = js_heavy_mkfun(js, rs_pull_reject_handler, controller_obj);
      Ant_Promise_Observe(js, resolved, resolve_fn, reject_fn);
    }
  } else ctrl->pulling = false;
}

ant_value_t rs_default_reader_read(ant_t *js, ant_value_t reader_obj) {
  ant_value_t stream_obj = rs_reader_stream(reader_obj);
  
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream) return js_mkerr_typed(js, JS_ERR_TYPE, "Reader has no stream");

  stream->disturbed = true;
  if (stream->state != RS_STATE_READABLE) rs_finish_iter_read(js, reader_obj);
  
  if (stream->state == RS_STATE_CLOSED) {
    ant_value_t p = js_mkpromise(js);
    js_resolve_promise(js, p, js_iter_result(js, false, Ant_Value_Undefined));
    return p;
  }
  
  if (stream->state == RS_STATE_ERRORED) {
    ant_value_t p = js_mkpromise(js);
    js_reject_promise(js, p, rs_stream_error(stream_obj));
    return p;
  }

  ant_value_t ctrl_obj = rs_stream_controller(js, stream_obj);
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  
  if (ctrl && ctrl->queue_count > 0) {
    ant_value_t chunk = Stream_Queue_Shift(rs_ctrl_queue(js, ctrl_obj), &ctrl->queue_head);
    ctrl->queue_count--;
    double chunk_size = 1;
    
    Stream_Sizes_Shift(ctrl->queue_sizes, &ctrl->queue_sizes_len, &ctrl->queue_sizes_head, &chunk_size);
    ctrl->queue_total_size -= chunk_size;
    
    if (ctrl->queue_total_size < 0) ctrl->queue_total_size = 0;
    bool should_close = ctrl->close_requested && ctrl->queue_count == 0;
    ant_value_t p = js_mkpromise(js);
    js_resolve_promise(js, p, js_iter_result(js, true, chunk));
    
    if (should_close) {
      rs_default_controller_clear_algorithms(ctrl_obj);
      readable_stream_close(js, stream_obj);
    } else rs_default_controller_call_pull_if_needed(js, ctrl_obj);

    return p;
  }

  ant_value_t p = js_mkpromise(js);
  rs_reader_reqs_push(js, stream, reader_obj, p);
  rs_default_controller_call_pull_if_needed(js, ctrl_obj);
  
  return p;
}

static ant_value_t js_rs_controller_get_desired_size(ant_params_t) {
  rs_controller_t *ctrl = rs_get_controller(call_this);
  if (!ctrl) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStreamDefaultController");
  
  ant_value_t stream_obj = rs_ctrl_stream(call_this);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  
  if (!stream || stream->state == RS_STATE_ERRORED) return Ant_Value_Null;
  return Ant_Value_FromNumber(rs_default_controller_get_desired_size(ctrl, stream));
}

static ant_value_t js_rs_controller_close(ant_params_t) {
  rs_controller_t *ctrl = rs_get_controller(call_this);
  if (!ctrl) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStreamDefaultController");
  
  ant_value_t stream_obj = rs_ctrl_stream(call_this);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  
  if (!rs_default_controller_can_close_or_enqueue(ctrl, stream))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The stream is not in a state that permits close");
  
  ctrl->close_requested = true;
  if (ctrl->queue_count == 0 && !(ctrl->in_enqueue && ctrl->defer_close)) {
    rs_default_controller_clear_algorithms(call_this);
    readable_stream_close(js, stream_obj);
  }
  
  return Ant_Value_Undefined;
}

static ant_value_t rs_take_size_error(ant_t *js, ant_value_t stream_obj) {
  ant_value_t err = js_take_thrown(js, Ant_Value_Undefined);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  return stream && stream->state == RS_STATE_ERRORED ? rs_stream_error(stream_obj) : err;
}

static ant_value_t js_rs_controller_enqueue(ant_params_t) {
  rs_controller_t *ctrl = rs_get_controller(call_this);
  if (!ctrl) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStreamDefaultController");
  
  ant_value_t stream_obj = rs_ctrl_stream(call_this);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  
  if (!rs_default_controller_can_close_or_enqueue(ctrl, stream))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The stream is not in a state that permits enqueue");

  ant_value_t chunk = (nargs > 0) ? args[0] : Ant_Value_Undefined;

  if (stream->pending_reads > 0) {
    rs_fulfill_read_request(js, stream_obj, chunk, false);
    rs_default_controller_call_pull_if_needed(js, call_this);
    return Ant_Value_Undefined;
  }

  double chunk_size = 1;
  ant_value_t size_fn = rs_ctrl_size(call_this);
  ctrl->in_enqueue = true;
  
  if (is_callable(size_fn)) {
    ant_value_t size_args[1] = { chunk };
    ant_value_t size_result = sv_vm_call(js->vm, js, size_fn, Ant_Value_Undefined, size_args, 1, NULL, Ant_Value_Undefined);
    if (is_err(size_result)) {
      ant_value_t err = Ant_Exception_Pending(js) ? js_take_thrown(js, size_result) : size_result;
      if (stream && stream->state == RS_STATE_ERRORED) err = rs_stream_error(stream_obj);
      ctrl->in_enqueue = false;
      readable_stream_error(js, stream_obj, err);
      return js_throw(js, err);
    }
    
    if (vtype(size_result) == kTypeNumber) chunk_size = Ant_Value_AsNumberUnchecked(size_result);
    else chunk_size = js_to_number(js, size_result);
  }
  ctrl->in_enqueue = false;

  if (chunk_size < 0 || chunk_size != chunk_size || chunk_size == (double)INFINITY) {
    ant_value_t err = Ant_Exception_Pending(js) ? rs_take_size_error(js, stream_obj) : Ant_Error_Create(js, JS_ERR_RANGE,
      "The return value of a queuing strategy's size function must be a finite, non-NaN, non-negative number");
    readable_stream_error(js, stream_obj, err);
    return js_throw(js, err);
  }

  rs_ctrl_queue_push(js, call_this, ctrl, chunk);
  if (ctrl->queue_sizes_len >= ctrl->queue_sizes_cap) {
    uint32_t new_cap = ctrl->queue_sizes_cap ? ctrl->queue_sizes_cap * 2 : 8;
    double *ns = realloc(ctrl->queue_sizes, new_cap * sizeof(double));
    if (ns) { ctrl->queue_sizes = ns; ctrl->queue_sizes_cap = new_cap; }
  }
  if (ctrl->queue_sizes_len < ctrl->queue_sizes_cap)
    ctrl->queue_sizes[ctrl->queue_sizes_len++] = chunk_size;
  ctrl->queue_total_size += chunk_size;
  rs_default_controller_call_pull_if_needed(js, call_this);
  return Ant_Value_Undefined;
}

void rs_controller_error(ant_t *js, ant_value_t ctrl_obj, ant_value_t e) {
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return;

  ant_value_t stream_obj = rs_ctrl_stream(ctrl_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!stream || stream->state != RS_STATE_READABLE) return;

  ctrl->queue_total_size = 0;
  ctrl->queue_sizes_len = 0;
  ctrl->queue_sizes_head = 0;

  rs_default_controller_clear_algorithms(ctrl_obj);
  readable_stream_error(js, stream_obj, e);
}

static ant_value_t js_rs_controller_error(ant_params_t) {
  if (!rs_get_controller(call_this)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStreamDefaultController");
  rs_controller_error(js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

ant_value_t rs_controller_enqueue(ant_t *js, ant_value_t ctrl_obj, ant_value_t chunk) {
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return Ant_Value_Undefined;
  
  ant_value_t stream_obj = rs_ctrl_stream(ctrl_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!rs_default_controller_can_close_or_enqueue(ctrl, stream))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The stream is not in a state that permits enqueue");

  if (stream->pending_reads > 0) {
    rs_fulfill_read_request(js, stream_obj, chunk, false);
    rs_default_controller_call_pull_if_needed(js, ctrl_obj);
    return Ant_Value_Undefined;
  }

  double chunk_size = 1;
  ant_value_t size_fn = rs_ctrl_size(ctrl_obj);
  ctrl->in_enqueue = true;
  if (is_callable(size_fn)) {
    ant_value_t size_args[1] = { chunk };
    ant_value_t size_result = sv_vm_call(js->vm, js, size_fn, Ant_Value_Undefined, size_args, 1, NULL, Ant_Value_Undefined);
    if (is_err(size_result)) {
      ant_value_t err = Ant_Exception_Pending(js) ? js_take_thrown(js, size_result) : size_result;
      if (stream && stream->state == RS_STATE_ERRORED)
        err = rs_stream_error(stream_obj);
      ctrl->in_enqueue = false;
      readable_stream_error(js, stream_obj, err);
      return js_throw(js, err);
    }
    if (vtype(size_result) == kTypeNumber) chunk_size = Ant_Value_AsNumberUnchecked(size_result);
    else chunk_size = js_to_number(js, size_result);
  }
  ctrl->in_enqueue = false;

  if (chunk_size < 0 || chunk_size != chunk_size || chunk_size == (double)INFINITY) {
    ant_value_t err = Ant_Exception_Pending(js) ? rs_take_size_error(js, stream_obj) : Ant_Error_Create(js, JS_ERR_RANGE,
      "The return value of a queuing strategy's size function must be a finite, non-NaN, non-negative number");
    readable_stream_error(js, stream_obj, err);
    return js_throw(js, err);
  }

  rs_ctrl_queue_push(js, ctrl_obj, ctrl, chunk);
  if (ctrl->queue_sizes_len >= ctrl->queue_sizes_cap) {
    uint32_t new_cap = ctrl->queue_sizes_cap ? ctrl->queue_sizes_cap * 2 : 4;
    double *new_sizes = realloc(ctrl->queue_sizes, new_cap * sizeof(double));
    if (new_sizes) { ctrl->queue_sizes = new_sizes; ctrl->queue_sizes_cap = new_cap; }
  }
  
  if (ctrl->queue_sizes_len < ctrl->queue_sizes_cap)
    ctrl->queue_sizes[ctrl->queue_sizes_len++] = chunk_size;
  ctrl->queue_total_size += chunk_size;
  rs_default_controller_call_pull_if_needed(js, ctrl_obj);
  return Ant_Value_Undefined;
}

void rs_controller_close(ant_t *js, ant_value_t ctrl_obj) {
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return;
  
  ant_value_t stream_obj = rs_ctrl_stream(ctrl_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (!rs_default_controller_can_close_or_enqueue(ctrl, stream)) return;
  ctrl->close_requested = true;
  
  if (ctrl->queue_count == 0 && !(ctrl->in_enqueue && ctrl->defer_close)) {
    rs_default_controller_clear_algorithms(ctrl_obj);
    readable_stream_close(js, stream_obj);
  }
}

static ant_value_t js_rs_reader_get_closed(ant_params_t) {
  return rs_reader_closed(call_this);
}

static ant_value_t js_rs_reader_read(ant_params_t) {
  ant_value_t stream_obj = rs_reader_stream(call_this);
  if (!rs_is_stream(stream_obj))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot read from a released reader");
  return rs_default_reader_read(js, call_this);
}

static inline ant_value_t js_rs_reader_release_lock(ant_params_t) {
  return rs_release_reader_lock(js, call_this);
}

static ant_value_t js_rs_reader_cancel(ant_params_t) {
  ant_value_t stream_obj = rs_reader_stream(call_this);
  if (!rs_is_stream(stream_obj)) {
    ant_value_t p = js_mkpromise(js);
    js_reject_promise(js, p, Ant_Error_Create(js, JS_ERR_TYPE, "Cannot cancel a released reader"));
    return p;
  }
  ant_value_t reason = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  return readable_stream_cancel(js, stream_obj, reason);
}

ant_value_t rs_reader_create(ant_t *js, ant_value_t stream_obj, ant_value_t new_target) {
  if (!rs_is_stream(stream_obj))
    return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStreamDefaultReader argument must be a ReadableStream");
    
  rs_stream_t *stream = rs_get_stream(stream_obj);
  if (rs_is_reader(rs_stream_reader(stream_obj)))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_STATE", "ReadableStream is already locked to a reader");

  ant_value_t closed = js_mkpromise(js);
  promise_mark_handled(closed);
  
  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t proto = js_instance_proto_from_new_target(js, js->builtins.reader_proto, new_target);
  
  js_reserve_slots(obj, 4);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_READABLE_STREAM_READER));
  js_set_slot_wb(js, obj, SLOT_ENTRIES, stream_obj);
  js_set_slot_wb(js, obj, SLOT_RS_CLOSED, closed);
  js_set_slot_wb(js, obj, SLOT_AUX, Ant_Array_Create(js));
  js_set_slot_wb(js, stream_obj, SLOT_CTOR, obj);

  if (stream->state == RS_STATE_CLOSED)
    js_resolve_promise(js, closed, Ant_Value_Undefined);
  else if (stream->state == RS_STATE_ERRORED)
    js_reject_promise(js, closed, rs_stream_error(stream_obj));

  return obj;
}

ant_value_t js_rs_reader_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStreamDefaultReader constructor requires 'new'");
  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStreamDefaultReader requires a stream argument");
  return rs_reader_create(js, args[0], call_new_target);
}

static ant_value_t js_rs_get_locked(ant_params_t) {
  rs_stream_t *stream = rs_get_stream(call_this);
  if (!stream) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStream");
  return Ant_Value_FromBool(rs_is_reader(rs_stream_reader(call_this)));
}

static ant_value_t js_rs_cancel(ant_params_t) {
  rs_stream_t *stream = rs_get_stream(call_this);
  if (!stream) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStream");
  if (rs_is_reader(rs_stream_reader(call_this))) {
    ant_value_t p = js_mkpromise(js);
    js_reject_promise(js, p, Ant_Error_Create(js, JS_ERR_TYPE, "Cannot cancel a locked ReadableStream"));
    return p;
  }
  ant_value_t reason = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  return readable_stream_cancel(js, call_this, reason);
}

static ant_value_t js_rs_get_reader(ant_params_t) {
  rs_stream_t *stream = rs_get_stream(call_this);
  if (!stream) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid ReadableStream");

  if (nargs > 0 && is_object_type(args[0])) {
    ant_value_t mode = js_get(js, args[0], "mode");
    if (!is_undefined(mode)) {
      ant_value_t mode_str_v = mode;
      if (vtype(mode) != kTypeString) {
        mode_str_v = js_tostring_val(js, mode);
        if (is_err(mode_str_v)) return mode_str_v;
      }
      size_t mode_len;
      const char *mode_str = js_getstr(js, mode_str_v, &mode_len);
      if (mode_str && mode_len == 4 && memcmp(mode_str, "byob", 4) == 0)
        return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStreamBYOBReader is not yet implemented");
      return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid reader mode");
    }
  }

  return rs_reader_create(js, call_this, Ant_Value_Undefined);
}

static ant_value_t rs_async_iter_done(ant_params_t) {
  return js_iter_result(js, false, Ant_Value_Undefined);
}

static ant_value_t rs_async_iter_finished(ant_t *js) {
  ant_value_t promise = js_mkpromise(js);
  js_resolve_promise(js, promise, js_iter_result(js, false, Ant_Value_Undefined));
  return promise;
}

static ant_value_t js_rs_async_iter_next(ant_params_t) {
  ant_value_t reader = js_get_slot(call_this, SLOT_DATA);
  if (!rs_is_reader(reader)) return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStream async iterator has no reader");
  if (!rs_is_stream(rs_reader_stream(reader))) return rs_async_iter_finished(js);
  return rs_default_reader_read(js, reader);
}

static ant_value_t js_rs_async_iter_return(ant_params_t) {
  ant_value_t reader = js_get_slot(call_this, SLOT_DATA);
  if (!rs_is_reader(reader) || !rs_is_stream(rs_reader_stream(reader))) return rs_async_iter_finished(js);

  ant_value_t stream_obj = rs_reader_stream(reader);
  ant_value_t reason = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  
  GC_ROOT_SCOPE(mark, js);
  ant_value_t cancelled = readable_stream_cancel(js, stream_obj, reason);
  GC_ROOT_PIN(js, cancelled);
  
  rs_release_reader_lock(js, reader);
  return js_promise_react(js, cancelled, Ant_Function_Create(rs_async_iter_done), Ant_Value_Undefined);
}

static ant_value_t js_rs_values(ant_params_t) {
  ant_value_t reader = js_rs_get_reader(js, NULL, 0, Ant_Value_Undefined, call_this, call_func);
  if (is_err(reader)) return reader;

  ant_value_t iterator = Ant_Object_CreateBare(js);
  js_set_proto_init(iterator, js->builtins.rs_async_iter_proto);
  js_set_slot_wb(js, iterator, SLOT_DATA, reader);
  js_set_slot(reader, SLOT_ITER_STATE, Ant_Value_True);
  
  return iterator;
}

static ant_value_t rs_start_resolve_handler(ant_params_t) {
  ant_value_t ctrl_obj = js_get_slot(call_func, SLOT_DATA);
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  
  if (!ctrl) return Ant_Value_Undefined;
  ctrl->started = true;
  ctrl->pulling = false;
  ctrl->pull_again = false;
  rs_default_controller_call_pull_if_needed(js, ctrl_obj);
  
  return Ant_Value_Undefined;
}

static ant_value_t rs_start_reject_handler(ant_params_t) {
  ant_value_t ctrl_obj = js_get_slot(call_func, SLOT_DATA);
  rs_controller_t *ctrl = rs_get_controller(ctrl_obj);
  if (!ctrl) return Ant_Value_Undefined;
  
  ant_value_t stream_obj = rs_ctrl_stream(ctrl_obj);
  rs_stream_t *stream = rs_get_stream(stream_obj);
  
  if (stream && stream->state == RS_STATE_READABLE) readable_stream_error(
    js, stream_obj, 
    nargs > 0 ? args[0] : Ant_Value_Undefined
  );
    
  return Ant_Value_Undefined;
}

static ant_value_t setup_default_controller(
  ant_t *js, ant_value_t stream_obj, ant_value_t pull_fn, 
  ant_value_t cancel_fn, ant_value_t size_fn, double hwm
) {
  rs_controller_t *ctrl = calloc(1, sizeof(rs_controller_t));
  if (!ctrl) return Ant_Error_CreateOutOfMemory(js);
  ctrl->strategy_hwm = hwm;

  ant_value_t ctrl_obj = Ant_Object_CreateBare(js);
  js_reserve_slots(ctrl_obj, 6);
  
  js_set_proto_init(ctrl_obj, js->builtins.controller_proto);
  js_set_slot(ctrl_obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_READABLE_STREAM_CONTROLLER));
  js_set_native(ctrl_obj, ctrl, RS_CONTROLLER_NATIVE_TAG);
  
  js_set_slot_wb(js, ctrl_obj, SLOT_ENTRIES, stream_obj);
  js_set_slot_wb(js, ctrl_obj, SLOT_RS_PULL, pull_fn);
  js_set_slot_wb(js, ctrl_obj, SLOT_RS_CANCEL, cancel_fn);
  js_set_slot_wb(js, ctrl_obj, SLOT_RS_SIZE, size_fn);
  js_set_slot_wb(js, ctrl_obj, SLOT_AUX, Ant_Array_Create(js));
  js_set_finalizer(ctrl_obj, rs_controller_finalize);
  js_set_slot_wb(js, stream_obj, SLOT_ENTRIES, ctrl_obj);
  
  return ctrl_obj;
}

static ant_value_t js_rs_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStream constructor requires 'new'");

  ant_value_t underlying_source = Ant_Value_Undefined;
  bool is_bytes_source = false;
  if (nargs > 0 && !is_undefined(args[0])) {
    if (is_null(args[0]))
      return js_mkerr_typed(js, JS_ERR_TYPE, "The underlying source cannot be null");
    underlying_source = args[0];
  }

  if (is_object_type(underlying_source)) {
  ant_value_t type_val = js_get(js, underlying_source, "type");
  if (!is_undefined(type_val)) {
    ant_value_t coerced = type_val;
    if (vtype(type_val) != kTypeString) {
      coerced = js_tostring_val(js, type_val);
      if (is_err(coerced)) return coerced;
    }
    size_t tlen;
    const char *tstr = js_getstr(js, coerced, &tlen);
    if (tstr && tlen == 5 && memcmp(tstr, "bytes", 5) == 0) {
      // TODO: accept byte sources, but currently back them with the default
      // controller path until BYOB readers/controllers are implemented
      is_bytes_source = true;
    } else return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid type is specified");
  }}

  ant_value_t strategy = Ant_Value_Undefined;
  if (nargs > 1 && !is_undefined(args[1]) && !is_null(args[1]))
    strategy = args[1];

  double hwm = 1;
  if (is_object_type(strategy)) {
    ant_value_t hwm_val = js_get(js, strategy, "highWaterMark");
    if (is_err(hwm_val)) return hwm_val;
    if (!is_undefined(hwm_val)) {
      hwm = js_to_number(js, hwm_val);
      if (hwm != hwm || hwm < 0) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid highWaterMark");
    }
  }

  ant_value_t size_fn = Ant_Value_Undefined;
  if (is_object_type(strategy)) {
    ant_value_t s = js_get(js, strategy, "size");
    if (is_err(s)) return s;
    if (!is_undefined(s)) {
      if (!is_callable(s)) return js_mkerr_typed(js, JS_ERR_TYPE, "size must be a function");
      size_fn = s;
    }
  }

  rs_stream_t *st = calloc(1, sizeof(rs_stream_t));
  if (!st) return Ant_Error_CreateOutOfMemory(js);
  st->state = RS_STATE_READABLE;

  ant_value_t obj = Ant_Object_CreateBare(js);
  js_reserve_slots(obj, 3);
  
  ant_value_t proto = js_instance_proto_from_new_target(js, js->builtins.rs_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_READABLE_STREAM));
  js_set_native(obj, st, RS_STREAM_NATIVE_TAG);
  js_set_finalizer(obj, rs_stream_finalize);

  if (is_bytes_source)
    js_set(js, obj, "supportsBYOB", Ant_Value_False);

  ant_value_t pull_fn = Ant_Value_Undefined;
  ant_value_t cancel_fn = Ant_Value_Undefined;
  ant_value_t start_fn = Ant_Value_Undefined;

  if (is_object_type(underlying_source)) {
    ant_value_t pv = js_get(js, underlying_source, "pull");
    if (is_err(pv)) return pv;
    if (!is_undefined(pv)) {
      if (!is_callable(pv)) return js_mkerr_typed(js, JS_ERR_TYPE, "pull must be a function");
      pull_fn = pv;
    }
    ant_value_t cv = js_get(js, underlying_source, "cancel");
    if (is_err(cv)) return cv;
    if (!is_undefined(cv)) {
      if (!is_callable(cv)) return js_mkerr_typed(js, JS_ERR_TYPE, "cancel must be a function");
      cancel_fn = cv;
    }
    ant_value_t sv = js_get(js, underlying_source, "start");
    if (is_err(sv)) return sv;
    if (!is_undefined(sv)) {
      if (!is_callable(sv)) return js_mkerr_typed(js, JS_ERR_TYPE, "start must be a function");
      start_fn = sv;
    }
  }

  ant_value_t ctrl_obj = setup_default_controller(js, obj, pull_fn, cancel_fn, size_fn, hwm);
  if (is_err(ctrl_obj)) return ctrl_obj;

  if (is_callable(start_fn)) {
    ant_value_t start_args[1] = { ctrl_obj };
    ant_value_t start_result = sv_vm_call(js->vm, js, start_fn, underlying_source, start_args, 1, NULL, Ant_Value_Undefined);
    if (is_err(start_result)) return start_result;

    start_result = js_promise_adopt_thenable(js, start_result);
    if (vtype(start_result) == kTypePromise) {
      ant_value_t resolve_fn = js_heavy_mkfun(js, rs_start_resolve_handler, ctrl_obj);
      ant_value_t reject_fn = js_heavy_mkfun(js, rs_start_reject_handler, ctrl_obj);
      Ant_Promise_Observe(js, start_result, resolve_fn, reject_fn);
    }

    if (vtype(start_result) != kTypePromise) {
      ant_value_t resolved = js_mkpromise(js);
      js_resolve_promise(js, resolved, Ant_Value_Undefined);
      ant_value_t res_fn = js_heavy_mkfun(js, rs_start_resolve_handler, ctrl_obj);
      ant_value_t rej_fn = js_heavy_mkfun(js, rs_start_reject_handler, ctrl_obj);
      Ant_Promise_Observe(js, resolved, res_fn, rej_fn);
    }
  } else {
    ant_value_t resolved = js_mkpromise(js);
    js_resolve_promise(js, resolved, Ant_Value_Undefined);
    ant_value_t res_fn = js_heavy_mkfun(js, rs_start_resolve_handler, ctrl_obj);
    ant_value_t rej_fn = js_heavy_mkfun(js, rs_start_reject_handler, ctrl_obj);
    Ant_Promise_Observe(js, resolved, res_fn, rej_fn);
  }

  return obj;
}

ant_value_t rs_create_stream(ant_t *js, ant_value_t pull_fn, ant_value_t cancel_fn, double hwm) {
  rs_stream_t *st = calloc(1, sizeof(rs_stream_t));
  if (!st) return Ant_Error_CreateOutOfMemory(js);
  st->state = RS_STATE_READABLE;

  ant_value_t obj = Ant_Object_CreateBare(js);
  js_reserve_slots(obj, 3);
  
  js_set_proto_init(obj, js->builtins.rs_proto);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_READABLE_STREAM));
  js_set_native(obj, st, RS_STREAM_NATIVE_TAG);
  js_set_finalizer(obj, rs_stream_finalize);

  ant_value_t ctrl_obj = setup_default_controller(js, obj, pull_fn, cancel_fn, Ant_Value_Undefined, hwm);
  if (is_err(ctrl_obj)) return ctrl_obj;

  ant_value_t resolved = js_mkpromise(js);
  js_resolve_promise(js, resolved, Ant_Value_Undefined);
  ant_value_t res_fn = js_heavy_mkfun(js, rs_start_resolve_handler, ctrl_obj);
  ant_value_t rej_fn = js_heavy_mkfun(js, rs_start_reject_handler, ctrl_obj);
  Ant_Promise_Observe(js, resolved, res_fn, rej_fn);

  return obj;
}

static ant_value_t rs_from_promise(ant_t *js, ant_value_t value) {
  return js_promise_assimilate_awaitable(js, value);
}

static ant_value_t rs_from_on_step(ant_params_t) {
  ant_value_t ctrl_obj = js_get_slot(call_func, SLOT_DATA);
  ant_value_t result = nargs > 0 ? args[0] : Ant_Value_Undefined;
  
  if (!is_object_type(result))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t done = js_getprop_fallback(js, result, "done");
  if (is_err(done)) return done;

  if (js_truthy(js, done)) {
    rs_controller_close(js, ctrl_obj);
    return Ant_Value_Undefined;
  }

  ant_value_t value = js_getprop_fallback(js, result, "value");
  if (is_err(value)) return value;

  ant_value_t enqueued = rs_controller_enqueue(js, ctrl_obj, value);
  return is_err(enqueued) ? enqueued : Ant_Value_Undefined;
}

static ant_value_t rs_from_on_return(ant_params_t) {
  if (nargs < 1 || !is_object_type(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");
  return Ant_Value_Undefined;
}

static ant_value_t rs_from_pull(ant_params_t) {
  ant_value_t record = js_get_slot(call_func, SLOT_DATA);
  ant_value_t iterator = js_get_slot(record, SLOT_DATA);
  ant_value_t next_fn = js_get_slot(record, SLOT_AUX);
  ant_value_t ctrl_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (!is_callable(next_fn))
    return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next is not a function");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t result = sv_vm_call(js->vm, js, next_fn, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  GC_ROOT_PIN(js, result);

  ant_value_t promise = is_err(result) ? result : rs_from_promise(js, result);
  GC_ROOT_PIN(js, promise);
  
  if (!is_err(promise)) {
    ant_value_t on_step = js_heavy_mkfun(js, rs_from_on_step, ctrl_obj);
    GC_ROOT_PIN(js, on_step);
    promise = js_promise_then(js, promise, on_step, Ant_Value_Undefined);
  }

  return promise;
}

static ant_value_t rs_from_cancel(ant_params_t) {
  ant_value_t record = js_get_slot(call_func, SLOT_DATA);
  ant_value_t iterator = js_get_slot(record, SLOT_DATA);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;

  ant_value_t return_fn = js_getprop_fallback(js, iterator, "return");
  if (is_err(return_fn)) return return_fn;
  if (vtype(return_fn) == kTypeUndefined || vtype(return_fn) == kTypeNull) return Ant_Value_Undefined;
  if (!is_callable(return_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t result = sv_vm_call(js->vm, js, return_fn, iterator, &reason, 1, NULL, Ant_Value_Undefined);
  GC_ROOT_PIN(js, result);

  ant_value_t promise = is_err(result) ? result : rs_from_promise(js, result);
  GC_ROOT_PIN(js, promise);
  
  if (!is_err(promise)) {
    ant_value_t on_return = js_heavy_mkfun(js, rs_from_on_return, Ant_Value_Undefined);
    GC_ROOT_PIN(js, on_return);
    promise = js_promise_then(js, promise, on_return, Ant_Value_Undefined);
  }

  return promise;
}

static ant_value_t js_rs_from(ant_params_t) {
  ant_value_t iterable = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(iterable) && vtype(iterable) != kTypeString)
    return js_mkerr_typed(js, JS_ERR_TYPE, "ReadableStream.from requires an iterable or async iterable");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t iterator = js_get_async_iterator(js, iterable);
  GC_ROOT_PIN(js, iterator);
  
  if (is_err(iterator)) return iterator;

  ant_value_t next_fn = js_getprop_fallback(js, iterator, "next");
  GC_ROOT_PIN(js, next_fn);
  
  if (is_err(next_fn)) return next_fn;

  ant_value_t record = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, record);
  js_set_slot_wb(js, record, SLOT_DATA, iterator);
  js_set_slot_wb(js, record, SLOT_AUX, next_fn);

  ant_value_t pull_fn = js_heavy_mkfun(js, rs_from_pull, record);
  GC_ROOT_PIN(js, pull_fn);
  ant_value_t cancel_fn = js_heavy_mkfun(js, rs_from_cancel, record);
  GC_ROOT_PIN(js, cancel_fn);

  ant_value_t stream = rs_create_stream(js, pull_fn, cancel_fn, 0);
  
  return stream;
}

void init_readable_stream_module(ant_t *js) {
  ant_value_t g = js_glob(js);

  js->builtins.controller_proto = Ant_Object_CreateBare(js);
  js_set_getter_desc(js, js->builtins.controller_proto, "desiredSize", 11, Ant_Function_Create(js_rs_controller_get_desired_size), JS_DESC_C);
  js_set(js, js->builtins.controller_proto, "close", Ant_Function_Create(js_rs_controller_close));
  js_set_descriptor(js, js->builtins.controller_proto, "close", 5, JS_DESC_W | JS_DESC_C);
  js_set(js, js->builtins.controller_proto, "enqueue", Ant_Function_Create(js_rs_controller_enqueue));
  js_set_descriptor(js, js->builtins.controller_proto, "enqueue", 7, JS_DESC_W | JS_DESC_C);
  js_set(js, js->builtins.controller_proto, "error", Ant_Function_Create(js_rs_controller_error));
  js_set_descriptor(js, js->builtins.controller_proto, "error", 5, JS_DESC_W | JS_DESC_C);
  js_set_tostringtag(js, js->builtins.controller_proto, js_mkstr(js, "ReadableStreamDefaultController", 31));

  ant_value_t ctrl_ctor = Ant_Function_CreateIntrinsicConstructor(js, Ant_Error_IllegalConstructor, js->builtins.controller_proto, "ReadableStreamDefaultController", 0);
  js_set(js, g, "ReadableStreamDefaultController", ctrl_ctor);
  js_set_descriptor(js, g, "ReadableStreamDefaultController", 31, JS_DESC_W | JS_DESC_C);

  js->builtins.reader_proto = Ant_Object_CreateBare(js);
  js_set_getter_desc(js, js->builtins.reader_proto, "closed", 6, Ant_Function_Create(js_rs_reader_get_closed), JS_DESC_C);
  js_set(js, js->builtins.reader_proto, "read", Ant_Function_Create(js_rs_reader_read));
  js_set_descriptor(js, js->builtins.reader_proto, "read", 4, JS_DESC_W | JS_DESC_C);
  js_set(js, js->builtins.reader_proto, "releaseLock", Ant_Function_Create(js_rs_reader_release_lock));
  js_set_descriptor(js, js->builtins.reader_proto, "releaseLock", 11, JS_DESC_W | JS_DESC_C);
  js_set(js, js->builtins.reader_proto, "cancel", Ant_Function_Create(js_rs_reader_cancel));
  js_set_descriptor(js, js->builtins.reader_proto, "cancel", 6, JS_DESC_W | JS_DESC_C);
  js_set_tostringtag(js, js->builtins.reader_proto, js_mkstr(js, "ReadableStreamDefaultReader", 27));

  ant_value_t reader_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_rs_reader_ctor, js->builtins.reader_proto, "ReadableStreamDefaultReader", 1);
  js_set(js, g, "ReadableStreamDefaultReader", reader_ctor);
  js_set_descriptor(js, g, "ReadableStreamDefaultReader", 27, JS_DESC_W | JS_DESC_C);

  js->builtins.rs_async_iter_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.rs_async_iter_proto, js->sym.async_iterator_proto);
  defmethod(js, js->builtins.rs_async_iter_proto, "next", 4, Ant_Function_Create(js_rs_async_iter_next));
  defmethod(js, js->builtins.rs_async_iter_proto, "return", 6, Ant_Function_Create(js_rs_async_iter_return));

  js->builtins.rs_proto = Ant_Object_CreateBare(js);
  js_set_getter_desc(js, js->builtins.rs_proto, "locked", 6, Ant_Function_Create(js_rs_get_locked), JS_DESC_C);
  js_set(js, js->builtins.rs_proto, "cancel", Ant_Function_Create(js_rs_cancel));
  js_set_descriptor(js, js->builtins.rs_proto, "cancel", 6, JS_DESC_W | JS_DESC_C);
  js_set(js, js->builtins.rs_proto, "getReader", Ant_Function_Create(js_rs_get_reader));
  js_set_descriptor(js, js->builtins.rs_proto, "getReader", 9, JS_DESC_W | JS_DESC_C);
  init_pipes_proto(js, js->builtins.rs_proto);
  
  js_set(js, js->builtins.rs_proto, "values", Ant_Function_Create(js_rs_values));
  js_set_descriptor(js, js->builtins.rs_proto, "values", 6, JS_DESC_W | JS_DESC_C);
  defalias_sym_of(js, js->builtins.rs_proto, js->sym.asyncIterator_sym, "values");
  js_set_tostringtag(js, js->builtins.rs_proto, js_mkstr(js, "ReadableStream", 14));

  ant_value_t rs_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_rs_ctor, js->builtins.rs_proto, "ReadableStream", 0);
  defmethod(js, js_as_obj(rs_ctor), "from", 4, Ant_Function_CreateWithArity(js_rs_from, 1));
  js_set(js, g, "ReadableStream", rs_ctor);
  js_set_descriptor(js, g, "ReadableStream", 14, JS_DESC_W | JS_DESC_C);
}
