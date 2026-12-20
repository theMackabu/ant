#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "modules/stream.h"
#include "child_process_internal.h"

void close_child_pipe(child_process_t *cp, child_stream_kind_t kind, bool stop_read) {
  uv_pipe_t *pipe = NULL;

  if (!cp || !child_stdio_is_pipe(cp, kind)) return;

  pipe = child_pipe(cp, kind);
  if (!pipe || child_is_closed(cp, kind) || uv_is_closing((uv_handle_t *)pipe)) return;

  if (stop_read && kind != CHILD_STREAM_STDIN) {
    uv_read_stop((uv_stream_t *)pipe);
  }

  child_mark_closed(cp, kind);

  if (kind != CHILD_STREAM_STDIN) {
    ant_value_t obj = child_stream_obj(cp, kind);
    if (vtype(obj) == kTypeObject) stream_readable_push(cp->js, obj, Ant_Value_Null, Ant_Value_Undefined);
  }

  child_close_handle(cp, (uv_handle_t *)pipe);
}

static constexpr size_t CHILD_READ_MAX = 1u << 30;

void child_stream_alloc(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  child_process_t *cp = handle->data;

  if (cp->collect_output) {
    bool is_stdout = handle == (uv_handle_t *)&cp->stdout_pipe;
    char *acc = is_stdout ? cp->stdout_buf : cp->stderr_buf;
    size_t acc_len = is_stdout ? cp->stdout_len : cp->stderr_len;
    size_t room = (is_stdout ? cp->stdout_cap : cp->stderr_cap) - acc_len;

    if (room > 0) {
      *buf = uv_buf_init(acc + acc_len, (unsigned int)(room < CHILD_READ_MAX ? room : CHILD_READ_MAX));
      return;
    }
  }

  buf->base = malloc(suggested_size);
#ifdef _WIN32
  buf->len = buf->base ? (ULONG)(suggested_size > (size_t)ULONG_MAX ? ULONG_MAX : suggested_size) : 0;
#else
  buf->len = buf->base ? suggested_size : 0;
#endif
}

static bool child_stream_has_reader(child_process_t *cp, ant_value_t obj) {
  if (!cp->collect_output) return true;
  return
    eventemitter_listener_count(cp->js, obj, "data") > 0 ||
    eventemitter_listener_count(cp->js, obj, "readable") > 0;
}

static void on_child_read(
  uv_stream_t *stream,
  child_stream_kind_t kind,
  ssize_t nread,
  const uv_buf_t *buf
) {
  child_process_t *cp = (child_process_t *)stream->data;
  bool is_stdout = kind == CHILD_STREAM_STDOUT;
  char **acc = is_stdout ? &cp->stdout_buf : &cp->stderr_buf;
  
  size_t *acc_len = is_stdout ? &cp->stdout_len : &cp->stderr_len;
  size_t *acc_cap = is_stdout ? &cp->stdout_cap : &cp->stderr_cap;
  ant_value_t obj = child_stream_obj(cp, kind);
  bool in_place = *acc_len < *acc_cap && buf->base == *acc + *acc_len;

  if (nread > 0) {
    if (in_place) *acc_len += (size_t)nread;
    else if (cp->collect_output && *acc_len + nread > *acc_cap) {
      size_t new_cap = *acc_cap == 0 ? 4096 : *acc_cap * 2;
      while (new_cap < *acc_len + nread) new_cap *= 2;
      char *new_buf = realloc(*acc, new_cap);
      if (new_buf) {
        *acc = new_buf;
        *acc_cap = new_cap;
      }
    }
    if (!in_place && cp->collect_output && *acc && *acc_len + (size_t)nread <= *acc_cap) {
      memcpy(*acc + *acc_len, buf->base, nread);
      *acc_len += nread;
    }

    if (vtype(obj) == kTypeObject && child_stream_has_reader(cp, obj)) {
      ant_value_t chunk = make_buffer_chunk(cp->js, buf->base, (size_t)nread);
      if (is_err(chunk)) {
        GC_ROOT_SAVE(root_mark, cp->js);
        chunk = js_take_thrown(cp->js, chunk);

        GC_ROOT_PIN(cp->js, chunk);
        eventemitter_emit_args(cp->js, obj, "error", &chunk, 1);

        GC_ROOT_RESTORE(cp->js, root_mark);
        close_child_pipe(cp, kind, true);
        child_check_completion(cp);

        if (!in_place) free(buf->base);
        return;
      }

      ant_value_t accepted = stream_readable_push(cp->js, obj, chunk, Ant_Value_Undefined);

      if (!js_truthy(cp->js, accepted)) {
        uv_read_stop(stream);
        if (is_stdout) cp->stdout_read_paused = true;
        else cp->stderr_read_paused = true;
      }
    }
  }

  if (!in_place) free(buf->base);

  if (nread < 0) {
    if (nread != UV_EOF) {
      ant_value_t err_args[1] = { js_mkstr(cp->js, uv_strerror((int)nread), (int)strlen(uv_strerror((int)nread))) };
      if (is_stdout) emit_event(cp, "error", err_args, 1);
      if (vtype(obj) == kTypeObject) eventemitter_emit_args(cp->js, obj, "error", err_args, 1);
    }

    close_child_pipe(cp, kind, true);
    child_check_completion(cp);
  }
}

void child_stream_on_stdout_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  on_child_read(stream, CHILD_STREAM_STDOUT, nread, buf);
}

void child_stream_on_stderr_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  on_child_read(stream, CHILD_STREAM_STDERR, nread, buf);
}

static void child_write_link(child_process_t *cp, child_write_req_t *write) {
  write->prev = NULL;
  write->next = cp->pending_writes;
  if (cp->pending_writes) cp->pending_writes->prev = write;
  cp->pending_writes = write;
}

static void child_write_unlink(child_write_req_t *write) {
  child_process_t *cp = write->cp;

  if (write->prev) write->prev->next = write->next;
  else if (cp && cp->pending_writes == write) cp->pending_writes = write->next;
  if (write->next) write->next->prev = write->prev;

  write->next = NULL;
  write->prev = NULL;
}

static void on_child_write_done(uv_write_t *req, int status) {
  child_write_req_t *write = (child_write_req_t *)req->data;
  child_process_t *cp = NULL;
  ant_value_t callback_args[1];

  if (!write) return;
  cp = write->cp;

  if (is_callable(write->callback)) {
    if (status < 0) {
      callback_args[0] = Ant_Error_Create(
        write->cp->js, JS_ERR_TYPE, uv_strerror(status)
      );
      child_stream_call_callback(
        write->cp->js, write->callback, callback_args, 1
      );
    } else child_stream_call_callback(
      write->cp->js, write->callback, NULL, 0
    );
  } else if (status < 0 && write->cp && !write->cp->suppress_stdin_errors &&
             vtype(write->cp->stdin_obj) == kTypeObject) {
    callback_args[0] = Ant_Error_Create(
      write->cp->js, JS_ERR_TYPE, uv_strerror(status)
    );
    eventemitter_emit_args(
      write->cp->js, write->cp->stdin_obj,
      "error", callback_args, 1
    );
  }

  child_write_unlink(write);
  free(write->data);
  free(write);
  if (cp && !cp->pending_writes && cp->end_stdin_when_writes_finish) {
    cp->end_stdin_when_writes_finish = false;
    (void)child_end_impl(cp);
  }
  try_free_child(cp);
}

ant_value_t child_write_impl(
  ant_t *js,
  child_process_t *cp,
  ant_value_t data_arg,
  ant_value_t callback
) {
  if (cp->stdin_closed) return Ant_Value_False;
  
  const char *data = NULL;
  size_t data_len = 0;
  
  if (vtype(data_arg) == kTypeString) {
    data = js_getstr(js, data_arg, &data_len);
    if (!data) return js_mkerr(js, "Data must be a string or Buffer");
  } else {
    TypedArrayData *ta_data = buffer_get_typedarray_data(data_arg);
    uint8_t *bytes;
    if (!Ant_Buffer_GetViewBytes(ta_data, &bytes, &data_len)) {
      return js_mkerr(js, "Data must be a string or Buffer");
    }
    data = (const char *)bytes;
  }

  child_write_req_t *write = calloc(1, sizeof(*write));
  char *buf_data = data_len ? malloc(data_len) : NULL;
  uv_buf_t buf;
  int result = 0;

  if (!write || (data_len && !buf_data)) {
    free(write); free(buf_data);
    return Ant_Error_CreateOutOfMemory(js);
  }

  if (data_len) memcpy(buf_data, data, data_len);
  write->cp = cp;
  write->callback = callback;
  write->data = buf_data;
  write->req.data = write;

  buf = uv_buf_init(buf_data, (unsigned int)data_len);
  result = uv_write(
    &write->req,
    (uv_stream_t *)&cp->stdin_pipe,
    &buf, 1,
    on_child_write_done
  );

  if (result < 0) {
    free(buf_data);
    free(write);
    return js_mkerr(js, "%s", uv_strerror(result));
  }

  child_write_link(cp, write);
  return Ant_Value_True;
}

ant_value_t child_end_impl(child_process_t *cp) {
  close_child_pipe(cp, CHILD_STREAM_STDIN, false);
  return Ant_Value_Undefined;
}

static uv_handle_t *child_stream_handle(child_process_t *cp, child_stream_kind_t kind) {
  if (!cp) return NULL;
  switch (kind) {
    case CHILD_STREAM_STDIN: return (uv_handle_t *)&cp->stdin_pipe;
    case CHILD_STREAM_STDOUT: return (uv_handle_t *)&cp->stdout_pipe;
    case CHILD_STREAM_STDERR: return (uv_handle_t *)&cp->stderr_pipe;
    default: return NULL;
  }
}

static ant_value_t child_stream_ref(ant_params_t) {
  (void)args; (void)nargs;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  if (!ctx || !ctx->cp) return call_this;

  uv_handle_t *h = child_stream_handle(ctx->cp, ctx->kind);
  if (h && !uv_is_closing(h)) uv_ref(h);
  return call_this;
}

static ant_value_t child_stream_unref(ant_params_t) {
  (void)args; (void)nargs;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  if (!ctx || !ctx->cp) return call_this;

  uv_handle_t *h = child_stream_handle(ctx->cp, ctx->kind);
  if (h && !uv_is_closing(h)) uv_unref(h);
  return call_this;
}

static void child_stream_close(child_stream_ctx_t *ctx) {
  child_process_t *cp = ctx->cp;
  uv_handle_t *h = NULL;

  if (ctx->kind == CHILD_STREAM_STDIN) {
    (void)child_end_impl(cp);
    return;
  }

  h = child_stream_handle(cp, ctx->kind);
  if (h && !uv_is_closing(h)) {
    close_child_pipe(cp, ctx->kind, true);
    child_check_completion(cp);
  }
}

static ant_value_t child_stream__destroy(ant_params_t) {
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);

  if (ctx && ctx->cp) child_stream_close(ctx);
  child_stream_call_callback(js, callback, &error, 1);
  return Ant_Value_Undefined;
}

static ant_value_t child_stream__read(ant_params_t) {
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  child_process_t *cp = NULL;
  bool paused = false;
  uv_read_cb cb = NULL;

  if (!ctx || !ctx->cp) return Ant_Value_Undefined;
  cp = ctx->cp;

  if (ctx->kind == CHILD_STREAM_STDOUT) { paused = cp->stdout_read_paused; cb = child_stream_on_stdout_read; }
  else if (ctx->kind == CHILD_STREAM_STDERR) { paused = cp->stderr_read_paused; cb = child_stream_on_stderr_read; }
  else return Ant_Value_Undefined;

  if (paused && !child_is_closed(cp, ctx->kind)) {
    if (ctx->kind == CHILD_STREAM_STDOUT) cp->stdout_read_paused = false;
    else cp->stderr_read_paused = false;
    uv_read_start((uv_stream_t *)child_pipe(cp, ctx->kind), child_stream_alloc, cb);
  }

  return Ant_Value_Undefined;
}

static ant_value_t child_stream__write(ant_params_t) {
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  ant_value_t result = 0;

  if (!ctx || !ctx->cp) return js_mkerr(js, "Invalid stream context");
  result = child_write_impl(
    js, ctx->cp,
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    callback
  );
  if (is_err(result)) return result;
  if (result == Ant_Value_False) return js_mkerr(js, "write after end");

  return Ant_Value_Undefined;
}

static ant_value_t child_stream__final(ant_params_t) {
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);

  if (ctx && ctx->cp) (void)child_end_impl(ctx->cp);
  child_stream_call_callback(js, callback, NULL, 0);
  return Ant_Value_Undefined;
}

static void child_stream_init_protos(ant_t *js) {
  if (js->builtins.child_readable_proto && js->builtins.child_writable_proto) return;

  js->builtins.child_readable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.child_readable_proto, stream_readable_prototype(js));
  js_set(js, js->builtins.child_readable_proto, "ref", Ant_Function_Create(child_stream_ref));
  js_set(js, js->builtins.child_readable_proto, "unref", Ant_Function_Create(child_stream_unref));
  js_set(js, js->builtins.child_readable_proto, "_destroy", Ant_Function_Create(child_stream__destroy));
  js_set(js, js->builtins.child_readable_proto, "_read", Ant_Function_Create(child_stream__read));

  js->builtins.child_writable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.child_writable_proto, stream_writable_prototype(js));
  js_set(js, js->builtins.child_writable_proto, "ref", Ant_Function_Create(child_stream_ref));
  js_set(js, js->builtins.child_writable_proto, "unref", Ant_Function_Create(child_stream_unref));
  js_set(js, js->builtins.child_writable_proto, "_destroy", Ant_Function_Create(child_stream__destroy));
  js_set(js, js->builtins.child_writable_proto, "_write", Ant_Function_Create(child_stream__write));
  js_set(js, js->builtins.child_writable_proto, "_final", Ant_Function_Create(child_stream__final));
}

ant_value_t child_stream_create_object(ant_t *js, child_process_t *cp, child_stream_kind_t kind) {
  bool writable = kind == CHILD_STREAM_STDIN;
  ant_value_t obj = Ant_Object_CreateBare(js);
  child_stream_ctx_t *ctx = calloc(1, sizeof(child_stream_ctx_t));
  if (!ctx) return Ant_Error_CreateOutOfMemory(js);
  
  ctx->cp = cp;
  ctx->kind = kind;
  
  if (kind == CHILD_STREAM_STDIN) cp->stdin_ctx = ctx;
  else if (kind == CHILD_STREAM_STDOUT) cp->stdout_ctx = ctx;
  else cp->stderr_ctx = ctx;

  child_stream_init_protos(js);
  js_set_proto_init(obj, writable ? js->builtins.child_writable_proto : js->builtins.child_readable_proto);
  js_set_native(obj, ctx, CHILD_STREAM_NATIVE_TAG);

  if (writable) stream_init_writable_object(js, obj, Ant_Value_Undefined);
  else stream_init_readable_object(js, obj, Ant_Value_Undefined);

  return obj;
}
