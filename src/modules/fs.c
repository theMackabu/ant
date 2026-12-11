// TODO: split into multiple files src/fs 

#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stddefer.h>
#include <limits.h>
#include <math.h>
#include <sys/stat.h>
#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#include <poll.h>
#endif
#include <uthash.h>
#include <errno.h>

#include "ant.h"
#include "list.h"
#include "cfunc.h"
#include "ptr.h"
#include "utf8.h"
#include "utils.h"
#include "base64.h"
#include "errors.h"
#include "modules/process.h"
#include "watch.h"
#include "internal.h"
#include "descriptors.h"

#include "gc.h"
#include "gc/uv.h"
#include "gc/roots.h"
#include "gc/modules.h"
#include "silver/call.h"

#include "loop.h"
#include "modules/fs.h"
#include "modules/date.h"
#include "modules/buffer.h"
#include "modules/abort.h"
#include "modules/events.h"
#include "modules/stream.h"
#include "modules/url.h"
#include "modules/iterator.h"
#include "esm/loader.h"
#include "esm/commonjs.h"

typedef enum {
  FS_ENC_NONE = 0,
  FS_ENC_UTF8,
  FS_ENC_UTF16LE,
  FS_ENC_LATIN1,
  FS_ENC_BASE64,
  FS_ENC_BASE64URL,
  FS_ENC_HEX,
  FS_ENC_ASCII,
} fs_encoding_t;

typedef enum {
  FS_OP_READ,
  FS_OP_WRITE,
  FS_OP_UNLINK,
  FS_OP_MKDIR,
  FS_OP_RMDIR,
  FS_OP_STAT,
  FS_OP_READ_BYTES,
  FS_OP_EXISTS,
  FS_OP_READDIR,
  FS_OP_ACCESS,
  FS_OP_REALPATH,
  FS_OP_WRITE_FD,
  FS_OP_READ_FD,
  FS_OP_OPEN,
  FS_OP_CLOSE,
  FS_OP_MKDTEMP,
  FS_OP_CHMOD,
  FS_OP_RENAME,
  FS_OP_SYMLINK,
  FS_OP_LINK,
  FS_OP_FSYNC,
  FS_OP_OPENDIR,
  FS_OP_DIR_READ,
  FS_OP_DIR_CLOSE,
  FS_OP_DIR_ITER_NEXT,
  FS_OP_DIR_ITER_RETURN,
  FS_OP_DIR_ITER_CLOSE,
  FS_OP_STREAM_READ,
  FS_OP_STREAM_CLOSE
} fs_op_type_t;

struct fs_request_s {
  fs_request_t *next;
  fs_request_t **pprev;
  
  uv_fs_t uv_req;
  ant_value_t promise;
  ant_value_t target_buffer;
  ant_value_t callback_fn;
  ant_value_t owner;
  ant_value_t signal;
  ant_value_t stream_error;

  char *path;
  char *path2;
  char *data;
  char *error_msg;
  const char *syscall;
  size_t data_len;
  size_t data_cap;
  size_t buf_offset;

  fs_op_type_t op_type;
  fs_encoding_t encoding;
  uv_file fd;

  int completed;
  int failed;
  int recursive;
  int error_code;
  int with_file_types;
  bool buffer_encoding;
  bool bigint;
  bool retried;
  bool stream_destroy_pending;
  ant_value_t stream_fd;
  fs_request_t *dir_next;
};

typedef struct {
  const char *data;
  size_t len;
} fs_write_data_t;

static bool fs_view_bytes(ant_value_t value, uint8_t **bytes, size_t *len) {
  TypedArrayData *ta = buffer_get_typedarray_data(value);
  DataViewData *dv = ta ? NULL : buffer_get_dataview_data(value);
  if (ta) Ant_Buffer_GetViewBytes(ta, bytes, len);
  else if (dv) Ant_Buffer_GetViewBytes(dv, bytes, len);
  else return false;
  return true;
}

typedef struct {
  double offset;
  double length;
  int64_t position;
} fs_io_args_t;

typedef enum {
  FS_IO_OK,
  FS_IO_BAD_OFFSET,
  FS_IO_BAD_LENGTH,
} fs_io_window_t;

static fs_io_args_t fs_io_args_init(void) {
  return (fs_io_args_t){ .offset = (double)NAN, .length = (double)NAN, .position = -1 };
}

static double fs_number_or_nan(ant_value_t value) {
  return vtype(value) == kTypeNumber ? Ant_Value_AsNumberUnchecked(value) : (double)NAN;
}

static void fs_io_args_from_options(ant_t *js, ant_value_t options, fs_io_args_t *io) {
  io->offset = fs_number_or_nan(js_get(js, options, "offset"));
  io->length = fs_number_or_nan(js_get(js, options, "length"));
  ant_value_t position = js_get(js, options, "position");
  if (vtype(position) == kTypeNumber) io->position = (int64_t)Ant_Value_AsNumberUnchecked(position);
}

static void fs_io_args_from_list(ant_args_t, int first, fs_io_args_t *io) {
  if (nargs > first) io->offset = fs_number_or_nan(args[first]);
  if (nargs > first + 1) io->length = fs_number_or_nan(args[first + 1]);
  if (nargs > first + 2 && vtype(args[first + 2]) == kTypeNumber) io->position = (int64_t)Ant_Value_AsNumberUnchecked(args[first + 2]);
}

static fs_io_window_t fs_io_window(const fs_io_args_t *io, size_t buf_len, size_t *offset, size_t *length) {
  double off = isnan(io->offset) ? 0 : io->offset;
  if (!(off >= 0 && off <= (double)buf_len)) return FS_IO_BAD_OFFSET;
  *offset = (size_t)off;

  size_t room = buf_len - *offset;
  double len = isnan(io->length) ? (double)room : io->length;
  
  if (!(len >= 0 && len <= (double)room)) return FS_IO_BAD_LENGTH;
  *length = (size_t)len;
  
  return FS_IO_OK;
}

static ant_value_t fs_get_write_data_arg(
  ant_t *js,
  ant_value_t value,
  const char *fn_name,
  fs_write_data_t *out
) {
  out->data = NULL;
  out->len = 0;

  if (vtype(value) == kTypeString) {
    out->data = js_getstr(js, value, &out->len);
    if (!out->data) return js_mkerr(js, "Failed to get string");
    return Ant_Value_Undefined;
  }

  uint8_t *bytes;
  if (!fs_view_bytes(value, &bytes, &out->len))
    return js_mkerr(js, "%s() data must be a Buffer, TypedArray, DataView, or string", fn_name);

  out->data = (const char *)bytes;
  return Ant_Value_Undefined;
}

typedef enum {
  FS_WATCH_MODE_EVENT = 0,
  FS_WATCH_MODE_STAT
} fs_watch_mode_t;

typedef union {
  uv_fs_event_t event;
  uv_fs_poll_t poll;
} fs_watcher_handle_t;

struct fs_watcher_s {
  fs_watcher_t *next;
  fs_watcher_t **pprev;
  
  ant_value_t obj;
  ant_value_t callback;
  fs_watcher_handle_t handle;
  uv_stat_t last_stat;  
  char *path;
  
  bool last_stat_valid;
  bool closing;
  bool handle_closed;
  bool finalized;
  bool persistent;
  bool buffer_encoding;
  
  fs_watch_mode_t mode;
};

static inline ant_t *fs_req_isolate(fs_request_t *req) {
  return Ant_Loop_Isolate(req->uv_req.loop);
}

static inline ant_t *fs_watcher_isolate(fs_watcher_t *watcher) {
  return Ant_Loop_Isolate(((uv_handle_t *)&watcher->handle)->loop);
}

typedef struct {
  bool persistent;
  bool recursive;
  bool buffer_encoding;
  ant_value_t listener;
} fs_watch_options_t;

typedef struct {
  bool persistent;
  unsigned int interval_ms;
  ant_value_t listener;
} fs_watchfile_options_t;

typedef struct {
  int64_t sec;
  int64_t nsec;
} fs_stat_time_t;

typedef struct {
  mode_t mode;
  uint64_t dev, ino, nlink, uid, gid, rdev, size, blksize, blocks;
  fs_stat_time_t atime, mtime, ctime, birthtime;
} fs_stat_fields_t;

static constexpr uint32_t FS_WATCHER_NATIVE_TAG = Ant_NativeTag("FSWT");
static constexpr uint32_t FS_FILEHANDLE_NATIVE_TAG = Ant_NativeTag("FSFH");
static constexpr uint32_t FS_DIR_NATIVE_TAG = Ant_NativeTag("FSDR");

static fs_watcher_t *fs_watcher_data(ant_value_t value) {
  return (fs_watcher_t *)js_get_native(value, FS_WATCHER_NATIVE_TAG);
}

static void fs_add_active_watcher(fs_watcher_t *watcher) {
  if (watcher) Ant_List_Insert(&fs_watcher_isolate(watcher)->fs_watchers, watcher);
}

static ant_value_t fs_call_callback(ant_t *js, ant_value_t fn, ant_args_t) {
  ant_value_t result = Ant_Error_CallCallback(js, fn, Ant_Value_Undefined, args, nargs);
  process_report_uncaught_exception_if_pending(js);
  return result;
}

#define FS_WRITE_FLAGS (O_WRONLY | O_CREAT | O_TRUNC)
#define FS_APPEND_FLAGS (O_WRONLY | O_CREAT | O_APPEND)

static int parse_open_flags(ant_t *js, ant_value_t arg);
static bool fs_open_flags_of(ant_t *js, ant_value_t arg, int *out);
static ant_value_t fs_coerce_path(ant_t *js, ant_value_t arg);
static bool fs_buffer_encoding(ant_t *js, ant_value_t options);
static ant_value_t fs_path_result(ant_t *js, const char *data, size_t len, bool as_buffer);

static ant_value_t fs_mk_errno_error(
  ant_t *js, int err_num,
  const char *syscall, const char *path, const char *dest
);

static ant_value_t fs_mk_uv_error(
  ant_t *js, int uv_code,
  const char *syscall, const char *path, const char *dest
);

static bool fs_parse_mode(ant_t *js, ant_value_t arg, mode_t *out) {
  if (vtype(arg) == kTypeNumber) {
    double mode = Ant_Value_AsNumberUnchecked(arg);
    if (!(mode >= 0 && mode <= 0xFFFFFFFF) || mode != (double)(uint32_t)mode) return false;
    *out = (mode_t)mode;
    return true;
  }

  if (vtype(arg) != kTypeString) return false;

  size_t len = 0;
  const char *str = js_getstr(js, arg, &len);
  if (!str) return false;

  size_t start = 0;
  if (len > 2 && str[0] == '0' && (str[1] == 'o' || str[1] == 'O')) start = 2;
  if (start == len) return false;

  mode_t mode = 0;
  for (size_t i = start; i < len; i++) {
    if (str[i] < '0' || str[i] > '7') return false;
    mode = (mode_t)((mode << 3) + (str[i] - '0'));
  }

  *out = mode;
  return true;
}

static bool fs_fd_arg(ant_value_t arg, uv_file *out) {
  if (vtype(arg) != kTypeNumber) return false;
  double fd = Ant_Value_AsNumberUnchecked(arg);
  if (!(fd >= 0 && fd <= INT32_MAX) || fd != (double)(int32_t)fd) return false;
  *out = (uv_file)fd;
  return true;
}

static void fs_filehandle_mark_closed(ant_t *js, ant_value_t handle_obj) {
  js_set_slot(handle_obj, SLOT_DATA, Ant_Value_Undefined);
  js_set(js, handle_obj, "fd", Ant_Value_FromNumber(-1));
}

static ant_value_t fs_stream_error(ant_t *js, ant_value_t stream_obj, const char *op, int uv_code) {
  ant_value_t path_val = js_get(js, stream_obj, "path");
  const char *path = vtype(path_val) == kTypeString ? js_getstr(js, path_val, NULL) : NULL;
  return Ant_Error_ConsumeMarker(js, fs_mk_uv_error(js, uv_code, op, path, NULL));
}

static ant_value_t fs_stream_push_chunk(ant_t *js, ant_value_t stream_obj, ant_value_t chunk) {
  return stream_readable_push(js, stream_obj, chunk, Ant_Value_Undefined);
}

static ant_value_t fs_stream_callback(ant_t *js, ant_value_t callback, ant_value_t value) {
  if (!is_callable(callback)) {
    Ant_Error_ConsumeMarker(js, value);
    return Ant_Value_Undefined;
  }
  return Ant_Error_CallCallback(js, callback, Ant_Value_Undefined, &value, 1);
}

static void free_fs_request(fs_request_t *req) {
  if (!req) return;
  Ant_List_Remove(req);

  if (req->path) free(req->path);
  if (req->path2) free(req->path2);
  if (req->data) free(req->data);
  if (req->error_msg) free(req->error_msg);
  
  uv_fs_req_cleanup(&req->uv_req);
  free(req);
}

static fs_request_t *fs_stream_request(ant_t *js, ant_value_t stream_obj, fs_op_type_t op, ant_value_t callback) {
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return NULL;

  req->uv_req.loop = js->loop;
  req->uv_req.data = req;
  req->op_type = op;
  req->promise = Ant_Value_Undefined;
  req->owner = stream_obj;
  req->callback_fn = callback;
  req->target_buffer = Ant_Value_Undefined;
  req->stream_error = Ant_Value_Undefined;
  req->stream_fd = Ant_Value_Undefined;
  Ant_List_Insert(&js->fs_requests, req);

  return req;
}

static void fs_stream_on_open(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  ant_t *js = fs_req_isolate(req);
  ant_value_t stream_obj = req->owner;
  ant_value_t callback = req->callback_fn;
  int result = (int)uv_req->result;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, stream_obj);
  GC_ROOT_PIN(js, callback);
  free_fs_request(req);

  if (result < 0)
    fs_stream_callback(js, callback, fs_stream_error(js, stream_obj, "open", result));
  else {
    ant_value_t fd = Ant_Value_FromNumber((double)result);
    js_set(js, stream_obj, "fd", fd);
    eventemitter_emit_args(js, stream_obj, "open", &fd, 1);
    eventemitter_emit_args(js, stream_obj, "ready", NULL, 0);
    fs_stream_callback(js, callback, Ant_Value_Null);
  }

  GC_ROOT_RESTORE(js, mark);
}

static ant_value_t fs_stream_construct(ant_params_t) {
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t path_val = js_get(js, call_this, "path");
  ant_value_t mode_val = js_get(js, call_this, "mode");
  ant_value_t flags_val = js_get_slot(call_this, SLOT_FS_FLAGS);

  if (vtype(js_get(js, call_this, "fd")) == kTypeNumber) return fs_stream_callback(js, callback, Ant_Value_Null);
  if (vtype(path_val) != kTypeString) return fs_stream_callback(js, callback, fs_stream_error(js, call_this, "open", UV_EINVAL));

  size_t path_len = 0;
  const char *path = js_getstr(js, path_val, &path_len);
  
  fs_request_t *req = fs_stream_request(js, call_this, FS_OP_OPEN, callback);
  if (req) req->path = strndup(path, path_len);
  
  if (!req || !req->path) {
    free_fs_request(req);
    return fs_stream_callback(js, callback, fs_stream_error(js, call_this, "open", UV_ENOMEM));
  }

  int flags = vtype(flags_val) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(flags_val) : O_RDONLY;
  int mode = vtype(mode_val) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(mode_val) : 0666;
  int rc = uv_fs_open(js->loop, &req->uv_req, req->path, flags, mode, fs_stream_on_open);
  
  if (rc < 0) {
    free_fs_request(req);
    return fs_stream_callback(js, callback, fs_stream_error(js, call_this, "open", rc));
  }

  return Ant_Value_Undefined;
}

static int fs_stream_fd(ant_t *js, ant_value_t stream_obj) {
  ant_value_t fd_val = js_get(js, stream_obj, "fd");
  return vtype(fd_val) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(fd_val) : UV_EBADF;
}

static fs_request_t *fs_stream_pending_read(ant_t *js, ant_value_t stream_obj) {
  for (fs_request_t *req = js->fs_requests; req; req = req->next)
    if (req->op_type == FS_OP_STREAM_READ && req->owner == stream_obj) return req;
  return NULL;
}

static ant_value_t fs_stream_close_done(ant_t *js, ant_value_t stream_obj, ant_value_t err, ant_value_t callback, int result) {
  if (result < 0 && (is_null(err) || is_undefined(err)))
    err = fs_stream_error(js, stream_obj, "close", result);
  if (is_undefined(err)) err = Ant_Value_Null;

  return fs_stream_callback(js, callback, err);
}

static void fs_stream_on_close(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  ant_t *js = fs_req_isolate(req);
  ant_value_t stream_obj = req->owner;
  ant_value_t callback = req->callback_fn;
  ant_value_t err = req->stream_error;
  int result = (int)uv_req->result;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, stream_obj);
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, err);
  free_fs_request(req);

  ant_value_t handle = js_get_slot(stream_obj, SLOT_DATA);
  if (result >= 0 && js_check_native_tag(handle, FS_FILEHANDLE_NATIVE_TAG)) fs_filehandle_mark_closed(js, handle);
  fs_stream_close_done(js, stream_obj, err, callback, result);

  GC_ROOT_RESTORE(js, mark);
  js_maybe_drain_microtasks(js);
}

static ant_value_t fs_stream_close_fd(ant_t *js, ant_value_t stream_obj, ant_value_t fd_val, ant_value_t err, ant_value_t callback) {
  if (vtype(fd_val) != kTypeNumber) return fs_stream_close_done(js, stream_obj, err, callback, 0);

  ant_value_t handle = js_get_slot(stream_obj, SLOT_DATA);
  int fd = (int)Ant_Value_AsNumberUnchecked(fd_val);
  js_set(js, stream_obj, "fd", Ant_Value_Null);

  if (js_check_native_tag(handle, FS_FILEHANDLE_NATIVE_TAG)) {
    ant_value_t handle_fd = js_get_slot(handle, SLOT_DATA);
    if (vtype(handle_fd) != kTypeNumber) return fs_stream_close_done(js, stream_obj, err, callback, 0);
    fd = (int)Ant_Value_AsNumberUnchecked(handle_fd);
  } else if (fd == 0) return fs_stream_close_done(js, stream_obj, err, callback, 0);

  fs_request_t *req = fs_stream_request(js, stream_obj, FS_OP_STREAM_CLOSE, callback);
  if (!req) return fs_stream_close_done(js, stream_obj, err, callback, UV_ENOMEM);
  req->stream_error = err;

  int rc = uv_fs_close(js->loop, &req->uv_req, fd, fs_stream_on_close);
  if (rc < 0) {
    free_fs_request(req);
    return fs_stream_close_done(js, stream_obj, err, callback, rc);
  }

  return Ant_Value_Undefined;
}

static ant_value_t fs_stream_close_after_reads(ant_t *js, ant_value_t stream_obj, ant_value_t fd_val, ant_value_t err, ant_value_t callback) {
  fs_request_t *pending = fs_stream_pending_read(js, stream_obj);
  if (!pending) return fs_stream_close_fd(js, stream_obj, fd_val, err, callback);

  pending->stream_destroy_pending = true;
  pending->callback_fn = callback;
  pending->stream_error = err;
  pending->stream_fd = fd_val;
  js_set(js, stream_obj, "fd", Ant_Value_Null);

  return Ant_Value_Undefined;
}

static ant_value_t fs_stream_destroy(ant_params_t) {
  ant_value_t err = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  return fs_stream_close_after_reads(js, call_this, js_get(js, call_this, "fd"), err, callback);
}

static ant_value_t fs_stream_close(ant_params_t) {
  if (nargs > 0 && is_callable(args[0])) {
    eventemitter_add_listener(js, call_this, "close", args[0], true);
    if (stream_is_closed(call_this))
      sv_call_value(js, args[0], Ant_Value_Undefined, NULL, 0);
  }

  if (!stream_is_destroyed(js, call_this))
    stream_destroy(js, call_this, Ant_Value_Undefined);

  return call_this;
}

static constexpr size_t FS_READSTREAM_BLOCK = 1024 * 1024;
static constexpr size_t FS_READSTREAM_AHEAD_BYTES = 2 * FS_READSTREAM_BLOCK;

typedef struct {
  int64_t offset;
  uint64_t base;
  uint64_t issued;
  size_t want;
  uint32_t inflight;
  bool positioned;
  bool waiting;
  bool eof_seen;
} fs_readstream_state_t;

static_assert(sizeof(fs_readstream_state_t) <= STREAM_INLINE_STATE_SIZE);

static fs_readstream_state_t *fs_readstream_state(ant_value_t stream_obj) {
  return (fs_readstream_state_t *)stream_get_inline_state(stream_obj);
}

static ant_value_t fs_readstream_queue(ant_t *js, ant_value_t stream_obj) {
  ant_value_t queue = js_get_slot(stream_obj, SLOT_AUX);
  if (vtype(queue) == kTypeArray) return queue;

  queue = Ant_Array_Create(js);
  js_set_slot_wb(js, stream_obj, SLOT_AUX, queue);
  return queue;
}

static size_t fs_readstream_buffered(ant_t *js, ant_value_t queue) {
  size_t bytes = 0;
  ant_offset_t len = js_arr_len(js, queue);

  for (ant_offset_t i = 0; i < len; i++) {
    TypedArrayData *ta = buffer_get_typedarray_data(js_arr_get(js, queue, i));
    if (ta) bytes += ta->length;
  }

  return bytes;
}

static void fs_readstream_queue_shift(ant_t *js, ant_value_t stream_obj, fs_readstream_state_t *st, ant_value_t queue) {
  ant_value_t next = Ant_Array_Create(js);
  ant_offset_t len = js_arr_len(js, queue);

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, next);
  
  for (ant_offset_t i = 1; i < len; i++) js_arr_push(js, next, js_arr_get(js, queue, i));
  js_set_slot_wb(js, stream_obj, SLOT_AUX, next);
  GC_ROOT_RESTORE(js, mark);
  st->base++;
}

static void fs_readstream_push(ant_t *js, ant_value_t stream_obj, ant_value_t chunk, size_t len) {
  ant_value_t pos_val = js_get(js, stream_obj, "pos");
  ant_value_t end_val = js_get(js, stream_obj, "end");
  ant_value_t bytes_read_val = js_get(js, stream_obj, "bytesRead");
  bool reached_end = false;

  if (vtype(pos_val) == kTypeNumber) {
    double next_pos = Ant_Value_AsNumberUnchecked(pos_val) + (double)len;
    js_set(js, stream_obj, "pos", Ant_Value_FromNumber(next_pos));
    if (vtype(end_val) == kTypeNumber && next_pos > Ant_Value_AsNumberUnchecked(end_val)) reached_end = true;
  }

  js_set(js, stream_obj, "bytesRead", Ant_Value_FromNumber(
    (vtype(bytes_read_val) == kTypeNumber
    ? Ant_Value_AsNumberUnchecked(bytes_read_val) : 0.0) + (double)len
  ));

  fs_stream_push_chunk(js, stream_obj, chunk);
  if (reached_end && !stream_is_destroyed(js, stream_obj))
    fs_stream_push_chunk(js, stream_obj, Ant_Value_Null);
}

static void fs_readstream_on_read(uv_fs_t *uv_req);

static bool fs_readstream_issue(ant_t *js, ant_value_t stream_obj, fs_readstream_state_t *st, size_t want) {
  ant_value_t end_val = js_get(js, stream_obj, "end");
  int fd = fs_stream_fd(js, stream_obj);

  if (fd < 0) {
    stream_destroy(js, stream_obj, fs_stream_error(js, stream_obj, "read", fd));
    return false;
  }

  double left = st->positioned && vtype(end_val) == kTypeNumber
    ? Ant_Value_AsNumberUnchecked(end_val) - (double)st->offset + 1 : (double)INFINITY;
  if (left <= 0) return false;

  double span = want > FS_READSTREAM_BLOCK ? (double)want : (double)FS_READSTREAM_BLOCK;
  if (span > left) span = left;

  ArrayBufferData *ab = create_array_buffer_data(js, (size_t)span);
  if (!ab) {
    stream_destroy(js, stream_obj, Ant_Error_ConsumeMarker(js, Ant_Error_CreateOutOfMemory(js)));
    return false;
  }

  ant_value_t chunk = create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, (size_t)span, js->builtins.buffer_proto);
  if (is_err(chunk)) {
    stream_destroy(js, stream_obj, js_take_thrown(js, chunk));
    return false;
  }

  fs_request_t *req = fs_stream_request(js, stream_obj, FS_OP_STREAM_READ, Ant_Value_Undefined);
  if (!req) {
    stream_destroy(js, stream_obj, fs_stream_error(js, stream_obj, "read", UV_ENOMEM));
    return false;
  }

  req->target_buffer = chunk;
  req->data_len = (size_t)st->issued;

  int64_t position = st->positioned ? st->offset : -1;
  uv_buf_t buf = uv_buf_init((char *)ab->data, (unsigned int)span);
  int rc = uv_fs_read(js->loop, &req->uv_req, fd, &buf, 1, position, fs_readstream_on_read);

  if (rc < 0) {
    free_fs_request(req);
    stream_destroy(js, stream_obj, fs_stream_error(js, stream_obj, "read", rc));
    return false;
  }

  js_arr_push(js, fs_readstream_queue(js, stream_obj), Ant_Value_Undefined);
  st->issued++;
  st->inflight++;
  if (st->positioned) st->offset += (int64_t)span;
  return true;
}

static void fs_readstream_fill(ant_t *js, ant_value_t stream_obj, fs_readstream_state_t *st, bool force) {
  if (stream_is_destroyed(js, stream_obj)) return;

  uint32_t max_inflight = st->positioned ? 2 : 1;
  while (st->inflight < max_inflight && (force || !st->eof_seen)) {
    size_t ahead = fs_readstream_buffered(js, fs_readstream_queue(js, stream_obj)) + st->inflight * FS_READSTREAM_BLOCK;
    if (!force && ahead >= FS_READSTREAM_AHEAD_BYTES) return;
    if (!fs_readstream_issue(js, stream_obj, st, st->want)) return;
    force = false;
  }
}

static void fs_readstream_take(ant_t *js, ant_value_t stream_obj, fs_readstream_state_t *st, size_t want) {
  ant_value_t queue = fs_readstream_queue(js, stream_obj);
  ant_value_t head = js_arr_len(js, queue) > 0 ? js_arr_get(js, queue, 0) : Ant_Value_Undefined;

  if (is_undefined(head)) {
    st->waiting = true;
    st->want = want;
    fs_readstream_fill(js, stream_obj, st, st->inflight == 0);
    return;
  }

  st->waiting = false;
  TypedArrayData *ta = buffer_get_typedarray_data(head);
  if (!ta) {
    fs_readstream_queue_shift(js, stream_obj, st, queue);
    fs_stream_push_chunk(js, stream_obj, Ant_Value_Null);
    return;
  }

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, head);

  size_t len = ta->length;
  size_t take = want > 0 && want < len ? want : len;
  ant_value_t chunk = take == len ? head : buffer_byte_subarray(js, head, 0, take);
  ant_value_t rest = take == len ? Ant_Value_Undefined : buffer_byte_subarray(js, head, take, len);

  if (is_err(chunk) || is_err(rest)) {
    stream_destroy(js, stream_obj, js_take_thrown(js, is_err(chunk) ? chunk : rest));
    GC_ROOT_RESTORE(js, mark);
    return;
  }

  GC_ROOT_PIN(js, chunk);
  if (take == len) fs_readstream_queue_shift(js, stream_obj, st, queue);
  else js_arr_set_index(js, queue, 0, rest);

  fs_readstream_push(js, stream_obj, chunk, take);
  fs_readstream_fill(js, stream_obj, st, false);
  GC_ROOT_RESTORE(js, mark);
}

static void fs_readstream_deliver(ant_t *js, ant_value_t stream_obj, fs_readstream_state_t *st, ant_value_t chunk, ssize_t result, uint64_t seq) {
  if (result < 0) {
    stream_destroy(js, stream_obj, fs_stream_error(js, stream_obj, "read", (int)result));
    return;
  }

  TypedArrayData *ta = buffer_get_typedarray_data(chunk);
  bool short_read = ta && (size_t)result < ta->length;
  if (short_read) st->eof_seen = true;

  ant_value_t block = chunk;
  if (result == 0) block = Ant_Value_Null;
  else if (short_read) block = buffer_byte_subarray(js, chunk, 0, (size_t)result);

  if (is_err(block)) {
    stream_destroy(js, stream_obj, js_take_thrown(js, block));
    return;
  }

  ant_value_t queue = fs_readstream_queue(js, stream_obj);
  ant_offset_t index = (ant_offset_t)(seq - st->base);
  if (index < js_arr_len(js, queue)) js_arr_set_index(js, queue, index, block);
  else js_arr_push(js, queue, block);

  if (st->waiting && !is_undefined(js_arr_get(js, queue, 0))) fs_readstream_take(js, stream_obj, st, st->want);
  else fs_readstream_fill(js, stream_obj, st, false);
}

static void fs_readstream_on_read(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  ant_t *js = fs_req_isolate(req);
  ant_value_t stream_obj = req->owner;
  ant_value_t chunk = req->target_buffer;
  ant_value_t callback = req->callback_fn;
  ant_value_t err = req->stream_error;
  
  bool destroy_pending = req->stream_destroy_pending;
  ant_value_t close_fd = req->stream_fd;
  ssize_t result = uv_req->result;
  uint64_t seq = (uint64_t)req->data_len;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, stream_obj);
  GC_ROOT_PIN(js, chunk);
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, err);
  free_fs_request(req);

  fs_readstream_state_t *st = fs_readstream_state(stream_obj);
  st->inflight--;

  if (destroy_pending) fs_stream_close_after_reads(js, stream_obj, close_fd, err, callback);
  else if (!stream_is_destroyed(js, stream_obj)) fs_readstream_deliver(js, stream_obj, st, chunk, result, seq);

  GC_ROOT_RESTORE(js, mark);
  js_maybe_drain_microtasks(js);
}

static ant_value_t fs_readstream_take_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  fs_readstream_state_t *st = fs_readstream_state(stream_obj);
  if (!st || stream_is_destroyed(js, stream_obj)) return Ant_Value_Undefined;

  fs_readstream_take(js, stream_obj, st, nargs > 1 ? (size_t)Ant_Value_AsNumberUnchecked(args[1]) : 0);
  return Ant_Value_Undefined;
}

static ant_value_t fs_readstream__read(ant_params_t) {
  fs_readstream_state_t *st = fs_readstream_state(call_this);
  if (!st) return Ant_Value_Undefined;

  ant_value_t pos_val = js_get(js, call_this, "pos");
  ant_value_t end_val = js_get(js, call_this, "end");

  int fd = fs_stream_fd(js, call_this);
  double want = 65536;

  if (fd < 0) {
    stream_destroy(js, call_this, fs_stream_error(js, call_this, "read", fd));
    return Ant_Value_Undefined;
  }

  if (nargs > 0 && vtype(args[0]) == kTypeNumber && Ant_Value_AsNumberUnchecked(args[0]) > 0) want = Ant_Value_AsNumberUnchecked(args[0]);

  if (vtype(pos_val) == kTypeNumber && vtype(end_val) == kTypeNumber) {
    double left = Ant_Value_AsNumberUnchecked(end_val) - Ant_Value_AsNumberUnchecked(pos_val) + 1;
    if (left <= 0) return fs_stream_push_chunk(js, call_this, Ant_Value_Null);
    if (want > left) want = left;
  }

  ant_value_t queue = fs_readstream_queue(js, call_this);
  if (js_arr_len(js, queue) > 0 && !is_undefined(js_arr_get(js, queue, 0))) {
    ant_value_t tick_args[2] = { call_this, Ant_Value_FromNumber(want) };
    queue_next_tick_with_args(js, Ant_Function_Create(fs_readstream_take_tick), tick_args, 2);
    return Ant_Value_Undefined;
  }

  fs_readstream_take(js, call_this, st, (size_t)want);
  return Ant_Value_Undefined;
}

static ant_value_t fs_writestream__write(ant_params_t) {
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;
  ant_value_t pos_val = js_get(js, call_this, "pos");
  ant_value_t bytes_written_val = js_get(js, call_this, "bytesWritten");
  
  const uint8_t *bytes = NULL;
  size_t len = 0;
  
  int fd = fs_stream_fd(js, call_this);
  int64_t pos = (vtype(pos_val) == kTypeNumber) ? (int64_t)Ant_Value_AsNumberUnchecked(pos_val) : -1;
  size_t offset = 0;

  if (fd < 0) return fs_stream_callback(js, callback, fs_stream_error(js, call_this, "write", fd));

  if (vtype(args[0]) == kTypeString) {
    bytes = (const uint8_t *)js_getstr(js, args[0], &len);
  } else if (!buffer_source_get_bytes(js, args[0], &bytes, &len)) {
    return fs_stream_callback(js, callback, js_mkerr(js, "WriteStream chunk must be a string or ArrayBufferView"));
  }

  while (offset < len) {
    uv_fs_t req;
    uv_buf_t buf = uv_buf_init((char *)(bytes + offset), (unsigned int)(len - offset));
    int result = uv_fs_write(js->loop, &req, fd, &buf, 1, pos, NULL);
    uv_fs_req_cleanup(&req);

    if (result < 0) return fs_stream_callback(js, callback, fs_stream_error(js, call_this, "write", result));
    if (result == 0) return fs_stream_callback(js, callback, js_mkerr(js, "write failed: short write"));

    offset += (size_t)result;
    if (pos >= 0) pos += result;
  }

  if (pos >= 0) js_set(js, call_this, "pos", Ant_Value_FromNumber((double)pos));
  js_set(js, call_this, "bytesWritten", Ant_Value_FromNumber(
    (vtype(bytes_written_val) == kTypeNumber
    ? Ant_Value_AsNumberUnchecked(bytes_written_val) : 0.0) + (double)offset
  ));
  
  return fs_stream_callback(js, callback, Ant_Value_Null);
}

static ant_value_t fs_stream_get_pending(ant_params_t) {
  return Ant_Value_FromBool(is_null(js_get(js, call_this, "fd")));
}

static ant_value_t fs_stream_get_auto_close(ant_params_t) {
  return Ant_Value_FromBool(stream_get_auto_destroy(call_this));
}

static ant_value_t fs_stream_set_auto_close(ant_params_t) {
  stream_set_auto_destroy(call_this, nargs > 0 && js_truthy(js, args[0]));
  return Ant_Value_Undefined;
}

static ant_value_t fs_stream_validate_position(ant_t *js, const char *name, ant_value_t value) {
  if (is_undefined(value)) return value;
  if (vtype(value) != kTypeNumber) return Ant_Error_CreateInvalidArgType(js, name, "of type number", value);

  double num = Ant_Value_AsNumberUnchecked(value);
  if (num != floor(num) || isinf(num)) return Ant_Error_CreateOutOfRange(js, name, "an integer", value);
  if (num < 0 || num > 9007199254740991.0) return Ant_Error_CreateOutOfRange(js, name, ">= 0 && <= 9007199254740991", value);

  return value;
}

typedef struct {
  ant_value_t options;
  ant_value_t path;
  ant_value_t fd;
  ant_value_t handle;
  ant_value_t stream_options;
} fs_stream_setup_t;

static ant_value_t fs_stream_fd_option(ant_t *js, ant_value_t value, ant_value_t *handle) {
  if (js_check_native_tag(value, FS_FILEHANDLE_NATIVE_TAG)) {
    *handle = value;
    value = js_get_slot(value, SLOT_DATA);
    return vtype(value) == kTypeNumber ? value : js_mkerr_code(js, JS_ERR_GENERIC, "EBADF", "file closed");
  }

  if (is_undefined(value) || is_null(value)) return Ant_Value_Undefined;
  if (vtype(value) != kTypeNumber) return Ant_Error_CreateInvalidArgType(js, "fd", "of type number", value);

  uv_file fd;
  if (!fs_fd_arg(value, &fd)) return Ant_Error_CreateOutOfRange(js, "fd", ">= 0 && <= 2147483647", value);
  return value;
}

static ant_value_t fs_stream_setup(ant_t *js, ant_value_t path_arg, ant_value_t options_arg, fs_stream_setup_t *setup) {
  ant_value_t options = Ant_Object_CreateBare(js);
  
  if (vtype(options_arg) == kTypeString) js_set(js, options, "encoding", options_arg);
  else if (is_object_type(options_arg)) options = options_arg;

  ant_value_t handle = Ant_Value_Undefined;
  ant_value_t fd_val = fs_stream_fd_option(js, js_get(js, options, "fd"), &handle);
  if (is_err(fd_val)) return fd_val;

  ant_value_t path_val = Ant_Value_Undefined;
  if (is_undefined(fd_val)) {
    path_val = fs_coerce_path(js, path_arg);
    if (is_err(path_val)) return path_val;
    if (vtype(path_val) != kTypeString)
      return Ant_Error_CreateInvalidArgType(js, "path", "of type string or an instance of Buffer or URL", path_arg);
  }

  ant_value_t stream_options = Ant_Object_CreateBare(js);
  ant_value_t hwm = js_get(js, options, "highWaterMark");
  ant_value_t encoding = js_get(js, options, "encoding");
  ant_value_t auto_close = js_get(js, options, "autoClose");
  ant_value_t emit_close = js_get(js, options, "emitClose");

  if (vtype(hwm) == kTypeNumber && Ant_Value_AsNumberUnchecked(hwm) >= 0) js_set(js, stream_options, "highWaterMark", hwm);
  if (vtype(encoding) == kTypeString) js_set(js, stream_options, "encoding", encoding);
  
  js_set(js, stream_options, "autoDestroy", Ant_Value_FromBool(is_undefined(auto_close) || js_truthy(js, auto_close)));
  js_set(js, stream_options, "emitClose", Ant_Value_FromBool(is_undefined(emit_close) || js_truthy(js, emit_close)));

  setup->options = options;
  setup->path = path_val;
  setup->fd = fd_val;
  setup->handle = handle;
  setup->stream_options = stream_options;

  return Ant_Value_Undefined;
}

static void fs_stream_apply_common(
  ant_t *js, ant_value_t stream_obj, const fs_stream_setup_t *setup,
  const char *default_flags, int flags
) {
  ant_value_t flags_raw = js_get(js, setup->options, "flags");
  ant_value_t mode_val = js_get(js, setup->options, "mode");
  
  bool has_fd = !is_undefined(setup->fd);
  if (!has_fd) js_set(js, stream_obj, "path", setup->path);
  
  js_set(js, stream_obj, "flags", is_undefined(flags_raw) ? js_mkstr(js, default_flags, strlen(default_flags)) : flags_raw);
  js_set(js, stream_obj, "mode", vtype(mode_val) == kTypeNumber ? mode_val : Ant_Value_FromNumber(0666));
  js_set(js, stream_obj, "fd", has_fd ? setup->fd : Ant_Value_Null);
  js_set_slot(stream_obj, SLOT_FS_FLAGS, Ant_Value_FromNumber((double)flags));
  
  if (!is_undefined(setup->handle)) js_set_slot(stream_obj, SLOT_DATA, setup->handle);
  if (!has_fd) stream_begin_construct(js, stream_obj);
}

static ant_value_t fs_create_readstream_impl(ant_t *js, ant_value_t path_arg, ant_value_t options_arg, ant_value_t proto, ant_value_t new_target) {
  fs_stream_setup_t setup;
  
  ant_value_t result = fs_stream_setup(js, path_arg, options_arg, &setup);
  if (is_err(result)) return result;

  ant_value_t start_val = fs_stream_validate_position(js, "start", js_get(js, setup.options, "start"));
  if (is_err(start_val)) return start_val;
  
  ant_value_t end_val = fs_stream_validate_position(js, "end", js_get(js, setup.options, "end"));
  if (is_err(end_val)) return end_val;

  if (!is_undefined(start_val) && !is_undefined(end_val) && Ant_Value_AsNumberUnchecked(start_val) > Ant_Value_AsNumberUnchecked(end_val)) {
    char range[96];
    snprintf(range, sizeof(range), "<= \"end\" (here: %lld)", (long long)Ant_Value_AsNumberUnchecked(end_val));
    return Ant_Error_CreateOutOfRange(js, "start", range, start_val);
  }

  ant_value_t flags_raw = js_get(js, setup.options, "flags");
  int flags = parse_open_flags(js, is_undefined(flags_raw) ? js_mkstr(js, "r", 1) : flags_raw);
  if (is_undefined(js_get(js, setup.stream_options, "highWaterMark")))
    js_set(js, setup.stream_options, "highWaterMark", Ant_Value_FromNumber(65536));

  ant_value_t stream_obj = stream_construct_readable(js, proto, setup.stream_options, new_target);
  if (is_err(stream_obj)) return stream_obj;

  js_set(js, stream_obj, "bytesRead", Ant_Value_FromNumber(0));
  js_set(js, stream_obj, "start", start_val);
  js_set(js, stream_obj, "end", is_undefined(end_val) ? Ant_Value_FromNumber((double)INFINITY) : end_val);
  js_set(js, stream_obj, "pos", start_val);
  fs_stream_apply_common(js, stream_obj, &setup, "r", flags);

  fs_readstream_state_t *st = fs_readstream_state(stream_obj);
  if (st) {
    st->positioned = !is_undefined(start_val) || is_undefined(setup.fd);
    st->offset = is_undefined(start_val) ? 0 : (int64_t)Ant_Value_AsNumberUnchecked(start_val);
  }

  return stream_obj;
}

static ant_value_t fs_create_writestream_impl(ant_t *js, ant_value_t path_arg, ant_value_t options_arg, ant_value_t proto, ant_value_t new_target) {
  fs_stream_setup_t setup;
  ant_value_t result = fs_stream_setup(js, path_arg, options_arg, &setup);
  if (is_err(result)) return result;

  ant_value_t start_val = fs_stream_validate_position(js, "start", js_get(js, setup.options, "start"));
  if (is_err(start_val)) return start_val;

  ant_value_t flags_raw = js_get(js, setup.options, "flags");
  int flags = parse_open_flags(js, is_undefined(flags_raw) ? js_mkstr(js, "w", 1) : flags_raw);

  ant_value_t stream_obj = stream_construct_writable(js, proto, setup.stream_options, new_target);
  if (is_err(stream_obj)) return stream_obj;

  js_set(js, stream_obj, "bytesWritten", Ant_Value_FromNumber(0));
  js_set(js, stream_obj, "start", start_val);
  js_set(js, stream_obj, "pos", start_val);
  fs_stream_apply_common(js, stream_obj, &setup, "w", flags);

  return stream_obj;
}

#define FS_STREAM(Name, name, ...)                                                                                 \
  static ant_value_t js_##name##stream_ctor(ant_params_t) {                                                        \
    ant_value_t path = nargs > 0 ? args[0] : Ant_Value_Undefined;                                                  \
    ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;                                               \
    return fs_create_##name##stream_impl(js, path, options, js->builtins.name##stream_proto, call_new_target);     \
  }                                                                                                                \
  static ant_value_t builtin_fs_create##Name##Stream(ant_params_t) {                                               \
    ant_value_t path = nargs > 0 ? args[0] : Ant_Value_Undefined;                                                  \
    ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;                                               \
    return fs_create_##name##stream_impl(js, path, options, js->builtins.name##stream_proto, Ant_Value_Undefined); \
  }
#include "fs/streams.h"

static ant_value_t fs_filehandle_stream_options(ant_t *js, ant_value_t handle, ant_value_t options_arg) {
  ant_value_t options = Ant_Object_CreateBare(js);
  if (is_object_type(options_arg)) js_set_proto_init(options, options_arg);
  else if (vtype(options_arg) == kTypeString) js_set(js, options, "encoding", options_arg);
  js_set(js, options, "fd", handle);
  return options;
}

static void fs_stream_define_accessors(ant_t *js, ant_value_t proto) {
  js_set_getter_desc(js, proto, "pending", 7, Ant_Function_CreateWithMeta(fs_stream_get_pending, "get pending", 0, 0), JS_DESC_C);
  js_set_accessor_desc(
    js, proto, "autoClose", 9,
    Ant_Function_CreateWithMeta(fs_stream_get_auto_close, "get autoClose", 0, 0),
    Ant_Function_CreateWithMeta(fs_stream_set_auto_close, "set autoClose", 1, 0), 0
  );
}

static ant_value_t fs_stream_proto(
  ant_t *js, ant_value_t base_proto, const char *tag,
  const char *io_name, ant_value_t io_fn
) {
  ant_value_t proto = Ant_Object_CreateBare(js);
  js_set_proto_init(proto, base_proto);
  js_set(js, proto, "close", Ant_Function_Create(fs_stream_close));
  js_set(js, proto, "_construct", Ant_Function_CreateWithArity(fs_stream_construct, 1));
  js_set(js, proto, io_name, io_fn);
  js_set(js, proto, "_destroy", Ant_Function_CreateWithArity(fs_stream_destroy, 2));

  fs_stream_define_accessors(js, proto);
  js_set_tostringtag(js, proto, js_mkstr(js, tag, strlen(tag)));
  return proto;
}

static void fs_init_stream_constructors(ant_t *js) {
  if (js->builtins.readstream_ctor && js->builtins.writestream_ctor) return;
  stream_init_constructors(js);

  #define FS_STREAM(Name, name, base, io_name, io_fn, io_arity)                                                 \
    js->builtins.name##stream_proto = fs_stream_proto(                                                          \
      js, stream_##base##_prototype(js), #Name "Stream", io_name, Ant_Function_CreateWithArity(io_fn, io_arity) \
    );                                                                                                          \
    js->builtins.name##stream_ctor = Ant_Function_CreateConstructor(                                            \
      js, js_##name##stream_ctor, js->builtins.name##stream_proto, #Name "Stream", 2                            \
    );                                                                                                          \
    js_set_proto_init(js->builtins.name##stream_ctor, stream_##base##_constructor(js));
  #include "fs/streams.h"
}

typedef enum {
  FS_STATS_DEV,
  FS_STATS_INO,
  FS_STATS_SIZE,
  FS_STATS_MODE,
  FS_STATS_NLINK,
  FS_STATS_UID,
  FS_STATS_GID,
  FS_STATS_RDEV,
  FS_STATS_BLKSIZE,
  FS_STATS_BLOCKS,
  FS_STATS_ATIME_MS,
  FS_STATS_MTIME_MS,
  FS_STATS_CTIME_MS,
  FS_STATS_BIRTHTIME_MS,
  FS_STATS_ATIME,
  FS_STATS_MTIME,
  FS_STATS_CTIME,
  FS_STATS_BIRTHTIME,
  FS_STATS_ATIME_NS,
  FS_STATS_MTIME_NS,
  FS_STATS_CTIME_NS,
  FS_STATS_BIRTHTIME_NS,
} fs_stats_slot_t;

enum { FS_IO_BYTES, FS_IO_BUFFER };

static ant_value_t fs_new_stats_record(ant_t *js, bool bigint) {
  ant_value_t *cache = bigint
    ? &js->mutable_roots.fs_bigint_stats_template
    : &js->mutable_roots.fs_stats_template;
  ant_value_t seed = *cache;

  if (vtype(seed) != kTypeObject) {
    seed = Ant_Object_CreateBare(js);
    if (is_err(seed)) return seed;
    
    GC_ROOT_SAVE(mark, js);
    GC_ROOT_PIN(js, seed);
    
    js_mkprop_fast(js, seed, "dev", 3, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "ino", 3, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "size", 4, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "mode", 4, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "nlink", 5, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "uid", 3, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "gid", 3, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "rdev", 4, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "blksize", 7, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "blocks", 6, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "atimeMs", 7, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "mtimeMs", 7, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "ctimeMs", 7, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "birthtimeMs", 11, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "atime", 5, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "mtime", 5, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "ctime", 5, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "birthtime", 9, Ant_Value_Undefined);
    if (bigint) {
      js_mkprop_fast(js, seed, "atimeNs", 7, Ant_Value_Undefined);
      js_mkprop_fast(js, seed, "mtimeNs", 7, Ant_Value_Undefined);
      js_mkprop_fast(js, seed, "ctimeNs", 7, Ant_Value_Undefined);
      js_mkprop_fast(js, seed, "birthtimeNs", 11, Ant_Value_Undefined);
    }
    GC_ROOT_RESTORE(js, mark);

    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    *cache = seed;
  }
  
  return js_mkobj_from_template(js, seed);
}

static ant_value_t fs_new_io_result(ant_t *js, bool written, double bytes, ant_value_t buffer) {
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, buffer);
  
  ant_value_t *cache = written
    ? &js->mutable_roots.fs_write_result_template
    : &js->mutable_roots.fs_read_result_template;
  
  ant_value_t seed = *cache;
  if (vtype(seed) != kTypeObject) {
    seed = Ant_Object_CreateBare(js);
    if (is_err(seed)) { GC_ROOT_RESTORE(js, mark); return seed; }
    
    GC_ROOT_PIN(js, seed);
    if (written) js_mkprop_fast(js, seed, "bytesWritten", 12, Ant_Value_FromNumber(0));
    else js_mkprop_fast(js, seed, "bytesRead", 9, Ant_Value_FromNumber(0));
    
    js_mkprop_fast(js, seed, "buffer", 6, Ant_Value_Undefined);
    if (Ant_Exception_Pending(js)) { GC_ROOT_RESTORE(js, mark); return Ant_Exception_Current(js); }
    *cache = seed;
  }
  
  ant_value_t result = js_mkobj_from_template(js, seed);
  if (!is_err(result)) {
    ant_object_t *obj = js_obj_ptr(result);
    ant_object_prop_set_unchecked(obj, FS_IO_BYTES, Ant_Value_FromNumber(bytes));
    ant_object_prop_set_unchecked(obj, FS_IO_BUFFER, buffer);
    gc_write_barrier(js, obj, buffer);
  }
  
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static bool fs_stats_set_date(ant_t *js, ant_value_t record, fs_stats_slot_t slot, double ms) {
  ant_value_t date = js_mkdate(js, ms);
  if (is_err(date)) return false;
  
  ant_object_t *obj = js_obj_ptr(record);
  ant_object_prop_set_unchecked(obj, slot, date);
  gc_write_barrier(js, obj, date);
  
  return true;
}

static double fs_stat_time_ms(fs_stat_time_t t) {
  return (double)t.sec * 1000.0 + (double)t.nsec / 1e6;
}

static ant_value_t fs_bigint_from_u64(ant_t *js, uint64_t value) {
  char digits[24];
  int len = snprintf(digits, sizeof(digits), "%llu", (unsigned long long)value);
  return js_mkbigint(js, digits, (size_t)len, false);
}

static ant_value_t fs_bigint_from_i64(ant_t *js, int64_t value) {
  uint64_t magnitude = value < 0 ? (uint64_t)0 - (uint64_t)value : (uint64_t)value;
  char digits[24];
  int len = snprintf(digits, sizeof(digits), "%llu", (unsigned long long)magnitude);
  return js_mkbigint(js, digits, (size_t)len, value < 0);
}

static bool fs_stats_set_bigint(ant_t *js, ant_value_t record, uint32_t slot, ant_value_t value) {
  if (is_err(value)) return false;
  ant_object_t *obj = js_obj_ptr(record);
  ant_object_prop_set_unchecked(obj, slot, value);
  gc_write_barrier(js, obj, value);
  return true;
}

static bool fs_stats_fill_bigint(ant_t *js, ant_value_t record, const fs_stat_fields_t *f) {
  const uint64_t ints[] = {
    f->dev, f->ino, f->size, (uint64_t)f->mode, f->nlink,
    f->uid, f->gid, f->rdev, f->blksize, f->blocks,
  };
  const fs_stat_time_t *times[] = { &f->atime, &f->mtime, &f->ctime, &f->birthtime };

  for (uint32_t i = 0; i < countof(ints); i++)
    if (!fs_stats_set_bigint(js, record, FS_STATS_DEV + i, fs_bigint_from_u64(js, ints[i]))) return false;

  for (uint32_t i = 0; i < countof(times); i++) {
    const fs_stat_time_t *t = times[i];
    int64_t ms = t->sec * 1000 + t->nsec / 1000000;
    int64_t ns = t->sec * 1000000000 + t->nsec;
    if (!fs_stats_set_bigint(js, record, FS_STATS_ATIME_MS + i, fs_bigint_from_i64(js, ms))) return false;
    if (!fs_stats_set_bigint(js, record, FS_STATS_ATIME_NS + i, fs_bigint_from_i64(js, ns))) return false;
  }

  return true;
}

static ant_value_t fs_stats_object_new(ant_t *js, const fs_stat_fields_t *f, bool bigint) {
  ant_value_t stat_obj = fs_new_stats_record(js, bigint);
  if (is_err(stat_obj)) return stat_obj;
  
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, stat_obj);
  
  js_set_proto_init(stat_obj, js->builtins.stats_proto);

  js_set_slot(stat_obj, SLOT_DATA, Ant_Value_FromNumber((double)f->mode));
  ant_object_t *obj = js_obj_ptr(stat_obj);
  
  double atime_ms = fs_stat_time_ms(f->atime);
  double mtime_ms = fs_stat_time_ms(f->mtime);
  double ctime_ms = fs_stat_time_ms(f->ctime);
  double birthtime_ms = fs_stat_time_ms(f->birthtime);
  
  ant_object_prop_set_unchecked(obj, FS_STATS_DEV, Ant_Value_FromNumber((double)f->dev));
  ant_object_prop_set_unchecked(obj, FS_STATS_INO, Ant_Value_FromNumber((double)f->ino));
  ant_object_prop_set_unchecked(obj, FS_STATS_SIZE, Ant_Value_FromNumber((double)f->size));
  ant_object_prop_set_unchecked(obj, FS_STATS_MODE, Ant_Value_FromNumber((double)f->mode));
  ant_object_prop_set_unchecked(obj, FS_STATS_NLINK, Ant_Value_FromNumber((double)f->nlink));
  ant_object_prop_set_unchecked(obj, FS_STATS_UID, Ant_Value_FromNumber((double)f->uid));
  ant_object_prop_set_unchecked(obj, FS_STATS_GID, Ant_Value_FromNumber((double)f->gid));
  ant_object_prop_set_unchecked(obj, FS_STATS_RDEV, Ant_Value_FromNumber((double)f->rdev));
  ant_object_prop_set_unchecked(obj, FS_STATS_BLKSIZE, Ant_Value_FromNumber((double)f->blksize));
  ant_object_prop_set_unchecked(obj, FS_STATS_BLOCKS, Ant_Value_FromNumber((double)f->blocks));
  ant_object_prop_set_unchecked(obj, FS_STATS_ATIME_MS, Ant_Value_FromNumber(atime_ms));
  ant_object_prop_set_unchecked(obj, FS_STATS_MTIME_MS, Ant_Value_FromNumber(mtime_ms));
  ant_object_prop_set_unchecked(obj, FS_STATS_CTIME_MS, Ant_Value_FromNumber(ctime_ms));
  ant_object_prop_set_unchecked(obj, FS_STATS_BIRTHTIME_MS, Ant_Value_FromNumber(birthtime_ms));

  double (*date_ms)(double) = bigint ? trunc : round;
  if (
    !fs_stats_set_date(js, stat_obj, FS_STATS_ATIME, date_ms(atime_ms)) ||
    !fs_stats_set_date(js, stat_obj, FS_STATS_MTIME, date_ms(mtime_ms)) ||
    !fs_stats_set_date(js, stat_obj, FS_STATS_CTIME, date_ms(ctime_ms)) ||
    !fs_stats_set_date(js, stat_obj, FS_STATS_BIRTHTIME, date_ms(birthtime_ms)) ||
    (bigint && !fs_stats_fill_bigint(js, stat_obj, f))
  ) {
    GC_ROOT_RESTORE(js, mark);
    return Ant_Exception_Current(js);
  }
  
  GC_ROOT_RESTORE(js, mark);
  return stat_obj;
}

static fs_stat_time_t uv_ts_to_stat_time(uv_timespec_t ts) {
  return (fs_stat_time_t){ (int64_t)ts.tv_sec, (int64_t)ts.tv_nsec };
}

#ifdef _WIN32
  #define POSIX_TIME(st, field) ((fs_stat_time_t){ (int64_t)(st)->st_##field, 0 })
  #define POSIX_ATIME(st) POSIX_TIME(st, atime)
  #define POSIX_MTIME(st) POSIX_TIME(st, mtime)
  #define POSIX_CTIME(st) POSIX_TIME(st, ctime)
  #define POSIX_BIRTH(st) ((fs_stat_time_t){ 0, 0 })
#else
  #define POSIX_TIMESPEC(ts) ((fs_stat_time_t){ (int64_t)(ts).tv_sec, (int64_t)(ts).tv_nsec })
  #if defined(__APPLE__)
    #define POSIX_ATIME(st) POSIX_TIMESPEC((st)->st_atimespec)
    #define POSIX_MTIME(st) POSIX_TIMESPEC((st)->st_mtimespec)
    #define POSIX_CTIME(st) POSIX_TIMESPEC((st)->st_ctimespec)
    #define POSIX_BIRTH(st) POSIX_TIMESPEC((st)->st_birthtimespec)
  #else
    #define POSIX_ATIME(st) POSIX_TIMESPEC((st)->st_atim)
    #define POSIX_MTIME(st) POSIX_TIMESPEC((st)->st_mtim)
    #define POSIX_CTIME(st) POSIX_TIMESPEC((st)->st_ctim)
    #define POSIX_BIRTH(st) ((fs_stat_time_t){ 0, 0 })
  #endif
#endif

static const fs_stat_fields_t fs_stat_fields_zero = {0};

static ant_value_t fs_stats_object_from_uv(ant_t *js, const uv_stat_t *st, bool bigint) {
  if (!st) return fs_stats_object_new(js, &fs_stat_fields_zero, bigint);
  return fs_stats_object_new(js, &(fs_stat_fields_t){
    .dev       = st->st_dev,
    .ino       = st->st_ino,
    .mode      = (mode_t)st->st_mode,
    .nlink     = st->st_nlink,
    .size      = st->st_size,
    .uid       = st->st_uid,
    .gid       = st->st_gid,
    .rdev      = st->st_rdev,
    .blksize   = st->st_blksize,
    .blocks    = st->st_blocks,
    .atime     = uv_ts_to_stat_time(st->st_atim),
    .mtime     = uv_ts_to_stat_time(st->st_mtim),
    .ctime     = uv_ts_to_stat_time(st->st_ctim),
    .birthtime = uv_ts_to_stat_time(st->st_birthtim),
  }, bigint);
}

static ant_value_t fs_stats_object_from_posix(ant_t *js, const struct stat *st, bool bigint) {
  if (!st) return fs_stats_object_new(js, &fs_stat_fields_zero, bigint);
  return fs_stats_object_new(js, &(fs_stat_fields_t){
    .dev       = (uint64_t)st->st_dev,
    .ino       = (uint64_t)st->st_ino,
    .mode      = st->st_mode,
    .nlink     = (uint64_t)st->st_nlink,
    .size      = (uint64_t)st->st_size,
    .uid       = (uint64_t)st->st_uid,
    .gid       = (uint64_t)st->st_gid,
    .rdev      = (uint64_t)st->st_rdev,
#if defined(_WIN32)
    .blksize   = 0,
    .blocks    = 0,
#else
    .blksize   = (uint64_t)st->st_blksize,
    .blocks    = (uint64_t)st->st_blocks,
#endif
    .atime     = POSIX_ATIME(st),
    .mtime     = POSIX_MTIME(st),
    .ctime     = POSIX_CTIME(st),
    .birthtime = POSIX_BIRTH(st),
  }, bigint);
}

static bool fs_stat_bigint_option(ant_t *js, ant_value_t options) {
  if (!is_object_type(options) || is_callable(options)) return false;
  return js_truthy(js, js_get(js, options, "bigint"));
}

static bool fs_stat_path_sync(const char *path, uv_stat_t *out) {
  uv_fs_t req;
  int rc = 0;

  if (!path || !out) return false;
  memset(out, 0, sizeof(*out));

  rc = uv_fs_stat(NULL, &req, path, NULL);
  if (rc < 0) {
    uv_fs_req_cleanup(&req);
    return false;
  }

  *out = req.statbuf;
  uv_fs_req_cleanup(&req);
  return true;
}

static const char *fs_watch_basename(const char *path) {
  const char *name = NULL;

  if (!path || !*path) return NULL;
  name = strrchr(path, '/');
#ifdef _WIN32
  {
    const char *alt = strrchr(path, '\\');
    if (!name || (alt && alt > name)) name = alt;
  }
#endif
  return name ? name + 1 : path;
}

static ant_value_t fs_watch_error(ant_t *js, int status, const char *path) {
  ant_value_t props = Ant_Object_CreateBare(js);
  const char *code = uv_err_name(status);
  js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  
  return js_mkerr_props(
    js, JS_ERR_TYPE,
    props, "%s: %s",
    path ? path : "watch",
    uv_strerror(status)
  );
}

static void fs_watcher_free(fs_watcher_t *watcher) {
  if (!watcher) return;
  Ant_List_Remove(watcher);
  free(watcher->path);
  free(watcher);
}

static uv_handle_t *fs_watcher_uv_handle(fs_watcher_t *watcher) {
  if (!watcher) return NULL;
  if (watcher->mode == FS_WATCH_MODE_STAT) return (uv_handle_t *)&watcher->handle.poll;
  return (uv_handle_t *)&watcher->handle.event;
}

static void fs_watcher_on_handle_closed(uv_handle_t *handle) {
  fs_watcher_t *watcher = (fs_watcher_t *)handle->data;

  if (!watcher) return;
  watcher->handle_closed = true;
  watcher->closing = false;
  if (watcher->finalized || !is_object_type(watcher->obj)) fs_watcher_free(watcher);
}

static void fs_watcher_close_native(fs_watcher_t *watcher) {
  uv_handle_t *handle = NULL;

  if (!watcher) return;
  if (watcher->closing || watcher->handle_closed) return;

  handle = fs_watcher_uv_handle(watcher);
  if (!handle) return;

  Ant_List_Remove(watcher);
  if (watcher->mode == FS_WATCH_MODE_STAT) uv_fs_poll_stop(&watcher->handle.poll);
  else ant_watch_stop(&watcher->handle.event);
  
  watcher->closing = true;
  uv_close(handle, fs_watcher_on_handle_closed);
}

static void fs_watcher_emit_error(fs_watcher_t *watcher, int status) {
  ant_value_t args[1];

  if (!watcher || vtype(watcher->obj) != kTypeObject) return;
  args[0] = fs_watch_error(fs_watcher_isolate(watcher), status, watcher->path);
  args[0] = js_take_thrown(fs_watcher_isolate(watcher), args[0]);
  eventemitter_emit_args(fs_watcher_isolate(watcher), watcher->obj, "error", args, 1);
}

static void fs_watcher_emit_change(fs_watcher_t *watcher, const char *filename, int events) {
  ant_value_t args[2];
  const char *event_name = "change";
  const char *name = filename;

  if (!watcher || vtype(watcher->obj) != kTypeObject) return;
  if ((events & UV_RENAME) != 0) event_name = "rename";
  if (!name || !*name) name = fs_watch_basename(watcher->path);

  args[0] = js_mkstr(fs_watcher_isolate(watcher), event_name, strlen(event_name));
  args[1] = name ? fs_path_result(fs_watcher_isolate(watcher), name, strlen(name), watcher->buffer_encoding) : Ant_Value_Undefined;
  if (is_err(args[1])) {
    ant_value_t error = js_take_thrown(fs_watcher_isolate(watcher), args[1]);
    eventemitter_emit_args(fs_watcher_isolate(watcher), watcher->obj, "error", &error, 1);
    return;
  }
  eventemitter_emit_args(fs_watcher_isolate(watcher), watcher->obj, "change", args, 2);
}

static void fs_watcher_invoke_watchfile_stats(
  fs_watcher_t *watcher,
  const uv_stat_t *curr,
  const uv_stat_t *prev
) {
  uv_stat_t curr_stat;
  uv_stat_t prev_stat;
  ant_value_t args[2];

  if (!watcher || !is_callable(watcher->callback)) return;

  memset(&curr_stat, 0, sizeof(curr_stat));
  memset(&prev_stat, 0, sizeof(prev_stat));
  if (curr) curr_stat = *curr;
  if (prev) prev_stat = *prev;

  watcher->last_stat = curr_stat;
  watcher->last_stat_valid = curr != NULL;

  args[0] = fs_stats_object_from_uv(fs_watcher_isolate(watcher), &curr_stat, false);
  args[1] = fs_stats_object_from_uv(fs_watcher_isolate(watcher), &prev_stat, false);
  fs_call_callback(fs_watcher_isolate(watcher), watcher->callback, args, 2);
}

static void fs_watcher_on_event(
  uv_fs_event_t *handle,
  const char *filename,
  int events,
  int status
) {
  fs_watcher_t *watcher = (fs_watcher_t *)handle->data;

  if (!watcher) return;
  if (status < 0) {
    fs_watcher_emit_error(watcher, status);
    return;
  }

  if ((events & (UV_CHANGE | UV_RENAME)) == 0) return;
  fs_watcher_emit_change(watcher, filename, events);
}

static void fs_watcher_on_poll(
  uv_fs_poll_t *handle,
  int status,
  const uv_stat_t *prev,
  const uv_stat_t *curr
) {
  fs_watcher_t *watcher = (fs_watcher_t *)handle->data;
  uv_stat_t missing = {0};

  if (!watcher) return;
  if (status < 0 && status != UV_ENOENT) return;
  if (status == UV_ENOENT) {
    if (watcher->last_stat_valid) fs_watcher_invoke_watchfile_stats(watcher, &missing, &watcher->last_stat);
    else fs_watcher_invoke_watchfile_stats(watcher, &missing, &missing);
    return;
  }

  fs_watcher_invoke_watchfile_stats(watcher, curr, prev);
}

static ant_value_t js_fswatcher_close(ant_params_t) {
  fs_watcher_t *watcher = fs_watcher_data(call_this);

  if (!watcher) return call_this;
  fs_watcher_close_native(watcher);
  return call_this;
}

static ant_value_t js_fswatcher_ref(ant_params_t) {
  fs_watcher_t *watcher = fs_watcher_data(call_this);
  uv_handle_t *handle = NULL;

  if (!watcher || watcher->handle_closed) return call_this;
  handle = fs_watcher_uv_handle(watcher);
  if (handle) uv_ref(handle);
  watcher->persistent = true;
  return call_this;
}

static ant_value_t js_fswatcher_unref(ant_params_t) {
  fs_watcher_t *watcher = fs_watcher_data(call_this);
  uv_handle_t *handle = NULL;

  if (!watcher || watcher->handle_closed) return call_this;
  handle = fs_watcher_uv_handle(watcher);
  if (handle) uv_unref(handle);
  watcher->persistent = false;
  return call_this;
}

static ant_value_t js_fswatcher_ctor(ant_params_t) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "FSWatcher cannot be constructed directly");
}

static void fs_watcher_finalize(ant_t *js, ant_object_t *obj) {
  fs_watcher_t *watcher = NULL;
  ant_value_t value = js_obj_from_ptr(obj);

  watcher = (fs_watcher_t *)js_get_native(value, FS_WATCHER_NATIVE_TAG);
  js_clear_native(value, FS_WATCHER_NATIVE_TAG);
  if (!watcher) return;

  watcher->finalized = true;
  fs_watcher_close_native(watcher);
  if (watcher->handle_closed) fs_watcher_free(watcher);
}

static void fs_init_watch_constructors(ant_t *js) {
  ant_value_t events = 0;
  ant_value_t ee_ctor = 0;
  ant_value_t ee_proto = 0;

  if (js->builtins.fswatcher_proto && js->builtins.fswatcher_ctor) return;

  events = events_library(js);
  ee_ctor = js_get(js, events, "EventEmitter");
  ee_proto = js_get(js, ee_ctor, "prototype");

  js->builtins.fswatcher_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.fswatcher_proto, ee_proto);
  
  js_set(js, js->builtins.fswatcher_proto, "close", Ant_Function_Create(js_fswatcher_close));
  js_set(js, js->builtins.fswatcher_proto, "ref", Ant_Function_Create(js_fswatcher_ref));
  js_set(js, js->builtins.fswatcher_proto, "unref", Ant_Function_Create(js_fswatcher_unref));
  
  js_set_tostringtag(js, js->builtins.fswatcher_proto, js_mkstr(js, "FSWatcher", 9));
  js->builtins.fswatcher_ctor = Ant_Function_CreateConstructor(js, js_fswatcher_ctor, js->builtins.fswatcher_proto, "FSWatcher", 0);
}

static bool fs_parse_watch_options(ant_native_params_t, fs_watch_options_t *out) {
  ant_value_t options = Ant_Value_Undefined;
  ant_value_t persistent_val = Ant_Value_Undefined;

  if (!out) return false;

  memset(out, 0, sizeof(*out));
  out->persistent = true;
  out->listener = Ant_Value_Undefined;

  if (nargs > 1) {
    if (is_callable(args[1])) out->listener = args[1];
    else options = args[1];
  }

  if (nargs > 2 && is_callable(args[2])) out->listener = args[2];
  out->buffer_encoding = fs_buffer_encoding(js, options);
  if (vtype(options) == kTypeUndefined || vtype(options) == kTypeNull || vtype(options) == kTypeString) return true;
  if (vtype(options) != kTypeObject) return false;

  persistent_val = js_get(js, options, "persistent");
  if (vtype(persistent_val) != kTypeUndefined) out->persistent = js_truthy(js, persistent_val);
  out->recursive = js_truthy(js, js_get(js, options, "recursive"));
  return true;
}

static bool fs_parse_watchfile_options(
  ant_native_params_t,
  fs_watchfile_options_t *out
) {
  ant_value_t options = Ant_Value_Undefined;
  ant_value_t persistent_val = Ant_Value_Undefined;

  if (!out) return false;

  memset(out, 0, sizeof(*out));
  out->persistent = true;
  out->interval_ms = 5007;
  out->listener = Ant_Value_Undefined;

  if (nargs > 1) {
    if (is_callable(args[1])) {
      out->listener = args[1];
      return true;
    }
    options = args[1];
  }

  if (nargs > 2 && is_callable(args[2])) out->listener = args[2];
  if (!is_callable(out->listener)) return false;
  if (vtype(options) == kTypeUndefined || vtype(options) == kTypeNull) return true;
  if (vtype(options) != kTypeObject) return false;

  persistent_val = js_get(js, options, "persistent");
  if (vtype(persistent_val) != kTypeUndefined) out->persistent = js_truthy(js, persistent_val);
  {
    ant_value_t interval_val = js_get(js, options, "interval");
    if (vtype(interval_val) == kTypeNumber && Ant_Value_AsNumberUnchecked(interval_val) > 0)
      out->interval_ms = (unsigned int)Ant_Value_AsNumberUnchecked(interval_val);
  }
  return true;
}

static fs_watcher_t *fs_watcher_new(ant_t *js, fs_watch_mode_t mode) {
  fs_watcher_t *watcher = calloc(1, sizeof(*watcher));

  if (!watcher) return NULL;
  watcher->obj = Ant_Value_Undefined;
  watcher->callback = Ant_Value_Undefined;
  watcher->persistent = true;
  watcher->mode = mode;
  
  return watcher;
}

static int fs_watcher_start_event(ant_t *js, fs_watcher_t *watcher, const char *path, bool persistent, bool recursive) {
  unsigned int flags = 0;

  if (!watcher || !path) return UV_EINVAL;
#ifdef UV_FS_EVENT_RECURSIVE
  if (recursive) flags |= UV_FS_EVENT_RECURSIVE;
#else
  (void)recursive;
#endif

  watcher->persistent = persistent;
  return ant_watch_start(
    js->loop,
    &watcher->handle.event,
    path, fs_watcher_on_event,
    watcher, flags, &watcher->path
  );
}

static int fs_watcher_start_poll(ant_t *js, fs_watcher_t *watcher, const char *path, bool persistent, unsigned int interval_ms) {
  int rc = 0;

  if (!watcher || !path) return UV_EINVAL;

  watcher->path = ant_watch_resolve_path(path);
  if (!watcher->path) return UV_ENOMEM;

  rc = uv_fs_poll_init(js->loop, &watcher->handle.poll);
  if (rc != 0) goto fail;

  watcher->handle.poll.data = watcher;
  rc = uv_fs_poll_start(&watcher->handle.poll, fs_watcher_on_poll, watcher->path, interval_ms);
  if (rc != 0) goto fail;

  watcher->persistent = persistent;
  return 0;

fail:
  free(watcher->path);
  watcher->path = NULL;
  return rc;
}

static ant_value_t fs_watcher_make_object(ant_t *js, fs_watcher_t *watcher) {
  ant_value_t obj = 0;

  if (!watcher) return Ant_Error_CreateOutOfMemory(js);
  fs_init_watch_constructors(js);

  obj = Ant_Object_CreateBare(js);
  js_set_proto_init(obj, js->builtins.fswatcher_proto);
  js_set_native(obj, watcher, FS_WATCHER_NATIVE_TAG);
  js_set_finalizer(obj, fs_watcher_finalize);
  watcher->obj = obj;
  
  return obj;
}

static const char *fs_uv_syscall_name(uv_fs_type type) {
  switch (type) {
    case UV_FS_OPEN:      return "open";
    case UV_FS_CLOSE:     return "close";
    case UV_FS_READ:      return "read";
    case UV_FS_WRITE:     return "write";
    case UV_FS_STAT:      return "stat";
    case UV_FS_LSTAT:     return "lstat";
    case UV_FS_FSTAT:     return "fstat";
    case UV_FS_FTRUNCATE: return "ftruncate";
    case UV_FS_UTIME:     return "utime";
    case UV_FS_FUTIME:    return "futime";
    case UV_FS_ACCESS:    return "access";
    case UV_FS_CHMOD:     return "chmod";
    case UV_FS_FSYNC:     return "fsync";
    case UV_FS_UNLINK:    return "unlink";
    case UV_FS_RMDIR:     return "rmdir";
    case UV_FS_MKDIR:     return "mkdir";
    case UV_FS_MKDTEMP:   return "mkdtemp";
    case UV_FS_RENAME:    return "rename";
    case UV_FS_SCANDIR:   return "scandir";
    case UV_FS_LINK:      return "link";
    case UV_FS_SYMLINK:   return "symlink";
    case UV_FS_READLINK:  return "readlink";
    case UV_FS_REALPATH:  return "realpath";
    case UV_FS_COPYFILE:  return "copyfile";
    case UV_FS_OPENDIR:   return "opendir";
    case UV_FS_READDIR:   return "readdir";
    case UV_FS_CLOSEDIR:  return "closedir";
    default:              return NULL;
  }
}

static void fs_request_fail(fs_request_t *req, int uv_code) {
  req->failed = 1;
  req->error_code = uv_code;
  req->syscall = fs_uv_syscall_name(req->uv_req.fs_type);
  if (req->error_msg) free(req->error_msg);
  req->error_msg = strdup(uv_strerror(uv_code));
}

static ant_value_t fs_coerce_path(ant_t *js, ant_value_t arg) {
  if (vtype(arg) != kTypeString) {
    TypedArrayData *ta = buffer_get_typedarray_data(arg);
    
    if (ta && ta->type == TYPED_ARRAY_UINT8) {
      uint8_t *bytes; size_t len;
      if (!Ant_Buffer_GetViewBytes(ta, &bytes, &len))
        return js_mkerr_typed(js, JS_ERR_TYPE, "path must not be detached");
      arg = js_mkstr(js, len ? (const char *)bytes : "", len);
    } else {
      ant_value_t err = Ant_Value_Undefined;
      int like = Ant_URL_IsURLLike(js, arg, &err);
      
      if (like < 0) return err;
      if (!like) return Ant_Value_Undefined;
      
      arg = Ant_URL_FileURLToPath(js, arg);
    }
  }
  
  if (is_err(arg)) return arg;
  if (vtype(arg) != kTypeString) return Ant_Value_Undefined;
  
  size_t len;
  const char *bytes = js_getstr(js, arg, &len);
  
  if (bytes && memchr(bytes, '\0', len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "path must not contain null bytes");
  
  return arg;
}

static int fs_remove_path_recursive(const char *path, bool recursive, bool force) {
  uv_fs_t req;
  
  int result = uv_fs_lstat(NULL, &req, path, NULL);
  if (result < 0) {
    uv_fs_req_cleanup(&req);
    return (force && result == UV_ENOENT) ? 0 : result;
  }

  uv_stat_t statbuf = req.statbuf;
  uv_fs_req_cleanup(&req);

  if ((statbuf.st_mode & S_IFMT) != S_IFDIR) {
    result = uv_fs_unlink(NULL, &req, path, NULL);
    uv_fs_req_cleanup(&req);
    return (force && result == UV_ENOENT) ? 0 : result;
  }

  if (!recursive) return UV_EISDIR;
  result = uv_fs_scandir(NULL, &req, path, 0, NULL);
  
  if (result < 0) {
    uv_fs_req_cleanup(&req);
    return (force && result == UV_ENOENT) ? 0 : result;
  }

  for (;;) {
    uv_dirent_t entry;
    result = uv_fs_scandir_next(&req, &entry);
    if (result == UV_EOF) break;
    if (result < 0) {
      uv_fs_req_cleanup(&req);
      return result;
    }
    
    size_t path_len = strlen(path);
    size_t name_len = strlen(entry.name);
    
    bool needs_sep = path_len > 0 && path[path_len - 1] != '/';
    char *child = malloc(path_len + (needs_sep ? 1u : 0u) + name_len + 1u);
    if (!child) {
      uv_fs_req_cleanup(&req);
      return UV_ENOMEM;
    }
    
    memcpy(child, path, path_len);
    if (needs_sep) child[path_len++] = '/';
    memcpy(child + path_len, entry.name, name_len + 1u);
    
    result = fs_remove_path_recursive(child, true, force);
    free(child);
    if (result < 0) {
      uv_fs_req_cleanup(&req);
      return result;
    }
  }

  uv_fs_req_cleanup(&req);
  result = uv_fs_rmdir(NULL, &req, path, NULL);
  uv_fs_req_cleanup(&req);
  return (force && result == UV_ENOENT) ? 0 : result;
}

static bool fs_parse_rm_options(ant_t *js, ant_value_t options, bool *recursive_out, bool *force_out) {
  if (recursive_out) *recursive_out = false;
  if (force_out) *force_out = false;

  if (vtype(options) == kTypeUndefined || vtype(options) == kTypeNull) return true;
  if (vtype(options) != kTypeObject) return false;

  if (recursive_out) *recursive_out = js_truthy(js, js_get(js, options, "recursive"));
  if (force_out) *force_out = js_truthy(js, js_get(js, options, "force"));
  return true;
}

static ant_value_t fs_rm_impl(ant_native_params_t, bool return_promise) {
  ant_value_t promise = 0;
  ant_value_t path_val;
  size_t path_len = 0;
  const char *path = NULL;
  bool recursive = false;
  bool force = false;
  int result;

  if (return_promise) promise = js_mkpromise(js);
  if (nargs < 1) {
    ant_value_t err = js_mkerr(js, "rm() requires a path argument");
    if (!return_promise) return err;
    js_reject_promise(js, promise, err);
    return promise;
  }

  path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) {
    ant_value_t err = js_mkerr(js, "rm() path must be a string");
    if (!return_promise) return err;
    js_reject_promise(js, promise, err);
    return promise;
  }

  path = js_getstr(js, path_val, &path_len);
  if (!path) {
    ant_value_t err = js_mkerr(js, "Failed to get path string");
    if (!return_promise) return err;
    js_reject_promise(js, promise, err);
    return promise;
  }

  if (!fs_parse_rm_options(js, nargs >= 2 ? args[1] : Ant_Value_Undefined, &recursive, &force)) {
    ant_value_t err = js_mkerr_typed(js, JS_ERR_TYPE, "rm() options must be an object");
    if (!return_promise) return err;
    js_reject_promise(js, promise, err);
    return promise;
  }

  result = fs_remove_path_recursive(path, recursive, force);
  if (result < 0) {
    ant_value_t err = js_mkerr(js, "%s", uv_strerror(result));
    if (!return_promise) return err;
    js_reject_promise(js, promise, err);
    return promise;
  }

  if (!return_promise) return Ant_Value_Undefined;
  js_resolve_promise(js, promise, Ant_Value_Undefined);
  return promise;
}

static fs_encoding_t parse_encoding(ant_t *js, ant_value_t arg) {
  size_t len;
  const char *str = NULL;

  if (vtype(arg) == kTypeString) str = js_getstr(js, arg, &len);
  else if (vtype(arg) == kTypeObject) {
    ant_value_t enc = js_get(js, arg, "encoding");
    if (vtype(enc) == kTypeString) str = js_getstr(js, enc, &len);
  }

  if (!str) return FS_ENC_NONE;

  if (len == 4 && memcmp(str, "utf8", 4) == 0)      return FS_ENC_UTF8;
  if (len == 5 && memcmp(str, "utf-8", 5) == 0)     return FS_ENC_UTF8;
  if (len == 7 && memcmp(str, "utf16le", 7) == 0)   return FS_ENC_UTF16LE;
  if (len == 4 && memcmp(str, "ucs2", 4) == 0)      return FS_ENC_UTF16LE;
  if (len == 5 && memcmp(str, "ucs-2", 5) == 0)     return FS_ENC_UTF16LE;
  if (len == 6 && memcmp(str, "latin1", 6) == 0)    return FS_ENC_LATIN1;
  if (len == 6 && memcmp(str, "binary", 6) == 0)    return FS_ENC_LATIN1;
  if (len == 6 && memcmp(str, "base64", 6) == 0)    return FS_ENC_BASE64;
  if (len == 9 && memcmp(str, "base64url", 9) == 0) return FS_ENC_BASE64URL;
  if (len == 3 && memcmp(str, "hex", 3) == 0)       return FS_ENC_HEX;
  if (len == 5 && memcmp(str, "ascii", 5) == 0)     return FS_ENC_ASCII;

  return FS_ENC_NONE;
}

static ant_value_t encode_data(ant_t *js, const char *data, size_t len, fs_encoding_t enc) {
  switch (enc) {
    case FS_ENC_UTF8: return js_mkstr_utf8(js, data, len);

    case FS_ENC_LATIN1:
    case FS_ENC_ASCII: {
      ant_value_t result = Ant_Value_Undefined;
      const char *name = enc == FS_ENC_LATIN1 ? "latin1" : "ascii";
      buffer_bytes_to_string(js, (const uint8_t *)data, len, name, strlen(name), &result);
      return result;
    }

    case FS_ENC_HEX: {
      char *out = malloc(len * 2);
      if (!out) return Ant_Error_CreateOutOfMemory(js);
      for (size_t i = 0; i < len; i++) {
        out[i * 2] = hex_char((unsigned char)data[i] >> 4);
        out[i * 2 + 1] = hex_char(data[i]);
      }
      ant_value_t result = js_mkstr(js, out, len * 2);
      free(out); return result;
    }

    case FS_ENC_BASE64: {
      size_t out_len;
      char *out = ant_base64_encode((const uint8_t *)data, len, &out_len);
      if (!out) return Ant_Error_CreateOutOfMemory(js);
      ant_value_t result = js_mkstr(js, out, out_len);
      free(out); return result;
    }

    case FS_ENC_BASE64URL: {
      size_t out_len;
      char *out = ant_base64_encode((const uint8_t *)data, len, &out_len);
      if (!out) return Ant_Error_CreateOutOfMemory(js);
      for (size_t i = 0; i < out_len; i++) {
        if (out[i] == '+') out[i] = '-';
        else if (out[i] == '/') out[i] = '_';
      }
      while (out_len > 0 && out[out_len - 1] == '=') out_len--;
      ant_value_t result = js_mkstr(js, out, out_len);
      free(out); return result;
    }

    case FS_ENC_UTF16LE: {
      const unsigned char *s = (const unsigned char *)data;
      char *out = malloc((len / 2) * 4);
      if (!out) return Ant_Error_CreateOutOfMemory(js);
      size_t j = 0;
      for (size_t i = 0; i + 1 < len; i += 2) {
        uint32_t cp = s[i] | (s[i + 1] << 8);
        bool is_hi = cp >= 0xD800 && cp <= 0xDBFF && i + 3 < len;
        uint32_t lo = is_hi ? s[i + 2] | (s[i + 3] << 8) : 0;
        bool is_pair = is_hi && lo >= 0xDC00 && lo <= 0xDFFF;
        if (is_pair) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
        j += utf8_encode(cp, out + j);
      }
      ant_value_t result = js_mkstr(js, out, j);
      free(out); return result;
    }

    default: return js_mkstr_utf8(js, data, len);
  }
}

static ant_value_t fs_rejected_promise(ant_t *js, ant_value_t err) {
  GC_ROOT_SAVE(mark, js);
  if (is_err(err)) err = js_take_thrown(js, err);
  GC_ROOT_PIN(js, err);

  ant_value_t promise = js_mkpromise(js);
  if (!is_err(promise)) js_reject_promise(js, promise, err);
  GC_ROOT_RESTORE(js, mark);
  return promise;
}

static ant_value_t fs_resolved_promise(ant_t *js, ant_value_t value) {
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, value);
  
  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) {
    GC_ROOT_RESTORE(js, mark);
    return promise;
  }
  
  GC_ROOT_PIN(js, promise);
  js_resolve_promise(js, promise, value);
  GC_ROOT_RESTORE(js, mark);
  
  return promise;
}

static ant_value_t fs_filehandle_require_this(ant_t *js, ant_value_t call_this) {
  if (!is_object_type(call_this) || !js_check_native_tag(call_this, FS_FILEHANDLE_NATIVE_TAG))
    return js_mkerr_typed(js, JS_ERR_TYPE, "FileHandle method called on incompatible receiver");
  return call_this;
}

static ant_value_t fs_filehandle_get_fd(ant_t *js, ant_value_t handle_obj) {
  ant_value_t fd_val = js_get_slot(handle_obj, SLOT_DATA);
  if (vtype(fd_val) != kTypeNumber)
    return js_mkerr_typed(js, JS_ERR_TYPE, "FileHandle is closed");
  return fd_val;
}

static ant_value_t builtin_fs_filehandle_close(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = js_get_slot(handle_obj, SLOT_DATA);
  if (vtype(fd_val) != kTypeNumber)
    return fs_resolved_promise(js, Ant_Value_Undefined);
    
  uv_fs_t req;
  int result = uv_fs_close(js->loop, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), NULL);
  uv_fs_req_cleanup(&req);
  if (result < 0) return fs_rejected_promise(js, fs_mk_uv_error(js, result, "close", NULL, NULL));

  fs_filehandle_mark_closed(js, handle_obj);
  return fs_resolved_promise(js, Ant_Value_Undefined);
}

static ant_value_t builtin_fs_filehandle_stat(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = fs_filehandle_get_fd(js, handle_obj);
  if (is_err(fd_val)) return fs_rejected_promise(js, fd_val);

  uv_fs_t req;
  int result = uv_fs_fstat(NULL, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), NULL);
  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "fstat", NULL, NULL);
    uv_fs_req_cleanup(&req);
    return fs_rejected_promise(js, err);
  }

  ant_value_t stat_obj = fs_stats_object_from_uv(js, &req.statbuf, fs_stat_bigint_option(js, nargs > 0 ? args[0] : Ant_Value_Undefined));
  uv_fs_req_cleanup(&req);
  return fs_resolved_promise(js, stat_obj);
}

static ant_value_t builtin_fs_filehandle_sync(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = fs_filehandle_get_fd(js, handle_obj);
  if (is_err(fd_val)) return fs_rejected_promise(js, fd_val);

  uv_fs_t req;
  int result = uv_fs_fsync(js->loop, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), NULL);
  uv_fs_req_cleanup(&req);
  if (result < 0) return fs_rejected_promise(js, fs_mk_uv_error(js, result, "fsync", NULL, NULL));

  return fs_resolved_promise(js, Ant_Value_Undefined);
}

static ant_value_t builtin_fs_filehandle_read(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = fs_filehandle_get_fd(js, handle_obj);
  if (is_err(fd_val)) return fs_rejected_promise(js, fd_val);
  if (nargs < 1) return fs_rejected_promise(js, js_mkerr(js, "FileHandle.read() requires a buffer argument"));

  TypedArrayData *ta_data = buffer_get_typedarray_data(args[0]);
  uint8_t *buf_data; size_t buf_len;
  
  if (!Ant_Buffer_GetViewBytes(ta_data, &buf_data, &buf_len))
    return fs_rejected_promise(js, js_mkerr(js, "FileHandle.read() buffer must be a Buffer or TypedArray"));

  fs_io_args_t io = fs_io_args_init();
  fs_io_args_from_list(args, nargs, 1, &io);

  size_t offset = 0, length = 0;
  switch (fs_io_window(&io, buf_len, &offset, &length)) {
    case FS_IO_BAD_OFFSET: return fs_rejected_promise(js, js_mkerr_typed(js, JS_ERR_RANGE, "offset is out of bounds"));
    case FS_IO_BAD_LENGTH: return fs_rejected_promise(js, js_mkerr_typed(js, JS_ERR_RANGE, "length extends beyond buffer"));
    case FS_IO_OK: break;
  }

  uv_buf_t buf = uv_buf_init((char *)(buf_data + offset), (unsigned int)length); uv_fs_t req;
  int result = uv_fs_read(js->loop, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), &buf, 1, io.position, NULL);
  
  uv_fs_req_cleanup(&req);
  if (result < 0) return fs_rejected_promise(js, fs_mk_uv_error(js, result, "read", NULL, NULL));
  
  ant_value_t out = fs_new_io_result(js, false, (double)result, args[0]);
  if (is_err(out)) return fs_rejected_promise(js, out);
  
  return fs_resolved_promise(js, out);
}

static ant_value_t builtin_fs_filehandle_write(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = fs_filehandle_get_fd(js, handle_obj);
  if (is_err(fd_val)) return fs_rejected_promise(js, fd_val);
  if (nargs < 1) return fs_rejected_promise(js, js_mkerr(js, "FileHandle.write() requires a data argument"));

  const char *write_data = NULL;
  size_t write_len = 0;
  int64_t position = -1;

  if (vtype(args[0]) == kTypeString) {
    write_data = js_getstr(js, args[0], &write_len);
    if (!write_data) return fs_rejected_promise(js, js_mkerr(js, "Failed to get string"));
    if (nargs >= 2 && vtype(args[1]) == kTypeNumber) position = (int64_t)Ant_Value_AsNumberUnchecked(args[1]);
  } else {
    fs_io_args_t io = fs_io_args_init();
    if (nargs >= 2 && vtype(args[1]) == kTypeObject) fs_io_args_from_options(js, args[1], &io);
    else if (nargs >= 2 && vtype(args[1]) == kTypeNumber) fs_io_args_from_list(args, nargs, 1, &io);
    position = io.position;

    uint8_t *buf_data; size_t buf_len;
    if (!fs_view_bytes(args[0], &buf_data, &buf_len))
      return fs_rejected_promise(js, js_mkerr(js, "FileHandle.write() data must be a Buffer, TypedArray, DataView, or string"));

    size_t offset = 0, length = 0;
    switch (fs_io_window(&io, buf_len, &offset, &length)) {
      case FS_IO_BAD_OFFSET: return fs_rejected_promise(js, js_mkerr_typed(js, JS_ERR_RANGE, "offset is out of bounds"));
      case FS_IO_BAD_LENGTH: return fs_rejected_promise(js, js_mkerr_typed(js, JS_ERR_RANGE, "length extends beyond buffer"));
      case FS_IO_OK: break;
    }
    
    write_data = (const char *)(buf_data + offset);
    write_len = length;
  }

  uv_buf_t buf = uv_buf_init((char *)write_data, (unsigned int)write_len); uv_fs_t req;
  int result = uv_fs_write(js->loop, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), &buf, 1, position, NULL);
  
  uv_fs_req_cleanup(&req);
  if (result < 0) return fs_rejected_promise(js, fs_mk_uv_error(js, result, "write", NULL, NULL));

  ant_value_t out = fs_new_io_result(js, true, (double)result, args[0]);
  if (is_err(out)) return fs_rejected_promise(js, out);
  
  return fs_resolved_promise(js, out);
}

static ant_value_t builtin_fs_filehandle_writeFile(ant_params_t) {
  ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);
  if (is_err(handle_obj)) return fs_rejected_promise(js, handle_obj);

  ant_value_t fd_val = fs_filehandle_get_fd(js, handle_obj);
  if (is_err(fd_val)) return fs_rejected_promise(js, fd_val);
  if (nargs < 1) return fs_rejected_promise(js, js_mkerr(js, "FileHandle.writeFile() requires data"));

  const char *data = NULL;
  size_t len = 0;

  if (vtype(args[0]) == kTypeString) {
    data = js_getstr(js, args[0], &len);
    if (!data) return fs_rejected_promise(js, js_mkerr(js, "Failed to get string"));
  } else {
    uint8_t *bytes;
    if (!fs_view_bytes(args[0], &bytes, &len))
      return fs_rejected_promise(js, js_mkerr(js, "FileHandle.writeFile() data must be a Buffer, TypedArray, DataView, or string"));
    data = (const char *)bytes;
  }

  size_t written = 0;
  while (written < len) {
    uv_buf_t buf = uv_buf_init((char *)(data + written), (unsigned int)(len - written));
    uv_fs_t req;
    int result = uv_fs_write(js->loop, &req, (uv_file)(int)Ant_Value_AsNumberUnchecked(fd_val), &buf, 1, -1, NULL);
    uv_fs_req_cleanup(&req);
    if (result < 0) return fs_rejected_promise(js, fs_mk_uv_error(js, result, "write", NULL, NULL));
    if (result == 0) return fs_rejected_promise(js, js_mkerr(js, "short write"));
    written += (size_t)result;
  }

  return fs_resolved_promise(js, Ant_Value_Undefined);
}

#define FS_STREAM(Name, name, ...)                                                                                  \
  static ant_value_t builtin_fs_filehandle_create##Name##Stream(ant_params_t) {                                     \
    ant_value_t handle_obj = fs_filehandle_require_this(js, call_this);                                                        \
    if (is_err(handle_obj)) return handle_obj;                                                                      \
    fs_init_stream_constructors(js);                                                                                \
    ant_value_t options = fs_filehandle_stream_options(js, handle_obj, nargs > 0 ? args[0] : Ant_Value_Undefined);         \
    return fs_create_##name##stream_impl(js, Ant_Value_Undefined, options, js->builtins.name##stream_proto, Ant_Value_Undefined); \
  }
#include "fs/streams.h"

static void fs_init_filehandle_proto(ant_t *js) {
  if (is_object_type(js->builtins.filehandle_proto)) return;
  js->builtins.filehandle_proto = Ant_Object_CreateBare(js);
  
  js_set_native(js->builtins.filehandle_proto, NULL, FS_FILEHANDLE_NATIVE_TAG);
  js_set(js, js->builtins.filehandle_proto, "close", Ant_Function_Create(builtin_fs_filehandle_close));
  js_set(js, js->builtins.filehandle_proto, "stat", Ant_Function_Create(builtin_fs_filehandle_stat));
  js_set(js, js->builtins.filehandle_proto, "sync", Ant_Function_Create(builtin_fs_filehandle_sync));
  js_set(js, js->builtins.filehandle_proto, "read", Ant_Function_Create(builtin_fs_filehandle_read));
  js_set(js, js->builtins.filehandle_proto, "write", Ant_Function_Create(builtin_fs_filehandle_write));
  js_set(js, js->builtins.filehandle_proto, "writeFile", Ant_Function_Create(builtin_fs_filehandle_writeFile));
  
  #define FS_STREAM(Name, ...) \
    js_set(js, js->builtins.filehandle_proto, "create" #Name "Stream", Ant_Function_Create(builtin_fs_filehandle_create##Name##Stream));
  #include "fs/streams.h"
  
  js_set_sym(js, js->builtins.filehandle_proto, js->sym.asyncDispose_sym, Ant_Function_Create(builtin_fs_filehandle_close));
  js_set_tostringtag(js, js->builtins.filehandle_proto, js_mkstr(js, "FileHandle", 10));
}

static ant_value_t fs_make_filehandle(ant_t *js, int fd) {
  fs_init_filehandle_proto(js);
  ant_value_t handle = Ant_Object_CreateBare(js);
  
  js_set_native(handle, NULL, FS_FILEHANDLE_NATIVE_TAG);
  js_set_proto_init(handle, js->builtins.filehandle_proto);
  js_set_slot(handle, SLOT_DATA, Ant_Value_FromNumber((double)fd));
  js_set(js, handle, "fd", Ant_Value_FromNumber((double)fd));
  
  return handle;
}

static bool fs_buffer_encoding(ant_t *js, ant_value_t options) {
  ant_value_t encoding = is_object_type(options) ? js_get(js, options, "encoding") : options;
  if (vtype(encoding) != kTypeString) return false;
  size_t len;
  const char *value = js_getstr(js, encoding, &len);
  return value && len == 6 && memcmp(value, "buffer", 6) == 0;
}

static ant_value_t fs_read_to_uint8array(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
}

static ant_value_t fs_path_result(ant_t *js, const char *data, size_t len, bool as_buffer) {
  return as_buffer ? fs_read_to_uint8array(js, data, len) : js_mkstr_utf8(js, data, len);
}

static ant_value_t fs_request_error(ant_t *js, fs_request_t *req) {
  ant_value_t err = req->error_code
    ? fs_mk_uv_error(js, req->error_code, req->syscall, req->path, req->path2)
    : js_mkerr(js, "%s", req->error_msg ? req->error_msg : "Unknown error");
  return Ant_Error_ConsumeMarker(js, err);
}

static ant_value_t fs_request_result(ant_t *js, fs_request_t *req) {
  if (!req->data) return Ant_Value_Undefined;

  switch (req->op_type) {
    case FS_OP_READ: return req->encoding != FS_ENC_NONE
      ? encode_data(js, req->data, req->data_len, req->encoding)
      : fs_read_to_uint8array(js, req->data, req->data_len);
    case FS_OP_READ_BYTES: return js_mkstr_utf8(js, req->data, req->data_len);
    case FS_OP_REALPATH:
    case FS_OP_MKDTEMP: return fs_path_result(js, req->data, req->data_len, req->buffer_encoding);
    default: return Ant_Value_Undefined;
  }
}

static void complete_request(fs_request_t *req) {
  ant_t *js = fs_req_isolate(req);

  if (req->failed) js_reject_promise(js, req->promise, fs_request_error(js, req));
  else if (abort_signal_is_aborted(req->signal)) js_reject_promise(js, req->promise, abort_signal_make_error(js, req->signal));
  
  else {
    ant_value_t result = fs_request_result(js, req);
    if (is_err(result)) js_reject_promise(js, req->promise, result);
    else js_resolve_promise(js, req->promise, result);
  }

  free_fs_request(req);
}

static void fs_read_close_and_complete(fs_request_t *req) {
  uv_fs_t close_req;
  uv_fs_close(req->uv_req.loop, &close_req, req->fd, NULL);
  uv_fs_req_cleanup(&close_req);
  req->completed = 1;
  complete_request(req);
}

static void on_read_complete(uv_fs_t *uv_req);

static int fs_read_next_chunk(fs_request_t *req) {
  if (req->data_len == req->data_cap) {
    size_t cap = req->data_cap ? req->data_cap * 2 : 64 * 1024;
    char *grown = realloc(req->data, cap + 1);
    if (!grown) return UV_ENOMEM;
    req->data = grown;
    req->data_cap = cap;
  }

  size_t want = req->data_cap - req->data_len;
  if (want > INT_MAX) want = INT_MAX;

  uv_buf_t buf = uv_buf_init(req->data + req->data_len, (unsigned int)want);
  return uv_fs_read(req->uv_req.loop, &req->uv_req, req->fd, &buf, 1, -1, on_read_complete);
}

static void on_read_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  ssize_t n = uv_req->result;
  uv_fs_req_cleanup(uv_req);

  if (n < 0) {
    fs_request_fail(req, (int)n);
    fs_read_close_and_complete(req);
    return;
  }

  if (n == 0) {
    fs_read_close_and_complete(req);
    return;
  }

  req->data_len += (size_t)n;
  int result = fs_read_next_chunk(req);
  if (result < 0) {
    fs_request_fail(req, result);
    fs_read_close_and_complete(req);
  }
}

static void on_open_for_read(uv_fs_t *uv_req) {
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->fd = (int)uv_req->result;
  uv_fs_req_cleanup(uv_req);
  
  uv_fs_t stat_req;
  int stat_result = uv_fs_fstat(uv_req->loop, &stat_req, req->fd, NULL);
  
  if (stat_result < 0) {
    fs_request_fail(req, stat_result);
    req->completed = 1;
    uv_fs_t close_req;
    uv_fs_close(uv_req->loop, &close_req, req->fd, NULL);
    uv_fs_req_cleanup(&close_req);
    complete_request(req);
    return;
  }
  
  size_t file_size = stat_req.statbuf.st_size;
  uv_fs_req_cleanup(&stat_req);
  
  req->data_cap = file_size + 1;
  req->data = malloc(req->data_cap + 1);
  if (!req->data) {
    req->failed = 1;
    req->error_msg = strdup("Out of memory");
    fs_read_close_and_complete(req);
    return;
  }
  
  int read_result = fs_read_next_chunk(req);
  if (read_result < 0) {
    fs_request_fail(req, read_result);
    fs_read_close_and_complete(req);
  }
}

static void on_write_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }
  
  uv_fs_t close_req;
  uv_fs_close(uv_req->loop, &close_req, req->fd, NULL);
  uv_fs_req_cleanup(&close_req);
  
  req->completed = 1;
  complete_request(req);
}

static void on_open_for_write(uv_fs_t *uv_req) {
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->fd = (int)uv_req->result;
  uv_fs_req_cleanup(uv_req);
  
  uv_buf_t buf = uv_buf_init(req->data, (unsigned int)req->data_len);
  int write_result = uv_fs_write(uv_req->loop, uv_req, req->fd, &buf, 1, 0, on_write_complete);
  
  if (write_result < 0) {
    fs_request_fail(req, write_result);
    req->completed = 1;
    uv_fs_t close_req;
    uv_fs_close(uv_req->loop, &close_req, req->fd, NULL);
    uv_fs_req_cleanup(&close_req);
    complete_request(req);
    return;
  }
}

static void on_unlink_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }
  
  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static void on_rename_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }

  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static void on_symlink_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }

  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static void on_link_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }

  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static bool mkdirp_is_separator(char ch) {
#ifdef _WIN32
  return ch == '/' || ch == '\\';
#else
  return ch == '/';
#endif
}

static size_t mkdirp_root_length(const char *path, size_t len) {
  if (len == 0) return 0;

#ifdef _WIN32
  if (len >= 2 && mkdirp_is_separator(path[0]) && mkdirp_is_separator(path[1])) {
    size_t i = 2;
    for (int parts = 0; parts < 2; parts++) {
      while (i < len && mkdirp_is_separator(path[i])) i++;
      size_t start = i;
      while (i < len && !mkdirp_is_separator(path[i])) i++;
      if (i == start) return 2;
    }
    while (i < len && mkdirp_is_separator(path[i])) i++;
    return i;
  }

  if (len >= 2 && path[1] == ':')
    return len >= 3 && mkdirp_is_separator(path[2]) ? 3 : 2;
#endif

  return mkdirp_is_separator(path[0]) ? 1 : 0;
}

static int mkdirp(const char *path, mode_t mode) {
  int result = -1;
  char *tmp = strdup(path);
  
  if (!tmp) return result;
  defer free(tmp);

  size_t len = strlen(tmp);
#ifdef _WIN32
  if (len >= 2 && tmp[1] == ':' && (len == 2 || !mkdirp_is_separator(tmp[2]))) {
    errno = EINVAL;
    return result;
  }
#endif

  size_t root_len = mkdirp_root_length(tmp, len);
  while (len > root_len && mkdirp_is_separator(tmp[len - 1])) tmp[--len] = '\0';
  if (len == 0) {
    errno = ENOENT;
    return result;
  }

  for (char *p = tmp + root_len; *p; p++) {
    if (!mkdirp_is_separator(*p)) continue;
    if (p == tmp + root_len || mkdirp_is_separator(p[-1])) continue;
    char separator = *p;
    *p = '\0';
  #ifdef _WIN32
    _mkdir(tmp);
  #else
    mkdir(tmp, mode);
  #endif
    *p = separator;
  }

#ifdef _WIN32
  result = _mkdir(tmp);
#else
  result = mkdir(tmp, mode);
#endif
  if (result != 0 && errno == EEXIST) result = 0;
  return result;
}

static void on_mkdir_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
  if (!req->recursive || uv_req->result != UV_EEXIST) {
    fs_request_fail(req, (int)uv_req->result);
  }}
  
  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static void on_rmdir_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
  }
  
  uv_fs_req_cleanup(uv_req);
  req->completed = 1;
  complete_request(req);
}

static void on_stat_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  ant_value_t stat_obj = fs_stats_object_from_uv(fs_req_isolate(req), &uv_req->statbuf, req->bigint);
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, stat_obj);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_realpath_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0 || !uv_req->ptr) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }

  req->data = strdup((const char *)uv_req->ptr);
  if (!req->data) {
    req->failed = 1;
    req->error_msg = strdup("Out of memory");
    req->completed = 1;
    complete_request(req);
    return;
  }

  req->data_len = strlen(req->data);
  req->completed = 1;
  complete_request(req);
}

static ant_value_t fs_glob_dispatch(ant_t *js, const char *name, ant_value_t this_val, ant_value_t *args, int nargs) {
  static const char module[] = "ant:internal/fs_glob";
  ant_value_t ns = js_esm_import_sync_cstr(js, module, sizeof(module) - 1);
  if (is_err(ns)) return ns;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t mod = esm_require_unwrap(js, ns);
  GC_ROOT_PIN(js, mod);

  ant_value_t fn = js_get(js, mod, name);
  GC_ROOT_PIN(js, fn);

  ant_value_t result = sv_call_value(js, fn, this_val, args, nargs);
  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

static ant_value_t builtin_fs_glob(ant_params_t) {
  return fs_glob_dispatch(js, "glob", call_this, args, nargs);
}

static ant_value_t builtin_fs_globSync(ant_params_t) {
  return fs_glob_dispatch(js, "globSync", call_this, args, nargs);
}

static ant_value_t builtin_fs_promises_glob(ant_params_t) {
  return fs_glob_dispatch(js, "globAsync", call_this, args, nargs);
}

static ant_value_t fs_path_join(ant_t *js, const char *a, const char *b) {
  bool found = false;
  ant_value_t path_ns = js_esm_load_node_builtin(js, "node:path", 9, &found);
  if (is_err(path_ns)) return path_ns;
  if (!found) return js_mkerr(js, "node:path is unavailable");

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t path_mod = esm_require_unwrap(js, path_ns);
  GC_ROOT_PIN(js, path_mod);
  
  ant_value_t join = js_get(js, path_mod, "join");
  GC_ROOT_PIN(js, join);
  
  ant_value_t join_args[2] = { js_mkstr(js, a, strlen(a)), Ant_Value_Undefined };
  GC_ROOT_PIN(js, join_args[0]);
  
  join_args[1] = js_mkstr_utf8(js, b, strlen(b));
  GC_ROOT_PIN(js, join_args[1]);
  
  ant_value_t joined = sv_call_value(js, join, path_mod, join_args, 2);
  GC_ROOT_RESTORE(js, root_mark);
  
  if (is_err(joined)) return joined;
  if (vtype(joined) != kTypeString) return js_mkerr(js, "path.join() did not return a string");
  return joined;
}

static ant_value_t fs_parent_path_value(ant_value_t original, ant_value_t coerced) {
  return buffer_get_typedarray_data(original) ? original : coerced;
}

static ant_value_t create_dirent_object(
  ant_t *js, const char *name, size_t name_len,
  uv_dirent_type_t type, bool as_buffer, ant_value_t parent_path
) {
  ant_value_t name_value = fs_path_result(js, name, name_len, as_buffer);
  if (is_err(name_value)) return name_value;
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, name_value);
  ant_value_t obj = Ant_Object_Create(js);
  js_set_proto(js, obj, js->builtins.dirent_proto);
  js_set(js, obj, "name", name_value);
  js_set(js, obj, "parentPath", parent_path);
  js_set_slot(obj, SLOT_DATA, Ant_Value_FromNumber((double)type));
  GC_ROOT_RESTORE(js, root_mark);
  return obj;
}

static void on_mkdtemp_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    uv_fs_req_cleanup(uv_req);
    return;
  }

  req->data = strdup(uv_req->path);
  if (!req->data) {
    req->failed = 1;
    req->error_msg = strdup("Out of memory");
    req->completed = 1;
    complete_request(req);
    uv_fs_req_cleanup(uv_req);
    return;
  }

  req->data_len = strlen(req->data);
  req->completed = 1;
  uv_fs_req_cleanup(uv_req);
  complete_request(req);
}

static void on_exists_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  ant_value_t result = Ant_Value_FromBool(uv_req->result >= 0);
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, result);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_access_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_Undefined);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_chmod_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }

  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_Undefined);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_readdir_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  ant_t *js = fs_req_isolate(req);
  GC_ROOT_SAVE(root_mark, js);
  
  ant_value_t parent = is_object_type(req->owner)
    ? req->owner
    : js_mkstr(js, req->path, strlen(req->path));
  GC_ROOT_PIN(js, parent);
  
  ant_value_t arr = Ant_Array_Create(js);
  GC_ROOT_PIN(js, arr);
  uv_dirent_t dirent;
  
  while (uv_fs_scandir_next(uv_req, &dirent) != UV_EOF) {
    ant_value_t entry = req->with_file_types
      ? create_dirent_object(js, dirent.name, strlen(dirent.name), dirent.type, req->buffer_encoding, parent)
      : fs_path_result(js, dirent.name, strlen(dirent.name), req->buffer_encoding);
    if (is_err(entry)) {
      GC_ROOT_RESTORE(js, root_mark);
      js_reject_promise(js, req->promise, entry);
      req->completed = 1;
      Ant_List_Remove(req);
      free_fs_request(req);
      return;
    }
    js_arr_push(js, arr, entry);
  }
  
  GC_ROOT_RESTORE(js, root_mark);
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, arr);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static int fs_read_all_fd(uv_file fd, char **out, size_t *out_len) {
  uv_fs_t req;
  size_t cap = 64 * 1024;
  size_t len = 0;

  if (uv_fs_fstat(NULL, &req, fd, NULL) == 0 && (req.statbuf.st_mode & S_IFMT) == S_IFREG && req.statbuf.st_size > 0)
    cap = (size_t)req.statbuf.st_size + 1;
  uv_fs_req_cleanup(&req);

  char *data = malloc(cap);
  if (!data) return UV_ENOMEM;

  for (;;) {
    if (len == cap) {
      char *grown = realloc(data, cap * 2);
      if (!grown) {
        free(data);
        return UV_ENOMEM;
      }
      data = grown;
      cap *= 2;
    }

    uv_buf_t buf = uv_buf_init(data + len, (unsigned int)(cap - len));
    int n = uv_fs_read(NULL, &req, fd, &buf, 1, -1, NULL);
    uv_fs_req_cleanup(&req);

    if (n == UV_EINTR) continue;
    #ifndef _WIN32
    if (n == UV_EAGAIN) {
      struct pollfd pfd = { .fd = fd, .events = POLLIN };
      poll(&pfd, 1, -1);
      continue;
    }
    #endif
    if (n < 0) {
      free(data);
      return n;
    }
    if (n == 0) break;
    len += (size_t)n;
  }

  *out = data;
  *out_len = len;
  return 0;
}

static ant_value_t fs_path_arg_cstr(ant_t *js, ant_value_t *arg, const char *fn_name, char **out) {
  ant_value_t path_val = *arg = fs_coerce_path(js, *arg);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "%s() path must be a string or URL", fn_name);

  size_t path_len;
  char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  *out = strndup(path, path_len);
  return *out ? Ant_Value_Undefined : Ant_Error_CreateOutOfMemory(js);
}

static ant_value_t fs_open_sync(ant_t *js, const char *path, int flags, int mode, uv_file *out) {
  uv_fs_t req;
  int fd = uv_fs_open(NULL, &req, path, flags, mode, NULL);
  uv_fs_req_cleanup(&req);

  if (fd < 0) return fs_mk_uv_error(js, fd, "open", path, NULL);
  *out = fd;

  return Ant_Value_Undefined;
}

static int fs_close_sync(uv_file fd) {
  uv_fs_t req;
  int rc = uv_fs_close(NULL, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
  return rc;
}

static int fs_write_all_fd(uv_file fd, const char *data, size_t len) {
  uv_fs_t req;
  size_t written = 0;

  while (written < len) {
    uv_buf_t buf = uv_buf_init((char *)data + written, (unsigned int)(len - written));
    int rc = uv_fs_write(NULL, &req, fd, &buf, 1, -1, NULL);
    uv_fs_req_cleanup(&req);

    if (rc < 0) return rc;
    if (rc == 0) return UV_EIO;
    written += (size_t)rc;
  }

  return 0;
}

static ant_value_t builtin_fs_readFileSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readFileSync() requires a path argument");

  char *path_cstr = NULL;
  char *data = NULL;
  
  size_t file_size = 0;
  uv_file fd = -1;

  bool owns_fd = !fs_fd_arg(args[0], &fd);
  if (owns_fd) {
    ant_value_t err = fs_path_arg_cstr(js, &args[0], "readFileSync", &path_cstr);
    if (is_err(err)) return err;

    err = fs_open_sync(js, path_cstr, O_RDONLY, 0, &fd);
    if (is_err(err)) { free(path_cstr); return err; }
  }

  int rc = fs_read_all_fd(fd, &data, &file_size);
  if (owns_fd) fs_close_sync(fd);

  if (rc < 0) {
    ant_value_t err = rc == UV_ENOMEM
      ? Ant_Error_CreateOutOfMemory(js)
      : fs_mk_uv_error(js, rc, "read", path_cstr, NULL);
    free(path_cstr);
    return err;
  }
  
  free(path_cstr);
  fs_encoding_t enc = (nargs > 1) ? parse_encoding(js, args[1]) : FS_ENC_NONE;
  
  ant_value_t result = (enc != FS_ENC_NONE)
    ? encode_data(js, data, file_size, enc)
    : fs_read_to_uint8array(js, data, file_size);

  free(data);
  return result;
}

static ant_value_t builtin_fs_readFile(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readFile() requires a path argument");
  
  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "readFile() path must be a string or URL");
  
  size_t path_len;
  char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  ant_value_t signal = nargs > 1 && is_object_type(args[1]) ? js_get(js, args[1], "signal") : Ant_Value_Undefined;
  if (abort_signal_is_aborted(signal)) return fs_rejected_promise(js, abort_signal_make_error(js, signal));
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->signal = signal;
  req->op_type = FS_OP_READ;
  req->encoding = (nargs > 1) ? parse_encoding(js, args[1]) : FS_ENC_NONE;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_open(js->loop, &req->uv_req, req->path, O_RDONLY, 0, on_open_for_read);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_stream(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "stream() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "stream() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_READ_BYTES;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_open(js->loop, &req->uv_req, req->path, O_RDONLY, 0, on_open_for_read);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

typedef struct {
  int flags;
  mode_t mode;
} fs_write_options_t;

static ant_value_t fs_parse_write_options(ant_t *js, ant_value_t options, fs_write_options_t *out) {
  if (!is_object_type(options)) return Ant_Value_Undefined;

  ant_value_t flag = js_get(js, options, "flag");
  if (!is_undefined(flag) && !fs_open_flags_of(js, flag, &out->flags))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_ARG_VALUE", "The argument 'flag' is invalid");

  ant_value_t mode = js_get(js, options, "mode");
  if (!is_undefined(mode) && !fs_parse_mode(js, mode, &out->mode))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_ARG_VALUE", "The argument 'mode' must be a 32-bit unsigned integer or an octal string");

  return Ant_Value_Undefined;
}

static ant_value_t fs_write_file_sync_impl(
  ant_native_params_t, const char *fn_name, int default_flags
) {
  if (nargs < 2) return js_mkerr(js, "%s() requires path and data arguments", fn_name);

  fs_write_options_t opts = { default_flags, 0666 };
  ant_value_t opts_result = fs_parse_write_options(js, nargs > 2 ? args[2] : Ant_Value_Undefined, &opts);
  if (is_err(opts_result)) return opts_result;

  uv_file fd = -1;
  char *path_cstr = NULL;
  bool owns_fd = !fs_fd_arg(args[0], &fd);

  ant_value_t err = owns_fd ? fs_path_arg_cstr(js, &args[0], fn_name, &path_cstr) : Ant_Value_Undefined;
  if (is_err(err)) return err;

  fs_write_data_t write_data;
  err = fs_get_write_data_arg(js, args[1], fn_name, &write_data);
  if (!is_err(err) && owns_fd) err = fs_open_sync(js, path_cstr, opts.flags, opts.mode, &fd);

  if (is_err(err)) {
    free(path_cstr);
    return err;
  }

  int rc = fs_write_all_fd(fd, write_data.data, write_data.len);
  int closed = owns_fd ? fs_close_sync(fd) : 0;

  if (rc < 0) err = fs_mk_uv_error(js, rc, "write", path_cstr, NULL);
  else if (closed < 0) err = fs_mk_uv_error(js, closed, "close", path_cstr, NULL);

  free(path_cstr);
  return err;
}

static ant_value_t builtin_fs_writeFileSync(ant_params_t) {
  return fs_write_file_sync_impl(js, args, nargs, "writeFileSync", FS_WRITE_FLAGS);
}

typedef struct {
  bool recursive;
  bool force;
  bool error_on_exist;
  bool dereference;
  bool verbatim_symlinks;
  ant_value_t filter;
} fs_cp_options_t;

static void fs_parse_cp_options(ant_t *js, ant_value_t value, fs_cp_options_t *opts) {
  opts->recursive = false;
  opts->force = true;
  opts->error_on_exist = false;
  opts->dereference = false;
  opts->verbatim_symlinks = false;
  opts->filter = Ant_Value_Undefined;

  if (vtype(value) != kTypeObject) return;

  ant_value_t recursive = js_get(js, value, "recursive");
  ant_value_t force = js_get(js, value, "force");
  ant_value_t error_on_exist = js_get(js, value, "errorOnExist");
  ant_value_t dereference = js_get(js, value, "dereference");
  ant_value_t verbatim_symlinks = js_get(js, value, "verbatimSymlinks");
  ant_value_t filter = js_get(js, value, "filter");

  if (!is_undefined(recursive)) opts->recursive = js_truthy(js, recursive);
  if (!is_undefined(force)) opts->force = js_truthy(js, force);
  if (!is_undefined(error_on_exist)) opts->error_on_exist = js_truthy(js, error_on_exist);
  if (!is_undefined(dereference)) opts->dereference = js_truthy(js, dereference);
  if (!is_undefined(verbatim_symlinks)) {
    opts->verbatim_symlinks = js_truthy(js, verbatim_symlinks);
  }
  if (is_callable(filter)) opts->filter = filter;
}

static char *fs_join_path(const char *base, const char *name) {
  size_t base_len = strlen(base);
  size_t name_len = strlen(name);
  bool need_sep = base_len > 0 && base[base_len - 1] != '/';
  size_t total_len = base_len + (need_sep ? 1 : 0) + name_len;

  char *joined = calloc(total_len + 1, 1);
  if (!joined) return NULL;

  memcpy(joined, base, base_len);
  if (need_sep) joined[base_len++] = '/';
  memcpy(joined + base_len, name, name_len);
  joined[total_len] = '\0';
  return joined;
}

static ant_value_t fs_copy_file_sync_impl(
  ant_t *js,
  const char *src_cstr,
  const char *dest_cstr,
  const fs_cp_options_t *opts,
  const char *op_name
) {
  struct stat src_st;
  if (stat(src_cstr, &src_st) != 0) {
    return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
  }

  struct stat dest_st;
  if (!opts->force && stat(dest_cstr, &dest_st) == 0) {
    if (opts->error_on_exist) return fs_mk_errno_error(js, EEXIST, op_name, src_cstr, dest_cstr);
    return Ant_Value_Undefined;
  }

  FILE *in = fopen(src_cstr, "rb");
  if (!in) return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);

  FILE *out = fopen(dest_cstr, "wb");
  if (!out) {
    ant_value_t err = fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
    fclose(in);
    return err;
  }

  char buf[8192];
  size_t n = 0;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
  if (fwrite(buf, 1, n, out) != n) {
    ant_value_t err = fs_mk_errno_error(js, errno ? errno : EIO, op_name, src_cstr, dest_cstr);
    fclose(in);
    fclose(out);
    return err;
  }}

  fclose(in);
  fclose(out);

#ifndef _WIN32
  if (chmod(dest_cstr, (mode_t)(src_st.st_mode & 0777)) != 0) {
    return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
  }
#endif
  
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_copyFile(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "copyFile() requires src and dest arguments");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "copyFile() src must be a string");
  args[1] = fs_coerce_path(js, args[1]);
  if (is_err(args[1])) return args[1];
  if (vtype(args[1]) != kTypeString) return js_mkerr(js, "copyFile() dest must be a string");

  size_t src_len = 0, dest_len = 0;
  const char *src = js_getstr(js, args[0], &src_len);
  const char *dest = js_getstr(js, args[1], &dest_len);
  if (!src || !dest) return js_mkerr(js, "Failed to get arguments");

  char *src_cstr = strndup(src, src_len);
  char *dest_cstr = strndup(dest, dest_len);
  if (!src_cstr || !dest_cstr) {
    free(src_cstr);
    free(dest_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }

  fs_cp_options_t opts = {
    .recursive = false,
    .force = true,
    .error_on_exist = false,
    .dereference = false,
    .verbatim_symlinks = false,
    .filter = 0,
  };

  ant_value_t promise = js_mkpromise(js);
  ant_value_t result = fs_copy_file_sync_impl(js, src_cstr, dest_cstr, &opts, "copyFile");
  free(src_cstr);
  free(dest_cstr);

  if (is_err(result)) js_reject_promise(js, promise, result);
  else js_resolve_promise(js, promise, Ant_Value_Undefined);

  return promise;
}

static ant_value_t builtin_fs_copyFileSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "copyFileSync() requires src and dest arguments");

  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "copyFileSync() src must be a string");
  
  args[1] = fs_coerce_path(js, args[1]);
  if (is_err(args[1])) return args[1];
  if (vtype(args[1]) != kTypeString) return js_mkerr(js, "copyFileSync() dest must be a string");

  size_t src_len = 0, dest_len = 0;
  const char *src = js_getstr(js, args[0], &src_len);
  const char *dest = js_getstr(js, args[1], &dest_len);
  if (!src || !dest) return js_mkerr(js, "Failed to get arguments");

  char *src_cstr = strndup(src, src_len);
  char *dest_cstr = strndup(dest, dest_len);
  
  if (!src_cstr || !dest_cstr) {
    free(src_cstr);
    free(dest_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }

  int mode = nargs > 2 && vtype(args[2]) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(args[2]) : 0;
  bool exclusive = (mode & 1) != 0;

  fs_cp_options_t opts = {
    .recursive = false,
    .force = !exclusive,
    .error_on_exist = exclusive,
    .dereference = false,
    .verbatim_symlinks = false,
    .filter = 0,
  };

  ant_value_t result = fs_copy_file_sync_impl(js, src_cstr, dest_cstr, &opts, "copyfile");
  free(src_cstr);
  free(dest_cstr);
  
  return result;
}

static ant_value_t fs_copy_symlink_sync_impl(
  ant_t *js,
  const char *src_cstr,
  const char *dest_cstr,
  const fs_cp_options_t *opts,
  const char *op_name
) {
  struct stat dest_st;
  if (lstat(dest_cstr, &dest_st) == 0) {
    if (!opts->force) {
      if (opts->error_on_exist) {
        return fs_mk_errno_error(js, EEXIST, op_name, src_cstr, dest_cstr);
      }
      return Ant_Value_Undefined;
    }
    if (unlink(dest_cstr) != 0) {
      return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
    }
  } else if (errno != ENOENT) {
    return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
  }

  uv_fs_t read_req;
  int rc = uv_fs_readlink(NULL, &read_req, src_cstr, NULL);
  if (rc < 0 || !read_req.ptr) {
    ant_value_t err = fs_mk_uv_error(js, rc, "readlink", src_cstr, dest_cstr);
    uv_fs_req_cleanup(&read_req);
    return err;
  }

  int flags = 0;
#ifdef _WIN32
  struct stat target_st;
  if (stat(src_cstr, &target_st) == 0 && (target_st.st_mode & S_IFMT) == S_IFDIR) {
    flags = UV_FS_SYMLINK_DIR;
  }
  if (!opts->verbatim_symlinks) flags |= UV_FS_SYMLINK_JUNCTION;
#else
  (void)opts->verbatim_symlinks;
#endif

  uv_fs_t write_req;
  rc = uv_fs_symlink(
    NULL, &write_req, (const char *)read_req.ptr, dest_cstr, flags, NULL
  );
  uv_fs_req_cleanup(&read_req);
  if (rc < 0) {
    ant_value_t err = fs_mk_uv_error(js, rc, "symlink", src_cstr, dest_cstr);
    uv_fs_req_cleanup(&write_req);
    return err;
  }
  uv_fs_req_cleanup(&write_req);
  return Ant_Value_Undefined;
}

static ant_value_t fs_copy_path_sync_impl(
  ant_t *js,
  const char *src_cstr,
  const char *dest_cstr,
  const fs_cp_options_t *opts,
  const char *op_name
) {
  if (is_callable(opts->filter)) {
    ant_value_t filter_args[] = {
      js_mkstr(js, src_cstr, strlen(src_cstr)),
      js_mkstr(js, dest_cstr, strlen(dest_cstr))
    };
    ant_value_t included = sv_call_value(
      js, opts->filter, Ant_Value_Undefined, filter_args, 2
    );
    if (is_err(included)) return included;
    if (!js_truthy(js, included)) return Ant_Value_Undefined;
  }

  struct stat src_st;
  int stat_result = opts->dereference
    ? stat(src_cstr, &src_st)
    : lstat(src_cstr, &src_st);
  if (stat_result != 0) {
    return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
  }

  if ((src_st.st_mode & S_IFMT) == S_IFLNK) {
    return fs_copy_symlink_sync_impl(
      js, src_cstr, dest_cstr, opts, op_name
    );
  }

  if ((src_st.st_mode & S_IFMT) == S_IFDIR) {
    if (!opts->recursive) {
      return js_mkerr(js, "%s() recursive option is required to copy directories", op_name);
    }

    struct stat dest_st;
    if (stat(dest_cstr, &dest_st) != 0) {
      if (errno != ENOENT) return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
    #ifdef _WIN32
      if (_mkdir(dest_cstr) != 0) return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
    #else
      if (mkdir(dest_cstr, (mode_t)(src_st.st_mode & 0777)) != 0) {
        return fs_mk_errno_error(js, errno, op_name, src_cstr, dest_cstr);
      }
    #endif
    } else if ((dest_st.st_mode & S_IFMT) != S_IFDIR) {
      return fs_mk_errno_error(js, EEXIST, op_name, src_cstr, dest_cstr);
    }

    uv_fs_t req;
    int rc = uv_fs_scandir(NULL, &req, src_cstr, 0, NULL);
    if (rc < 0) {
      ant_value_t err = fs_mk_uv_error(js, rc, "scandir", src_cstr, dest_cstr);
      uv_fs_req_cleanup(&req);
      return err;
    }

    uv_dirent_t dirent;
    ant_value_t result = Ant_Value_Undefined;
    while (uv_fs_scandir_next(&req, &dirent) != UV_EOF) {
      if (
        strcmp(dirent.name, ".") == 0 ||
        strcmp(dirent.name, "..") == 0
      ) continue;
      
      char *child_src = fs_join_path(src_cstr, dirent.name);
      char *child_dest = fs_join_path(dest_cstr, dirent.name);
      if (!child_src || !child_dest) {
        free(child_src);
        free(child_dest);
        result = Ant_Error_CreateOutOfMemory(js);
        break;
      }
      
      result = fs_copy_path_sync_impl(js, child_src, child_dest, opts, op_name);
      free(child_src);
      free(child_dest);
      if (is_err(result)) break;
    }
    
    uv_fs_req_cleanup(&req);
    return result;
  }

  return fs_copy_file_sync_impl(js, src_cstr, dest_cstr, opts, op_name);
}

static ant_value_t fs_cp_sync_common(
  ant_native_params_t,
  const char *fn_name
) {
  if (nargs < 2) return js_mkerr(js, "%s() requires src and dest arguments", fn_name);
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "%s() src must be a string", fn_name);
  args[1] = fs_coerce_path(js, args[1]);
  if (is_err(args[1])) return args[1];
  if (vtype(args[1]) != kTypeString) return js_mkerr(js, "%s() dest must be a string", fn_name);

  size_t src_len = 0, dest_len = 0;
  const char *src = js_getstr(js, args[0], &src_len);
  const char *dest = js_getstr(js, args[1], &dest_len);
  if (!src || !dest) return js_mkerr(js, "Failed to get arguments");

  fs_cp_options_t opts;
  fs_parse_cp_options(js, nargs >= 3 ? args[2] : Ant_Value_Undefined, &opts);

  char *src_cstr = strndup(src, src_len);
  char *dest_cstr = strndup(dest, dest_len);
  if (!src_cstr || !dest_cstr) {
    free(src_cstr);
    free(dest_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }

  ant_value_t result = fs_copy_path_sync_impl(js, src_cstr, dest_cstr, &opts, fn_name);
  free(src_cstr);
  free(dest_cstr);
  return result;
}

static ant_value_t builtin_fs_cpSync(ant_params_t) {
  return fs_cp_sync_common(js, args, nargs, "cpSync");
}

static ant_value_t builtin_fs_cp(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  ant_value_t result = fs_cp_sync_common(js, args, nargs, "cp");
  if (is_err(result)) js_reject_promise(js, promise, result);
  else js_resolve_promise(js, promise, Ant_Value_Undefined);
  return promise;
}

static ant_value_t builtin_fs_renameSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "renameSync() requires oldPath and newPath arguments");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "renameSync() oldPath must be a string");
  args[1] = fs_coerce_path(js, args[1]);
  if (is_err(args[1])) return args[1];
  if (vtype(args[1]) != kTypeString) return js_mkerr(js, "renameSync() newPath must be a string");
  
  size_t old_len, new_len;
  char *old_path = js_getstr(js, args[0], &old_len);
  char *new_path = js_getstr(js, args[1], &new_len);
  
  if (!old_path || !new_path) return js_mkerr(js, "Failed to get arguments");
  
  char *old_cstr = strndup(old_path, old_len);
  char *new_cstr = strndup(new_path, new_len);
  if (!old_cstr || !new_cstr) {
    free(old_cstr);
    free(new_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  int result = rename(old_cstr, new_cstr);
  
  if (result != 0) {
    ant_value_t err = fs_mk_errno_error(js, errno, "rename", old_cstr, new_cstr);
    free(old_cstr);
    free(new_cstr);
    return err;
  }
  
  free(old_cstr);
  free(new_cstr);
  
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_rename(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "rename() requires oldPath and newPath arguments");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "rename() oldPath must be a string");
  args[1] = fs_coerce_path(js, args[1]);
  if (is_err(args[1])) return args[1];
  if (vtype(args[1]) != kTypeString) return js_mkerr(js, "rename() newPath must be a string");

  size_t old_len = 0, new_len = 0;
  const char *old_path = js_getstr(js, args[0], &old_len);
  const char *new_path = js_getstr(js, args[1], &new_len);
  if (!old_path || !new_path) return js_mkerr(js, "Failed to get arguments");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_RENAME;
  req->promise = js_mkpromise(js);
  req->path = strndup(old_path, old_len);
  req->path2 = strndup(new_path, new_len);
  req->uv_req.data = req;

  if (!req->path || !req->path2) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_rename(js->loop, &req->uv_req, req->path, req->path2, on_rename_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static double fs_time_arg_to_seconds(ant_t *js, ant_value_t v) {
  if (is_date_instance(v)) {
    ant_value_t t = js_get_slot(v, SLOT_DATA);
    return (vtype(t) == kTypeNumber) ? Ant_Value_AsNumberUnchecked(t) / 1000.0 : 0.0;
  }
  return js_to_number(js, v);
}

static ant_value_t builtin_fs_utimesSync(ant_params_t) {
  if (nargs < 3) return js_mkerr(js, "utimesSync() requires path, atime, and mtime");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "utimesSync() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);

  double atime = fs_time_arg_to_seconds(js, args[1]);
  double mtime = fs_time_arg_to_seconds(js, args[2]);

  uv_fs_t req;
  int rc = uv_fs_utime(NULL, &req, path_cstr, atime, mtime, NULL);
  uv_fs_req_cleanup(&req);

  if (rc < 0) {
    ant_value_t err = js_mkerr(js, "utimesSync %s: %s", path_cstr, uv_strerror(rc));
    free(path_cstr);
    return err;
  }

  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_utimes(ant_params_t) {
  return builtin_fs_utimesSync(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t builtin_fs_futimesSync(ant_params_t) {
  if (nargs < 3) return js_mkerr(js, "futimesSync() requires fd, atime, and mtime");
  int fd = (int)js_to_number(js, args[0]);
  double atime = fs_time_arg_to_seconds(js, args[1]);
  double mtime = fs_time_arg_to_seconds(js, args[2]);

  uv_fs_t req;
  int rc = uv_fs_futime(NULL, &req, fd, atime, mtime, NULL);
  uv_fs_req_cleanup(&req);

  if (rc < 0) return js_mkerr(js, "futimesSync: %s", uv_strerror(rc));
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_futimes(ant_params_t) {
  return builtin_fs_futimesSync(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t builtin_fs_truncateSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "truncateSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "truncateSync() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);

  int64_t len = 0;
  if (nargs >= 2 && vtype(args[1]) != kTypeUndefined)
    len = (int64_t)js_to_number(js, args[1]);

  int rc;
#ifdef _WIN32
  uv_fs_t req;
  rc = uv_fs_open(NULL, &req, path_cstr, O_WRONLY, 0, NULL);
  if (rc >= 0) {
    uv_file fd = (uv_file)rc;
    uv_fs_req_cleanup(&req);
    rc = uv_fs_ftruncate(NULL, &req, fd, len, NULL);
    uv_fs_req_cleanup(&req);
    uv_fs_t close_req;
    uv_fs_close(NULL, &close_req, fd, NULL);
    uv_fs_req_cleanup(&close_req);
  } else uv_fs_req_cleanup(&req);
#else
  rc = truncate(path_cstr, (off_t)len);
  if (rc != 0) rc = -errno;
#endif

  if (rc < 0) {
    ant_value_t err = fs_mk_uv_error(js, rc, "truncate", path_cstr, NULL);
    free(path_cstr);
    return err;
  }

  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_ftruncateSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "ftruncateSync() requires an fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "ftruncateSync() fd must be a number");

  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  int64_t len = 0;
  if (nargs >= 2 && vtype(args[1]) != kTypeUndefined)
    len = (int64_t)js_to_number(js, args[1]);

  uv_fs_t req;
  int rc = uv_fs_ftruncate(NULL, &req, fd, len, NULL);
  uv_fs_req_cleanup(&req);

  if (rc < 0) return fs_mk_uv_error(js, rc, "ftruncate", NULL, NULL);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_fsyncSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "fsyncSync() requires an fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "fsyncSync() fd must be a number");

  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  uv_fs_t req;
  int rc = uv_fs_fsync(js->loop, &req, fd, NULL);
  uv_fs_req_cleanup(&req);

  if (rc < 0) return fs_mk_uv_error(js, rc, "fsync", NULL, NULL);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_appendFileSync(ant_params_t) {
  return fs_write_file_sync_impl(js, args, nargs, "appendFileSync", FS_APPEND_FLAGS);
}

static ant_value_t builtin_fs_appendFile(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  ant_value_t result = fs_write_file_sync_impl(js, args, nargs, "appendFile", FS_APPEND_FLAGS);
  if (is_err(result)) js_reject_promise(js, promise, result);
  else js_resolve_promise(js, promise, Ant_Value_Undefined);
  return promise;
}

static ant_value_t builtin_fs_writeFile(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "writeFile() requires path and data arguments");

  fs_write_options_t opts = { FS_WRITE_FLAGS, 0666 };
  ant_value_t opts_result = fs_parse_write_options(js, nargs > 2 ? args[2] : Ant_Value_Undefined, &opts);
  if (is_err(opts_result)) return opts_result;

  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "writeFile() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get arguments");
  
  fs_write_data_t write_data;
  ant_value_t data_result = fs_get_write_data_arg(js, args[1], "writeFile", &write_data);
  if (is_err(data_result)) return data_result;

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_WRITE;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->data = malloc(write_data.len > 0 ? write_data.len : 1);
  if (!req->data) {
    free(req->path);
    free(req);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  if (write_data.len > 0) memcpy(req->data, write_data.data, write_data.len);
  req->data_len = write_data.len;
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_open(js->loop, &req->uv_req, req->path, opts.flags, opts.mode, on_open_for_write);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_unlinkSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "unlinkSync() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "unlinkSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  int result = unlink(path_cstr);
  
  if (result != 0) {
    ant_value_t err = fs_mk_errno_error(js, errno, "unlink", path_cstr, NULL);
    free(path_cstr);
    return err;
  }
  
  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_unlink(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "unlink() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "unlink() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_UNLINK;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_unlink(js->loop, &req->uv_req, req->path, on_unlink_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_mkdirSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "mkdirSync() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "mkdirSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int mode = 0755;
  int recursive = 0;
  
  if (nargs < 2) goto do_mkdir;
  
  switch (vtype(args[1])) {
    case kTypeNumber:
      mode = (int)Ant_Value_AsNumberUnchecked(args[1]);
      break;
    case kTypeObject: {
      ant_value_t opt = args[1];
      recursive = js_get(js, opt, "recursive") == Ant_Value_True;
      ant_value_t mode_val = js_get(js, opt, "mode");
      if (vtype(mode_val) == kTypeNumber) mode = (int)Ant_Value_AsNumberUnchecked(mode_val);
      break;
    }
    default:
      break;
  }
  
do_mkdir:
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
  int result;
  if (recursive) {
    result = mkdirp(path_cstr, (mode_t)mode);
  } else {
#ifdef _WIN32
    (void)mode;
    result = _mkdir(path_cstr);
#else
    result = mkdir(path_cstr, (mode_t)mode);
#endif
  }
  if (result != 0) {
    ant_value_t err = fs_mk_errno_error(js, errno, "mkdir", path_cstr, NULL);
    free(path_cstr);
    return err;
  }
  
  free(path_cstr);
  
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_mkdir(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "mkdir() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "mkdir() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int mode = 0755;
  int recursive = 0;
  if (nargs >= 2) {
    switch (vtype(args[1])) {
      case kTypeNumber:
        mode = (int)Ant_Value_AsNumberUnchecked(args[1]);
        break;
      case kTypeObject: {
        ant_value_t opt = args[1];
        recursive = js_get(js, opt, "recursive") == Ant_Value_True;
        ant_value_t mode_val = js_get(js, opt, "mode");
        if (vtype(mode_val) == kTypeNumber) mode = (int)Ant_Value_AsNumberUnchecked(mode_val);
        break;
      }
      default:
        break;
    }
  }

  if (recursive) {
    ant_value_t promise = js_mkpromise(js);
    char *path_cstr = strndup(path, path_len);
    
    if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
    int result = mkdirp(path_cstr, (mode_t)mode);
    
    free(path_cstr);
    if (result != 0) {
      ant_value_t err = js_mkerr(js, "Failed to create directory: %s", strerror(errno));
      js_reject_promise(js, promise, err);
    } else js_resolve_promise(js, promise, Ant_Value_Undefined);
    
    return promise;
  }

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_MKDIR;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->recursive = recursive;
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_mkdir(js->loop, &req->uv_req, req->path, mode, on_mkdir_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_mkdtempSync(ant_params_t) {
  if (nargs > 0) {
    args[0] = fs_coerce_path(js, args[0]);
    if (is_err(args[0])) return args[0];
  }
  if (nargs < 1 || vtype(args[0]) != kTypeString)
    return js_mkerr(js, "mkdtempSync() requires a prefix string");

  size_t prefix_len;
  const char *prefix = js_getstr(js, args[0], &prefix_len);
  if (!prefix) return js_mkerr(js, "Failed to get prefix string");

  size_t tpl_len = prefix_len + 6;
  char *tpl = malloc(tpl_len + 1);
  if (!tpl) return Ant_Error_CreateOutOfMemory(js);

  memcpy(tpl, prefix, prefix_len);
  memcpy(tpl + prefix_len, "XXXXXX", 6);
  tpl[tpl_len] = '\0';

  char *result = mkdtemp(tpl);
  if (!result) {
    free(tpl);
    return js_mkerr(js, "mkdtempSync failed: %s", strerror(errno));
  }

  ant_value_t ret = fs_path_result(js, result, strlen(result), nargs > 1 && fs_buffer_encoding(js, args[1]));
  free(tpl);
  return ret;
}

static ant_value_t builtin_fs_mkdtemp(ant_params_t) {
  if (nargs > 0) {
    args[0] = fs_coerce_path(js, args[0]);
    if (is_err(args[0])) return args[0];
  }
  if (nargs < 1 || vtype(args[0]) != kTypeString)
    return js_mkerr(js, "mkdtemp() requires a prefix string");

  size_t prefix_len;
  const char *prefix = js_getstr(js, args[0], &prefix_len);
  if (!prefix) return js_mkerr(js, "Failed to get prefix string");

  size_t tpl_len = prefix_len + 6;
  char *tpl = malloc(tpl_len + 1);
  if (!tpl) return Ant_Error_CreateOutOfMemory(js);

  memcpy(tpl, prefix, prefix_len);
  memcpy(tpl + prefix_len, "XXXXXX", 6);
  tpl[tpl_len] = '\0';

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) { free(tpl); return Ant_Error_CreateOutOfMemory(js); }

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_MKDTEMP;
  req->buffer_encoding = nargs > 1 && fs_buffer_encoding(js, args[1]);
  req->promise = js_mkpromise(js);
  req->path = tpl;
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_mkdtemp(js->loop, &req->uv_req, req->path, on_mkdtemp_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static ant_value_t builtin_fs_rmdirSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "rmdirSync() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "rmdirSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
#ifdef _WIN32
  int result = _rmdir(path_cstr);
#else
  int result = rmdir(path_cstr);
#endif
  if (result != 0) {
    ant_value_t err = fs_mk_errno_error(js, errno, "rmdir", path_cstr, NULL);
    free(path_cstr);
    return err;
  }
  
  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_rmdir(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "rmdir() requires a path argument");
  
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "rmdir() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_RMDIR;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_rmdir(js->loop, &req->uv_req, req->path, on_rmdir_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_rmSync(ant_params_t) {
  return fs_rm_impl(js, args, nargs, false);
}

static ant_value_t builtin_fs_rm(ant_params_t) {
  return fs_rm_impl(js, args, nargs, true);
}

static ant_value_t stat_mode_is(ant_t *js, ant_value_t call_this, mode_t type) {
  ant_value_t mode_val = js_get_slot(call_this, SLOT_DATA);
  if (vtype(mode_val) != kTypeNumber) return Ant_Value_False;
  return Ant_Value_FromBool(((mode_t)Ant_Value_AsNumberUnchecked(mode_val) & S_IFMT) == type);
}

static ant_value_t dirent_type_is(ant_t *js, ant_value_t call_this, uv_dirent_type_t type) {
  ant_value_t type_val = js_get_slot(call_this, SLOT_DATA);
  return Ant_Value_FromBool(vtype(type_val) == kTypeNumber && (int)Ant_Value_AsNumberUnchecked(type_val) == (int)type);
}

#define FS_FILE_TYPE(name, mode, dirent) \
  static ant_value_t stat_##name(ant_params_t) { return stat_mode_is(js, call_this, mode); } \
  static ant_value_t dirent_##name(ant_params_t) { return dirent_type_is(js, call_this, dirent); }
#include "fs/file_types.h"

static const ant_cfunc_meta_t stat_methods[] = {
  #define FS_FILE_TYPE(name, mode, dirent) { stat_##name, #name, 0, 0 },
  #include "fs/file_types.h"
};

static const ant_cfunc_meta_t dirent_methods[] = {
  #define FS_FILE_TYPE(name, mode, dirent) { dirent_##name, #name, 0, 0 },
  #include "fs/file_types.h"
};

static ant_value_t stats_ctor(ant_params_t) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  js_set_proto_init(obj, js_instance_proto_from_new_target(js, js->builtins.stats_proto, call_new_target));
  return obj;
}

static ant_value_t dirent_ctor(ant_params_t) {
  if (!is_object_type(call_new_target))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Class constructor Dirent cannot be invoked without 'new'");
  
  ant_value_t obj = Ant_Object_CreateBare(js);
  js_set_proto_init(obj, js_instance_proto_from_new_target(js, js->builtins.dirent_proto, call_new_target));
  js_set(js, obj, "name", nargs > 0 ? args[0] : Ant_Value_Undefined);
  js_set(js, obj, "parentPath", nargs > 2 ? args[2] : Ant_Value_Undefined);
  if (nargs > 1 && vtype(args[1]) == kTypeNumber) js_set_slot(obj, SLOT_DATA, args[1]);
  return obj;
}

static const char *errno_to_code(int err_num) {
switch (err_num) {
  case ENOENT: return "ENOENT";
  case EACCES: return "EACCES";
  case ENOTDIR: return "ENOTDIR";
  case ELOOP: return "ELOOP";
  case ENAMETOOLONG: return "ENAMETOOLONG";
  case EOVERFLOW: return "EOVERFLOW";
  case EROFS: return "EROFS";
  case ETXTBSY: return "ETXTBSY";
  case EEXIST: return "EEXIST";
  case ENOTEMPTY: return "ENOTEMPTY";
  case EISDIR: return "EISDIR";
  case EBUSY: return "EBUSY";
  case EINVAL: return "EINVAL";
  case EPERM: return "EPERM";
  case EIO: return "EIO";
  default: return "UNKNOWN";
}}

static ant_value_t fs_mk_syscall_error(
  ant_t *js, const char *code, double err_num,
  const char *message, const char *syscall,
  const char *path, const char *dest
) {
  ant_value_t props = Ant_Object_CreateBare(js);

  if (!code) code = "UNKNOWN";
  if (!message) message = "Unknown error";

  js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, props, "errno", Ant_Value_FromNumber(err_num));
  
  if (syscall) js_set(js, props, "syscall", js_mkstr(js, syscall, strlen(syscall)));
  if (path) js_set(js, props, "path", js_mkstr_wtf8_lossy(js, path, strlen(path)));
  if (dest) js_set(js, props, "dest", js_mkstr_wtf8_lossy(js, dest, strlen(dest)));
  if (!syscall) return js_mkerr_props(js, JS_ERR_GENERIC, props, "%s: %s", code, message);
  
  if (path && dest) return js_mkerr_props(
    js, JS_ERR_GENERIC,
    props, "%s: %s, %s '%s' -> '%s'",
    code, message, syscall, path, dest
  );
  
  if (path) return js_mkerr_props(
    js, JS_ERR_GENERIC,
    props, "%s: %s, %s '%s'",
    code, message, syscall, path
  );
  
  return js_mkerr_props(
    js, JS_ERR_GENERIC, 
    props, "%s: %s, %s",
    code, message, syscall
  );
}

static ant_value_t fs_mk_errno_error(
  ant_t *js, int err_num,
  const char *syscall, const char *path, const char *dest
) {
  int uv_code = uv_translate_sys_error(err_num);
  if (uv_code == 0) uv_code = -err_num;
  
  return fs_mk_syscall_error(
    js, errno_to_code(err_num),
    (double)uv_code,
    uv_strerror(uv_code),
    syscall, path, dest
  );
}

static ant_value_t fs_mk_uv_error(
  ant_t *js, int uv_code,
  const char *syscall, const char *path, const char *dest
) {
  return fs_mk_syscall_error(
    js, uv_err_name(uv_code),
    (double)uv_code,
    uv_strerror(uv_code),
    syscall, path, dest
  );
}

static ant_value_t builtin_fs_statSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "statSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "statSync() path must be a string");
  
  ant_value_t throw_option = nargs > 1 && is_object_type(args[1])
    ? js_get(js, args[1], "throwIfNoEntry") : Ant_Value_Undefined;
  if (is_err(throw_option)) return throw_option;
  bool no_throw = throw_option == Ant_Value_False;

  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
  struct stat st;
  int result = stat(path_cstr, &st);
  
  if (result != 0) {
    if (no_throw && (errno == ENOENT || errno == ENOTDIR)) {
      free(path_cstr);
      return Ant_Value_Undefined;
    }
    ant_value_t err = fs_mk_errno_error(js, errno, "stat", path_cstr, NULL);
    free(path_cstr); return err;
  }
  
  free(path_cstr);
  return fs_stats_object_from_posix(js, &st, fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined));
}

static ant_value_t builtin_fs_stat(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "stat() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "stat() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_STAT;
  req->bigint = fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_stat(js->loop, &req->uv_req, req->path, on_stat_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_lstatSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "lstatSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "lstatSync() path must be a string");
  
  ant_value_t throw_option = nargs > 1 && is_object_type(args[1])
    ? js_get(js, args[1], "throwIfNoEntry") : Ant_Value_Undefined;
  if (is_err(throw_option)) return throw_option;
  bool no_throw = throw_option == Ant_Value_False;

  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
  uv_fs_t req;
  int result = uv_fs_lstat(NULL, &req, path_cstr, NULL);

  if (result < 0) {
    if (no_throw && (result == UV_ENOENT || result == UV_ENOTDIR)) {
      uv_fs_req_cleanup(&req);
      free(path_cstr);
      return Ant_Value_Undefined;
    }
    ant_value_t err = fs_mk_uv_error(js, result, "lstat", path_cstr, NULL);
    uv_fs_req_cleanup(&req);
    free(path_cstr);
    return err;
  }

  ant_value_t stat_obj = fs_stats_object_from_uv(js, &req.statbuf, fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined));
  uv_fs_req_cleanup(&req);
  free(path_cstr);
  
  return stat_obj;
}

static ant_value_t builtin_fs_lstat(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "lstat() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "lstat() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_STAT;
  req->bigint = fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_lstat(js->loop, &req->uv_req, req->path, on_stat_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_fstatSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "fstatSync() requires an fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "fstatSync() fd must be a number");

  uv_file fd = (uv_file)(int)Ant_Value_AsNumberUnchecked(args[0]);
  uv_fs_t req;
  int result = uv_fs_fstat(NULL, &req, fd, NULL);

  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "fstat", NULL, NULL);
    uv_fs_req_cleanup(&req);
    return err;
  }

  ant_value_t stat_obj = fs_stats_object_from_uv(js, &req.statbuf, fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined));
  uv_fs_req_cleanup(&req);
  return stat_obj;
}

static ant_value_t builtin_fs_fstat(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "fstat() requires an fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "fstat() fd must be a number");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_STAT;
  req->bigint = fs_stat_bigint_option(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  req->promise = js_mkpromise(js);
  req->fd = (uv_file)(int)Ant_Value_AsNumberUnchecked(args[0]);
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_fstat(js->loop, &req->uv_req, req->fd, on_stat_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static ant_value_t builtin_fs_existsSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "existsSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "existsSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
  struct stat st;
  int result = stat(path_cstr, &st);
  free(path_cstr);
  
  return Ant_Value_FromBool(result == 0);
}

static ant_value_t builtin_fs_exists(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "exists() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "exists() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_EXISTS;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_stat(js->loop, &req->uv_req, req->path, on_exists_complete);
  
  if (result < 0) {
    req->completed = 1;
    js_resolve_promise(js, req->promise, Ant_Value_False);
    Ant_List_Remove(req);
    free_fs_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_accessSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "accessSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "accessSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int mode = F_OK;
  if (nargs >= 2 && vtype(args[1]) == kTypeNumber) {
    mode = (int)Ant_Value_AsNumberUnchecked(args[1]);
  }
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  int result = access(path_cstr, mode);
  
  if (result != 0) {
    ant_value_t err = fs_mk_errno_error(js, errno, "access", path_cstr, NULL);
    free(path_cstr); return err;
  }
  
  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_chmodSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "chmodSync() requires a path argument");
  if (nargs < 2) return js_mkerr(js, "chmodSync() requires a mode argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "chmodSync() path must be a string or URL");

  mode_t mode = 0;
  if (!fs_parse_mode(js, args[1], &mode)) {
    return js_mkerr(js, "chmodSync() mode must be a number or octal string");
  }

  size_t path_len = 0;
  char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);

  uv_fs_t req;
  int result = uv_fs_chmod(js->loop, &req, path_cstr, mode, NULL);

  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "chmod", path_cstr, NULL);
    uv_fs_req_cleanup(&req);
    free(path_cstr);
    return err;
  }

  uv_fs_req_cleanup(&req);
  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_chmod(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "chmod() requires a path argument");
  if (nargs < 2) return js_mkerr(js, "chmod() requires a mode argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "chmod() path must be a string or URL");

  mode_t mode = 0;
  if (!fs_parse_mode(js, args[1], &mode)) {
    return js_mkerr(js, "chmod() mode must be a number or octal string");
  }

  size_t path_len = 0;
  char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_CHMOD;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;

  if (!req->path) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_chmod(js->loop, &req->uv_req, req->path, mode, on_chmod_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static ant_value_t builtin_fs_access(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "access() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "access() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int mode = F_OK;
  if (nargs >= 2 && vtype(args[1]) == kTypeNumber) {
    mode = (int)Ant_Value_AsNumberUnchecked(args[1]);
  }
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_ACCESS;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_access(js->loop, &req->uv_req, req->path, mode, on_access_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_realpathSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "realpathSync() requires a path argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "realpathSync() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  char *resolved = realpath(path, NULL);
  if (!resolved) return js_mkerr(js, "realpathSync failed for '%s'", path);

  ant_value_t result = fs_path_result(js, resolved, strlen(resolved), nargs > 1 && fs_buffer_encoding(js, args[1]));
  free(resolved);
  return result;
}

static ant_value_t builtin_fs_realpath(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "realpath() requires a path argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "realpath() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_REALPATH;
  req->buffer_encoding = nargs > 1 && fs_buffer_encoding(js, args[1]);
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;

  if (!req->path) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_realpath(js->loop, &req->uv_req, req->path, on_realpath_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static ant_value_t builtin_fs_readlinkSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readlinkSync() requires a path argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "readlinkSync() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);

  uv_fs_t req;
  int result = uv_fs_readlink(NULL, &req, path_cstr, NULL);

  if (result < 0 || !req.ptr) {
    ant_value_t err = fs_mk_uv_error(js, result, "readlink", path_cstr, NULL);
    uv_fs_req_cleanup(&req);
    free(path_cstr);
    return err;
  }

  ant_value_t link = fs_path_result(js, (const char *)req.ptr, strlen((const char *)req.ptr), nargs > 1 && fs_buffer_encoding(js, args[1]));
  uv_fs_req_cleanup(&req);
  free(path_cstr);
  return link;
}

static ant_value_t fs_parse_symlink_type(
  ant_t *js,
  ant_value_t type_val,
  const char *fn_name,
  int *flags
) {
  *flags = 0;
  if (vtype(type_val) == kTypeUndefined || vtype(type_val) == kTypeNull) return Ant_Value_Undefined;

  if (vtype(type_val) == kTypeString) {
    size_t type_len = 0;
    const char *type = js_getstr(js, type_val, &type_len);

    if (type && type_len == 4 && memcmp(type, "file", 4) == 0) return Ant_Value_Undefined;
    if (type && type_len == 3 && memcmp(type, "dir", 3) == 0) {
    #ifdef _WIN32
      *flags = UV_FS_SYMLINK_DIR;
    #endif
      return Ant_Value_Undefined;
    }
    if (type && type_len == 8 && memcmp(type, "junction", 8) == 0) {
  #ifdef _WIN32
      *flags = UV_FS_SYMLINK_JUNCTION;
    #endif
      return Ant_Value_Undefined;
    }
  }

  return js_mkerr_typed(
    js,JS_ERR_TYPE,
    "%s() type must be 'dir', 'file', 'junction', null, or undefined",
    fn_name
  );
}

static ant_value_t builtin_fs_symlinkSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "symlinkSync() requires target and path arguments");

  ant_value_t target_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(target_val)) return target_val;
  ant_value_t path_val = args[1] = fs_coerce_path(js, args[1]);
  if (is_err(path_val)) return path_val;
  if (vtype(target_val) != kTypeString || vtype(path_val) != kTypeString) {
    return js_mkerr(js, "symlinkSync() target and path must be strings");
  }

  size_t target_len = 0;
  size_t path_len = 0;
  const char *target = js_getstr(js, target_val, &target_len);
  const char *path = js_getstr(js, path_val, &path_len);
  if (!target || !path) return js_mkerr(js, "Failed to get symlink path strings");

  char *target_cstr = strndup(target, target_len);
  char *path_cstr = strndup(path, path_len);
  if (!target_cstr || !path_cstr) {
    free(target_cstr);
    free(path_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }

  int flags = 0;
#ifdef _WIN32
  if (nargs > 2 && vtype(args[2]) == kTypeString) {
    size_t type_len = 0;
    const char *type = js_getstr(js, args[2], &type_len);
    if (type && type_len == 3 && memcmp(type, "dir", 3) == 0) {
      flags = UV_FS_SYMLINK_DIR;
    } else if (type && type_len == 8 && memcmp(type, "junction", 8) == 0) {
      flags = UV_FS_SYMLINK_JUNCTION;
    }
  }
#endif

  uv_fs_t req;
  int result = uv_fs_symlink(NULL, &req, target_cstr, path_cstr, flags, NULL);
  uv_fs_req_cleanup(&req);
  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "symlink", target_cstr, path_cstr);
    free(target_cstr);
    free(path_cstr);
    return err;
  }

  free(target_cstr);
  free(path_cstr);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_symlink(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "symlink() requires target and path arguments");

  ant_value_t target_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(target_val)) return target_val;
  ant_value_t path_val = args[1] = fs_coerce_path(js, args[1]);
  if (is_err(path_val)) return path_val;
  if (vtype(target_val) != kTypeString || vtype(path_val) != kTypeString) {
    return js_mkerr(js, "symlink() target and path must be strings");
  }

  int flags = 0;
  ant_value_t type_result = fs_parse_symlink_type(
    js, nargs > 2 ? args[2] : Ant_Value_Undefined,
    "symlink", &flags
  );
  
  if (is_err(type_result)) return type_result;

  size_t target_len = 0;
  size_t path_len = 0;
  
  const char *target = js_getstr(js, target_val, &target_len);
  const char *path = js_getstr(js, path_val, &path_len);
  if (!target || !path) return js_mkerr(js, "Failed to get symlink path strings");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_SYMLINK;
  req->promise = js_mkpromise(js);
  
  ant_value_t promise = req->promise;
  req->path = strndup(target, target_len);
  req->path2 = strndup(path, path_len);
  req->uv_req.data = req;

  if (!req->path || !req->path2) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_symlink(
    js->loop, &req->uv_req,
    req->path, req->path2,
    flags, on_symlink_complete
  );

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return promise;
}

static ant_value_t builtin_fs_linkSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "linkSync() requires existingPath and newPath arguments");

  ant_value_t existing_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(existing_val)) return existing_val;
  
  ant_value_t new_val = args[1] = fs_coerce_path(js, args[1]);
  if (is_err(new_val)) return new_val;
  
  if (vtype(existing_val) != kTypeString || vtype(new_val) != kTypeString) {
    return js_mkerr(js, "linkSync() existingPath and newPath must be strings");
  }

  size_t existing_len = 0;
  size_t new_len = 0;
  
  const char *existing = js_getstr(js, existing_val, &existing_len);
  const char *new_path = js_getstr(js, new_val, &new_len);
  if (!existing || !new_path) return js_mkerr(js, "Failed to get link path strings");

  char *existing_cstr = strndup(existing, existing_len);
  char *new_cstr = strndup(new_path, new_len);
  if (!existing_cstr || !new_cstr) {
    free(existing_cstr);
    free(new_cstr);
    return Ant_Error_CreateOutOfMemory(js);
  }

  uv_fs_t req;
  int result = uv_fs_link(NULL, &req, existing_cstr, new_cstr, NULL);
  uv_fs_req_cleanup(&req);
  
  ant_value_t out = result < 0
    ? fs_mk_uv_error(js, result, "link", existing_cstr, new_cstr)
    : Ant_Value_Undefined;

  free(existing_cstr);
  free(new_cstr);
  return out;
}

static ant_value_t builtin_fs_link(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "link() requires existingPath and newPath arguments");

  ant_value_t existing_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(existing_val)) return existing_val;
  
  ant_value_t new_val = args[1] = fs_coerce_path(js, args[1]);
  if (is_err(new_val)) return new_val;
  
  if (vtype(existing_val) != kTypeString || vtype(new_val) != kTypeString) {
    return js_mkerr(js, "link() existingPath and newPath must be strings");
  }

  size_t existing_len = 0;
  size_t new_len = 0;
  
  const char *existing = js_getstr(js, existing_val, &existing_len);
  const char *new_path = js_getstr(js, new_val, &new_len);
  if (!existing || !new_path) return js_mkerr(js, "Failed to get link path strings");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_LINK;
  req->promise = js_mkpromise(js);
  
  ant_value_t promise = req->promise;
  req->path = strndup(existing, existing_len);
  req->path2 = strndup(new_path, new_len);
  req->uv_req.data = req;

  if (!req->path || !req->path2) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_link(js->loop, &req->uv_req, req->path, req->path2, on_link_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return promise;
}

static ant_value_t builtin_fs_readlink(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readlink() requires a path argument");

  ant_value_t path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr(js, "readlink() path must be a string");

  size_t path_len = 0;
  const char *path = js_getstr(js, path_val, &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_REALPATH;
  req->buffer_encoding = nargs > 1 && fs_buffer_encoding(js, args[1]);
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;

  if (!req->path) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_readlink(js->loop, &req->uv_req, req->path, on_realpath_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

#ifdef _WIN32
#define FS_REL_SEP '\\'
#else
#define FS_REL_SEP '/'
#endif

typedef struct {
  char *name;
  uv_dirent_type_t type;
} fs_walk_entry_t;

typedef struct {
  char *rel;
  size_t first;
  size_t count;
  size_t parent;
  uint64_t dev, ino;
  bool has_id;
} fs_walk_dir_t;

typedef struct {
  char *root;
  fs_walk_dir_t *dirs;
  fs_walk_entry_t *entries;
  size_t dir_len, dir_cap;
  size_t entry_len, entry_cap;
  size_t error_dir;
  int error;
} fs_walk_t;

static void fs_walk_free(fs_walk_t *w) {
  for (size_t i = 0; i < w->dir_len; i++) free(w->dirs[i].rel);
  for (size_t i = 0; i < w->entry_len; i++) free(w->entries[i].name);
  free(w->dirs);
  free(w->entries);
  free(w->root);
  memset(w, 0, sizeof(*w));
}

static bool fs_walk_push_dir(fs_walk_t *w, char *rel, size_t parent, const uv_stat_t *id) {
  if (w->dir_len == w->dir_cap) {
    size_t cap = w->dir_cap ? w->dir_cap * 2 : 16;
    fs_walk_dir_t *grown = realloc(w->dirs, cap * sizeof(*grown));
    if (!grown) return false;
    w->dirs = grown;
    w->dir_cap = cap;
  }
  w->dirs[w->dir_len++] = (fs_walk_dir_t){
    .rel = rel, .parent = parent,
    .dev = id ? id->st_dev : 0, .ino = id ? id->st_ino : 0, .has_id = id != NULL,
  };
  return true;
}

static bool fs_walk_push_entry(fs_walk_t *w, const char *name, uv_dirent_type_t type) {
  if (w->entry_len == w->entry_cap) {
    size_t cap = w->entry_cap ? w->entry_cap * 2 : 64;
    fs_walk_entry_t *grown = realloc(w->entries, cap * sizeof(*grown));
    if (!grown) return false;
    w->entries = grown;
    w->entry_cap = cap;
  }
  char *copy = strdup(name);
  if (!copy) return false;
  w->entries[w->entry_len++] = (fs_walk_entry_t){ .name = copy, .type = type };
  return true;
}

static char *fs_walk_rel(const char *prefix, const char *name) {
  if (!prefix) return strdup(name);
  size_t prefix_len = strlen(prefix), name_len = strlen(name);
  char *rel = malloc(prefix_len + name_len + 2);
  if (!rel) return NULL;
  memcpy(rel, prefix, prefix_len);
  rel[prefix_len] = FS_REL_SEP;
  memcpy(rel + prefix_len + 1, name, name_len + 1);
  return rel;
}

static bool fs_walk_is_dir(const char *dir, const uv_dirent_t *dirent, uv_stat_t *id, bool *has_id) {
  *has_id = false;
  if (dirent->type == UV_DIRENT_DIR) return true;
  if (dirent->type != UV_DIRENT_LINK && dirent->type != UV_DIRENT_UNKNOWN) return false;

  char *child = fs_join_path(dir, dirent->name);
  if (!child) return false;

  uv_fs_t req;
  bool is_dir = uv_fs_stat(NULL, &req, child, NULL) == 0 && (req.statbuf.st_mode & S_IFMT) == S_IFDIR;
  if (is_dir) {
    *id = req.statbuf;
    *has_id = true;
  }
  uv_fs_req_cleanup(&req);
  free(child);

  return is_dir;
}

static bool fs_walk_dir_id(fs_walk_t *w, size_t index) {
  fs_walk_dir_t *d = &w->dirs[index];
  if (d->has_id) return true;

  char *path = d->rel ? fs_join_path(w->root, d->rel) : strdup(w->root);
  if (!path) return false;

  uv_fs_t req;
  if (uv_fs_stat(NULL, &req, path, NULL) == 0) {
    d->dev = req.statbuf.st_dev;
    d->ino = req.statbuf.st_ino;
    d->has_id = true;
  }
  uv_fs_req_cleanup(&req);
  free(path);

  return d->has_id;
}

static bool fs_walk_is_ancestor(fs_walk_t *w, size_t index, const uv_stat_t *id) {
  for (size_t i = index; i != SIZE_MAX; i = w->dirs[i].parent) {
    if (!fs_walk_dir_id(w, i)) continue;
    if (w->dirs[i].dev == id->st_dev && w->dirs[i].ino == id->st_ino) return true;
  }
  return false;
}

static void fs_walk_run(fs_walk_t *w, char *root) {
  w->root = root;
  if (!fs_walk_push_dir(w, NULL, SIZE_MAX, NULL)) {
    w->error = UV_ENOMEM;
    return;
  }

  for (size_t i = 0; i < w->dir_len && !w->error; i++) {
    char *dir = w->dirs[i].rel ? fs_join_path(w->root, w->dirs[i].rel) : strdup(w->root);
    if (!dir) {
      w->error = UV_ENOMEM;
      break;
    }

    uv_fs_t req;
    int rc = uv_fs_scandir(NULL, &req, dir, 0, NULL);
    if (rc < 0) {
      uv_fs_req_cleanup(&req);
      free(dir);
      w->error = rc;
      w->error_dir = i;
      break;
    }

    w->dirs[i].first = w->entry_len;
    uv_dirent_t dirent;

    while (!w->error && uv_fs_scandir_next(&req, &dirent) != UV_EOF) {
      if (!fs_walk_push_entry(w, dirent.name, dirent.type)) {
        w->error = UV_ENOMEM;
        break;
      }
      w->dirs[i].count++;

      uv_stat_t id;
      bool has_id;
      if (!fs_walk_is_dir(dir, &dirent, &id, &has_id)) continue;
      if (has_id && fs_walk_is_ancestor(w, i, &id)) continue;

      char *rel = fs_walk_rel(w->dirs[i].rel, dirent.name);
      if (!rel || !fs_walk_push_dir(w, rel, i, has_id ? &id : NULL)) {
        free(rel);
        w->error = UV_ENOMEM;
      }
    }

    uv_fs_req_cleanup(&req);
    free(dir);
  }
}

static ant_value_t fs_walk_dir_path(ant_t *js, const fs_walk_t *w, size_t index) {
  const char *rel = w->dirs[index].rel;
  if (!rel) return js_mkstr(js, w->root, strlen(w->root));
  return fs_path_join(js, w->root, rel);
}

static ant_value_t fs_walk_result(
  ant_t *js, const fs_walk_t *w, ant_value_t root_value,
  bool with_file_types, bool as_buffer
) {
  if (w->error == UV_ENOMEM) return Ant_Error_CreateOutOfMemory(js);
  if (w->error) {
    ant_value_t dir_path = fs_walk_dir_path(js, w, w->error_dir);
    if (is_err(dir_path)) return dir_path;
    const char *path = js_getstr(js, dir_path, NULL);
    return fs_mk_uv_error(js, w->error, "scandir", path ? path : w->root, NULL);
  }

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t arr = Ant_Array_Create(js);
  GC_ROOT_PIN(js, arr);
  ant_value_t result = arr;

  for (size_t d = 0; d < w->dir_len && !is_err(result); d++) {
    const fs_walk_dir_t *dir = &w->dirs[d];
    ant_value_t parent = Ant_Value_Undefined;

    if (with_file_types) {
      parent = dir->rel ? fs_walk_dir_path(js, w, d) : root_value;
      if (is_err(parent)) {
        result = parent;
        break;
      }
    }
    GC_ROOT_PIN(js, parent);

    for (size_t i = dir->first; i < dir->first + dir->count; i++) {
      const fs_walk_entry_t *entry = &w->entries[i];
      ant_value_t value;

      if (with_file_types) value = create_dirent_object(
        js, entry->name, strlen(entry->name), entry->type, as_buffer, parent
      ); else {
        char *rel = fs_walk_rel(dir->rel, entry->name);
        value = rel ? fs_path_result(js, rel, strlen(rel), as_buffer) : Ant_Error_CreateOutOfMemory(js);
        free(rel);
      }

      if (is_err(value)) {
        result = value;
        break;
      }
      js_arr_push(js, arr, value);
    }
  }

  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

typedef struct {
  uv_work_t work;
  fs_request_t *req;
  fs_walk_t walk;
} fs_walk_job_t;

static void fs_walk_work(uv_work_t *work) {
  fs_walk_job_t *job = (fs_walk_job_t *)work->data;
  fs_walk_run(&job->walk, job->req->path2);
  job->req->path2 = NULL;
}

static void fs_walk_after_work(uv_work_t *work, int status) {
  GC_UV_CALLBACK();
  fs_walk_job_t *job = (fs_walk_job_t *)work->data;
  fs_request_t *req = job->req;
  ant_t *js = fs_req_isolate(req);

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t root_value = is_object_type(req->owner)
    ? req->owner
    : js_mkstr(js, req->path, strlen(req->path));
  GC_ROOT_PIN(js, root_value);

  ant_value_t result = status < 0
    ? fs_mk_uv_error(js, status, "scandir", req->path, NULL)
    : fs_walk_result(js, &job->walk, root_value, req->with_file_types, req->buffer_encoding);
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(result)) js_reject_promise(js, req->promise, js_take_thrown(js, result));
  else js_resolve_promise(js, req->promise, result);

  fs_walk_free(&job->walk);
  free(job);
  req->completed = 1;
  Ant_List_Remove(req);
  free_fs_request(req);
}

static bool fs_readdir_recursive_option(ant_t *js, ant_value_t options) {
  return is_object_type(options) && js_truthy(js, js_get(js, options, "recursive"));
}

static ant_value_t builtin_fs_readdirSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readdirSync() requires a path argument");
  ant_value_t original_path = args[0];
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "readdirSync() path must be a string");
  
  bool as_buffer = nargs > 1 && fs_buffer_encoding(js, args[1]);
  bool with_file_types = false;
  if (nargs >= 2 && vtype(args[1]) == kTypeObject) {
    ant_value_t wft = js_get(js, args[1], "withFileTypes");
    with_file_types = js_truthy(js, wft);
  }

  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);

  if (nargs > 1 && fs_readdir_recursive_option(js, args[1])) {
    fs_walk_t walk = {0};
    fs_walk_run(&walk, path_cstr);
    
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t root_value = fs_parent_path_value(original_path, args[0]);
    GC_ROOT_PIN(js, root_value);
    
    ant_value_t walked = fs_walk_result(js, &walk, root_value, with_file_types, as_buffer);
    GC_ROOT_RESTORE(js, root_mark);
    
    fs_walk_free(&walk);
    return walked;
  }
  
  uv_fs_t req;
  int result = uv_fs_scandir(NULL, &req, path_cstr, 0, NULL);
  
  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "scandir", path_cstr, NULL);
    uv_fs_req_cleanup(&req);
    free(path_cstr);
    return err;
  }
  
  free(path_cstr);
  
  GC_ROOT_SAVE(root_mark, js);
  ant_value_t parent = fs_parent_path_value(original_path, args[0]);
  GC_ROOT_PIN(js, parent);
  
  ant_value_t arr = Ant_Array_Create(js);
  GC_ROOT_PIN(js, arr);
  uv_dirent_t dirent;
  
  while (uv_fs_scandir_next(&req, &dirent) != UV_EOF) {
    ant_value_t entry = with_file_types
      ? create_dirent_object(js, dirent.name, strlen(dirent.name), dirent.type, as_buffer, parent)
      : fs_path_result(js, dirent.name, strlen(dirent.name), as_buffer);
    if (is_err(entry)) {
      uv_fs_req_cleanup(&req);
      GC_ROOT_RESTORE(js, root_mark);
      return entry;
    }
    js_arr_push(js, arr, entry);
  }
  
  uv_fs_req_cleanup(&req);
  GC_ROOT_RESTORE(js, root_mark);
  return arr;
}

static ant_value_t builtin_fs_readdir(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "readdir() requires a path argument");
  ant_value_t original_path = args[0];
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "readdir() path must be a string");
  
  bool with_file_types = false;
  if (nargs >= 2 && vtype(args[1]) == kTypeObject) {
    ant_value_t wft = js_get(js, args[1], "withFileTypes");
    with_file_types = js_truthy(js, wft);
  }

  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_READDIR;
  req->buffer_encoding = nargs > 1 && fs_buffer_encoding(js, args[1]);
  req->with_file_types = with_file_types;
  req->owner = buffer_get_typedarray_data(original_path) ? original_path : Ant_Value_Undefined;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;

  if (!req->path) {
    free_fs_request(req);
    return Ant_Error_CreateOutOfMemory(js);
  }

  if (nargs > 1 && fs_readdir_recursive_option(js, args[1])) {
    fs_walk_job_t *job = calloc(1, sizeof(fs_walk_job_t));
    req->path2 = strdup(req->path);
    if (!job || !req->path2) {
      free(job);
      free_fs_request(req);
      return Ant_Error_CreateOutOfMemory(js);
    }
    
    job->req = req;
    job->work.data = job;
    ant_value_t promise = req->promise;
    Ant_List_Insert(&js->fs_requests, req);
    
    int rc = uv_queue_work(js->loop, &job->work, fs_walk_work, fs_walk_after_work);
    if (rc < 0) {
      free(job);
      fs_request_fail(req, rc);
      req->completed = 1;
      complete_request(req);
    }
    return promise;
  }
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_scandir(js->loop, &req->uv_req, req->path, 0, on_readdir_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static void on_fsync_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    ant_value_t err = fs_mk_uv_error(fs_req_isolate(req), (int)uv_req->result, "fsync", NULL, NULL);
    ant_value_t cb_args[1] = { err };
    fs_call_callback(fs_req_isolate(req), req->callback_fn, cb_args, 1);
  } else {
    ant_value_t cb_args[1] = { Ant_Value_Null };
    fs_call_callback(fs_req_isolate(req), req->callback_fn, cb_args, 1);
  }

  Ant_List_Remove(req);
  free_fs_request(req);
}

static ant_value_t builtin_fs_fsync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "fsync() requires an fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "fsync() fd must be a number");
  if (nargs < 2 || !is_callable(args[1]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"cb\" argument must be a function");

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_FSYNC;
  req->promise = Ant_Value_Undefined;
  req->target_buffer = Ant_Value_Undefined;
  req->callback_fn = args[1];
  req->fd = (uv_file)(int)Ant_Value_AsNumberUnchecked(args[0]);
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_fsync(js->loop, &req->uv_req, req->fd, on_fsync_complete);

  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "fsync", NULL, NULL);
    err = js_take_thrown(js, err);
    ant_value_t cb_args[1] = { err };
    sv_call_value(js, req->callback_fn, Ant_Value_Undefined, cb_args, 1);
    Ant_List_Remove(req);
    free_fs_request(req);
  }

  return Ant_Value_Undefined;
}

static void on_write_fd_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_FromNumber((double)uv_req->result));
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_read_fd_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    if (is_callable(req->callback_fn)) {
      ant_value_t err = fs_mk_uv_error(fs_req_isolate(req), (int)uv_req->result, "read", NULL, NULL);
      ant_value_t cb_args[1] = { err };
      fs_call_callback(fs_req_isolate(req), req->callback_fn, cb_args, 1);
      Ant_List_Remove(req);
      free_fs_request(req);
      return;
    }
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }

  ssize_t bytes_read = uv_req->result;

  if (req->data && bytes_read > 0) {
    TypedArrayData *ta = buffer_get_typedarray_data(req->target_buffer);
    uint8_t *bytes; size_t len;
    
    if (Ant_Buffer_GetViewBytes(ta, &bytes, &len) && req->buf_offset < len) {
      size_t room = len - req->buf_offset;
      memcpy(bytes + req->buf_offset, req->data, (size_t)bytes_read < room ? (size_t)bytes_read : room);
    }
  }

  if (is_callable(req->callback_fn)) {
    ant_value_t cb_args[3] = { Ant_Value_Null, Ant_Value_FromNumber((double)bytes_read), req->target_buffer };
    fs_call_callback(fs_req_isolate(req), req->callback_fn, cb_args, 3);
    
    Ant_List_Remove(req);
    free_fs_request(req);
    
    return;
  }

  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_FromNumber((double)bytes_read));
  
  Ant_List_Remove(req);
  free_fs_request(req);
}

static ant_value_t builtin_fs_read_fd(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "read() requires fd and buffer arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "read() fd must be a number");

  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);

  ant_value_t buf_arg = args[1];
  TypedArrayData *ta_data = buffer_get_typedarray_data(buf_arg);
  if (!Ant_Buffer_ViewIsLive(ta_data))
    return js_mkerr(js, "read() buffer argument must be a Buffer or TypedArray");

  size_t buf_len = ta_data->byte_length;
  ant_value_t callback = Ant_Value_Undefined;
  
  int data_nargs = nargs;
  if (nargs >= 3 && is_callable(args[nargs - 1])) {
    callback = args[nargs - 1];
    data_nargs = nargs - 1;
  }

  fs_io_args_t io = fs_io_args_init();
  fs_io_args_from_list(args, data_nargs, 2, &io);
  int64_t position = io.position;

  size_t offset = 0, length = 0;
  switch (fs_io_window(&io, buf_len, &offset, &length)) {
    case FS_IO_BAD_OFFSET: return js_mkerr_typed(js, JS_ERR_RANGE, "read() offset out of bounds");
    case FS_IO_BAD_LENGTH: return js_mkerr_typed(js, JS_ERR_RANGE, "read() length extends beyond buffer");
    case FS_IO_OK: break;
  }

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_READ_FD;
  req->promise = js_mkpromise(js);
  req->fd = fd;
  req->target_buffer = buf_arg;
  req->buf_offset = offset;
  req->data_len = length;
  req->callback_fn = callback;
  req->data = malloc(length > 0 ? length : 1);
  if (!req->data) {
    free(req);
    return Ant_Error_CreateOutOfMemory(js);
  }
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);

  uv_buf_t buf = uv_buf_init(req->data, (unsigned int)length);
  int result = uv_fs_read(js->loop, &req->uv_req, req->fd, &buf, 1, position, on_read_fd_complete);

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static ant_value_t builtin_fs_readSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "readSync() requires fd and buffer arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "readSync() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);

  fs_io_args_t io = fs_io_args_init();
  if (nargs >= 3 && vtype(args[2]) == kTypeObject) fs_io_args_from_options(js, args[2], &io);
  else if (nargs >= 3 && vtype(args[2]) == kTypeNumber) fs_io_args_from_list(args, nargs, 2, &io);
  
  TypedArrayData *ta_data = buffer_get_typedarray_data(args[1]);
  uint8_t *buf_data; size_t buf_len;
  if (!Ant_Buffer_GetViewBytes(ta_data, &buf_data, &buf_len))
    return js_mkerr(js, "readSync() second argument must be a Buffer, TypedArray, or DataView");

  size_t offset = 0, length = 0;
  switch (fs_io_window(&io, buf_len, &offset, &length)) {
    case FS_IO_BAD_OFFSET: return js_mkerr_typed(js, JS_ERR_RANGE, "offset is out of bounds");
    case FS_IO_BAD_LENGTH: return js_mkerr_typed(js, JS_ERR_RANGE, "length extends beyond buffer");
    case FS_IO_OK: break;
  }
  
  uv_fs_t req;
  uv_buf_t buf = uv_buf_init((char *)(buf_data + offset), (unsigned int)length);
  int result = uv_fs_read(js->loop, &req, fd, &buf, 1, io.position, NULL);
  uv_fs_req_cleanup(&req);
  
  if (result < 0) return js_mkerr(js, "readSync failed: %s", uv_strerror(result));
  return Ant_Value_FromNumber((double)result);
}

static ant_value_t builtin_fs_writeSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "writeSync() requires fd and data arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "writeSync() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  
  if (vtype(args[1]) == kTypeString) {
    size_t str_len;
    const char *str = js_getstr(js, args[1], &str_len);
    if (!str) return js_mkerr(js, "Failed to get string");
    
    int64_t position = -1;
    if (nargs >= 3 && vtype(args[2]) == kTypeNumber)
      position = (int64_t)Ant_Value_AsNumberUnchecked(args[2]);
    
    uv_fs_t req;
    uv_buf_t buf = uv_buf_init((char *)str, (unsigned int)str_len);
    int result = uv_fs_write(js->loop, &req, fd, &buf, 1, position, NULL);
    uv_fs_req_cleanup(&req);
    
    if (result < 0) return js_mkerr(js, "writeSync failed: %s", uv_strerror(result));
    return Ant_Value_FromNumber((double)result);
  }
  
  fs_io_args_t io = fs_io_args_init();
  if (nargs >= 3 && vtype(args[2]) == kTypeObject) fs_io_args_from_options(js, args[2], &io);
  else if (nargs >= 3 && vtype(args[2]) == kTypeNumber) fs_io_args_from_list(args, nargs, 2, &io);

  uint8_t *buf_data; size_t buf_len;
  if (!fs_view_bytes(args[1], &buf_data, &buf_len))
    return js_mkerr(js, "writeSync() second argument must be a Buffer, TypedArray, DataView, or string");

  size_t offset = 0, length = 0;
  switch (fs_io_window(&io, buf_len, &offset, &length)) {
    case FS_IO_BAD_OFFSET: return js_mkerr_typed(js, JS_ERR_RANGE, "offset is out of bounds");
    case FS_IO_BAD_LENGTH: return js_mkerr_typed(js, JS_ERR_RANGE, "length extends beyond buffer");
    case FS_IO_OK: break;
  }
  
  uv_fs_t req;
  uv_buf_t buf = uv_buf_init((char *)(buf_data + offset), (unsigned int)length);
  int result = uv_fs_write(js->loop, &req, fd, &buf, 1, io.position, NULL);
  uv_fs_req_cleanup(&req);
  
  if (result < 0) return js_mkerr(js, "writeSync failed: %s", uv_strerror(result));
  return Ant_Value_FromNumber((double)result);
}

static ant_value_t builtin_fs_write_fd(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "write() requires fd and data arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "write() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  const char *write_data;
  size_t write_len;
  int64_t position = -1;
  
  if (vtype(args[1]) == kTypeString) {
    size_t str_len;
    const char *str = js_getstr(js, args[1], &str_len);
    if (!str) return js_mkerr(js, "Failed to get string");
    
    if (nargs >= 3 && vtype(args[2]) == kTypeNumber)
      position = (int64_t)Ant_Value_AsNumberUnchecked(args[2]);
    
    write_data = str;
    write_len = str_len;
  } else {
    fs_io_args_t io = fs_io_args_init();
    if (nargs >= 3 && vtype(args[2]) == kTypeObject) fs_io_args_from_options(js, args[2], &io);
    else if (nargs >= 3 && vtype(args[2]) == kTypeNumber) fs_io_args_from_list(args, nargs, 2, &io);
    position = io.position;

    uint8_t *buf_data; size_t buf_len;
    if (!fs_view_bytes(args[1], &buf_data, &buf_len))
      return js_mkerr(js, "write() second argument must be a Buffer, TypedArray, DataView, or string");

    size_t offset = 0, length = 0;
    switch (fs_io_window(&io, buf_len, &offset, &length)) {
      case FS_IO_BAD_OFFSET: return js_mkerr_typed(js, JS_ERR_RANGE, "offset is out of bounds");
      case FS_IO_BAD_LENGTH: return js_mkerr_typed(js, JS_ERR_RANGE, "length extends beyond buffer");
      case FS_IO_OK: break;
    }
    write_data = (const char *)(buf_data + offset);
    write_len = length;
  }
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_WRITE_FD;
  req->promise = js_mkpromise(js);
  req->fd = fd;
  req->data = malloc(write_len);
  if (!req->data) {
    free(req);
    return Ant_Error_CreateOutOfMemory(js);
  }
  memcpy(req->data, write_data, write_len);
  req->data_len = write_len;
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  
  uv_buf_t buf = uv_buf_init(req->data, (unsigned int)req->data_len);
  int result = uv_fs_write(js->loop, &req->uv_req, req->fd, &buf, 1, position, on_write_fd_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t fs_writev_collect(
  ant_t *js, gc_temp_root_scope_t *roots, ant_value_t list,
  ant_offset_t count, uv_buf_t *bufs, size_t *total, const char *name
) {
  ant_object_t *dense = js_dense_array_obj(list);
  ant_value_t *items = dense && count <= dense->u.array.len ? dense->u.array.data : NULL;
  for (ant_offset_t i = 0; items && i < count; i++) if (is_empty_slot(items[i])) items = NULL;

  if (!items) {
    items = gc_temp_root_slots(roots, (size_t)count);
    if (!items) return Ant_Error_CreateOutOfMemory(js);
    
    for (ant_offset_t i = 0; i < count; i++) {
      items[i] = js_arr_get(js, list, i);
      if (is_err(items[i])) return items[i];
    }
  }

  *total = 0;
  for (ant_offset_t i = 0; i < count; i++) {
    uint8_t *bytes; size_t len;
    
    if (!fs_view_bytes(items[i], &bytes, &len))
      return js_mkerr(js, "%s() buffers must contain ArrayBufferViews", name);
    
    if (len > UINT_MAX || len > SIZE_MAX - *total)
      return js_mkerr_typed(js, JS_ERR_RANGE, "%s() buffers are too large", name);
    
    bufs[i] = uv_buf_init((char *)bytes, (unsigned int)len);
    *total += len;
  }

  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_writevSync(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "writevSync() requires fd and buffers arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "writevSync() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  ant_offset_t arr_len = js_arr_len(js, args[1]);
  if (arr_len == 0) return Ant_Value_FromNumber(0);
  
  int64_t position = -1;
  if (nargs >= 3 && vtype(args[2]) == kTypeNumber)
    position = (int64_t)Ant_Value_AsNumberUnchecked(args[2]);
  
  uv_buf_t *bufs = calloc((size_t)arr_len, sizeof(uv_buf_t));
  if (!bufs) return Ant_Error_CreateOutOfMemory(js);

  gc_temp_root_scope_t roots;
  gc_temp_root_scope_begin(js, &roots);

  size_t total_len = 0;
  ant_value_t err = fs_writev_collect(js, &roots, args[1], arr_len, bufs, &total_len, "writevSync");
  
  if (is_err(err)) {
    gc_temp_root_scope_end(&roots);
    free(bufs);
    return err;
  }
  
  uv_fs_t req;
  int result = uv_fs_write(js->loop, &req, fd, bufs, (unsigned int)arr_len, position, NULL);
  
  uv_fs_req_cleanup(&req);
  gc_temp_root_scope_end(&roots);
  free(bufs);
  
  if (result < 0) return js_mkerr(js, "writevSync failed: %s", uv_strerror(result));
  return Ant_Value_FromNumber((double)result);
}

static ant_value_t builtin_fs_writev_fd(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "writev() requires fd and buffers arguments");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "writev() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  ant_offset_t arr_len = js_arr_len(js, args[1]);
  
  if (arr_len == 0) {
    ant_value_t promise = js_mkpromise(js);
    js_resolve_promise(js, promise, Ant_Value_FromNumber(0));
    return promise;
  }
  
  int64_t position = -1;
  if (nargs >= 3 && vtype(args[2]) == kTypeNumber)
    position = (int64_t)Ant_Value_AsNumberUnchecked(args[2]);
  
  uv_buf_t *bufs = calloc((size_t)arr_len, sizeof(uv_buf_t));
  if (!bufs) return Ant_Error_CreateOutOfMemory(js);

  gc_temp_root_scope_t roots;
  gc_temp_root_scope_begin(js, &roots);

  size_t total_len = 0;
  ant_value_t err = fs_writev_collect(js, &roots, args[1], arr_len, bufs, &total_len, "writev");
  fs_request_t *req = is_err(err) ? NULL : calloc(1, sizeof(fs_request_t));
  char *data = req && total_len <= UINT_MAX ? malloc(total_len ? total_len : 1) : NULL;

  if (data) {
    size_t off = 0;
    for (ant_offset_t i = 0; i < arr_len; i++) {
      if (bufs[i].len) memcpy(data + off, bufs[i].base, bufs[i].len);
      off += bufs[i].len;
    }
  }

  gc_temp_root_scope_end(&roots);
  free(bufs);

  if (is_err(err)) return err;
  if (!data) {
    free(req);
    if (total_len > UINT_MAX) return js_mkerr_typed(js, JS_ERR_RANGE, "writev() buffers are too large");
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  req->data = data;
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_WRITE_FD;
  req->promise = js_mkpromise(js);
  req->fd = fd;
  req->data_len = total_len;
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  
  uv_buf_t buf = uv_buf_init(req->data, (unsigned int)total_len);
  int result = uv_fs_write(js->loop, &req->uv_req, req->fd, &buf, 1, position, on_write_fd_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

typedef struct {
  const char *name;
  int flags;
} fs_open_flag_t;

static const fs_open_flag_t fs_open_flag_names[] = {
  { "r",   O_RDONLY },
  { "rs",  O_RDONLY | UV_FS_O_SYNC },
  { "sr",  O_RDONLY | UV_FS_O_SYNC },
  { "r+",  O_RDWR },
  { "rs+", O_RDWR | UV_FS_O_SYNC },
  { "sr+", O_RDWR | UV_FS_O_SYNC },
  { "w",   O_WRONLY | O_CREAT | O_TRUNC },
  { "wx",  O_WRONLY | O_CREAT | O_TRUNC | O_EXCL },
  { "xw",  O_WRONLY | O_CREAT | O_TRUNC | O_EXCL },
  { "w+",  O_RDWR | O_CREAT | O_TRUNC },
  { "wx+", O_RDWR | O_CREAT | O_TRUNC | O_EXCL },
  { "xw+", O_RDWR | O_CREAT | O_TRUNC | O_EXCL },
  { "a",   O_WRONLY | O_CREAT | O_APPEND },
  { "ax",  O_WRONLY | O_CREAT | O_APPEND | O_EXCL },
  { "xa",  O_WRONLY | O_CREAT | O_APPEND | O_EXCL },
  { "as",  O_WRONLY | O_CREAT | O_APPEND | UV_FS_O_SYNC },
  { "sa",  O_WRONLY | O_CREAT | O_APPEND | UV_FS_O_SYNC },
  { "a+",  O_RDWR | O_CREAT | O_APPEND },
  { "ax+", O_RDWR | O_CREAT | O_APPEND | O_EXCL },
  { "xa+", O_RDWR | O_CREAT | O_APPEND | O_EXCL },
  { "as+", O_RDWR | O_CREAT | O_APPEND | UV_FS_O_SYNC },
  { "sa+", O_RDWR | O_CREAT | O_APPEND | UV_FS_O_SYNC },
};

static bool fs_open_flags_of(ant_t *js, ant_value_t arg, int *out) {
  if (vtype(arg) == kTypeNumber) {
    double flags = Ant_Value_AsNumberUnchecked(arg);
    if (!(flags >= INT32_MIN && flags <= INT32_MAX) || flags != (double)(int32_t)flags) return false;
    *out = (int)flags;
    return true;
  }
  
  if (vtype(arg) != kTypeString) return false;

  size_t len = 0;
  const char *str = js_getstr(js, arg, &len);
  if (!str) return false;

  for (size_t i = 0; i < countof(fs_open_flag_names); i++) {
    const fs_open_flag_t *entry = &fs_open_flag_names[i];
    if (strlen(entry->name) == len && memcmp(entry->name, str, len) == 0) {
      *out = entry->flags;
      return true;
    }
  }

  return false;
}

static int parse_open_flags(ant_t *js, ant_value_t arg) {
  int flags = O_RDONLY;
  fs_open_flags_of(js, arg, &flags);
  return flags;
}

static ant_value_t builtin_fs_openSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "openSync() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "openSync() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int flags = (nargs >= 2) ? parse_open_flags(js, args[1]) : O_RDONLY;
  int mode = (nargs >= 3 && vtype(args[2]) == kTypeNumber) ? (int)Ant_Value_AsNumberUnchecked(args[2]) : 0666;
  
  char *path_cstr = strndup(path, path_len);
  if (!path_cstr) return Ant_Error_CreateOutOfMemory(js);
  
  uv_fs_t req;
  int result = uv_fs_open(js->loop, &req, path_cstr, flags, mode, NULL);
  
  if (result < 0) {
    ant_value_t err = fs_mk_uv_error(js, result, "open", path_cstr, NULL);
    uv_fs_req_cleanup(&req);
    free(path_cstr);
    return err;
  }
  
  uv_fs_req_cleanup(&req);
  free(path_cstr);
  
  return Ant_Value_FromNumber((double)result);
}

static ant_value_t builtin_fs_closeSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "closeSync() requires a fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "closeSync() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  
  uv_fs_t req;
  int result = uv_fs_close(js->loop, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
  
  if (result < 0) return js_mkerr(js, "closeSync failed: %s", uv_strerror(result));
  return Ant_Value_Undefined;
}

static void on_open_fd_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_FromNumber((double)uv_req->result));
  Ant_List_Remove(req);
  free_fs_request(req);
}

static void on_open_filehandle_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;

  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }

  req->completed = 1;
  js_resolve_promise(
    fs_req_isolate(req), req->promise, 
    fs_make_filehandle(fs_req_isolate(req), (int)uv_req->result)
  );
  
  Ant_List_Remove(req);
  free_fs_request(req);
}

static ant_value_t builtin_fs_open_fd(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "open() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "open() path must be a string");
  
  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");
  
  int flags = (nargs >= 2) ? parse_open_flags(js, args[1]) : O_RDONLY;
  int mode = (nargs >= 3 && vtype(args[2]) == kTypeNumber) ? (int)Ant_Value_AsNumberUnchecked(args[2]) : 0666;
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_OPEN;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_open(js->loop, &req->uv_req, req->path, flags, mode, on_open_fd_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_open_filehandle(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "open() requires a path argument");
  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "open() path must be a string");

  size_t path_len;
  char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  int flags = (nargs >= 2) ? parse_open_flags(js, args[1]) : O_RDONLY;
  int mode = (nargs >= 3 && vtype(args[2]) == kTypeNumber) ? (int)Ant_Value_AsNumberUnchecked(args[2]) : 0666;

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_OPEN;
  req->promise = js_mkpromise(js);
  req->path = strndup(path, path_len);
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_open(
    js->loop, &req->uv_req, req->path, 
    flags, mode, on_open_filehandle_complete
  );

  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }

  return req->promise;
}

static void on_close_fd_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  
  if (uv_req->result < 0) {
    fs_request_fail(req, (int)uv_req->result);
    req->completed = 1;
    complete_request(req);
    return;
  }
  
  req->completed = 1;
  js_resolve_promise(fs_req_isolate(req), req->promise, Ant_Value_Undefined);
  Ant_List_Remove(req);
  free_fs_request(req);
}

static ant_value_t builtin_fs_close_fd(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "close() requires a fd argument");
  if (vtype(args[0]) != kTypeNumber) return js_mkerr(js, "close() fd must be a number");
  
  int fd = (int)Ant_Value_AsNumberUnchecked(args[0]);
  
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);
  
  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_CLOSE;
  req->promise = js_mkpromise(js);
  req->fd = fd;
  req->uv_req.data = req;
  
  Ant_List_Insert(&js->fs_requests, req);
  int result = uv_fs_close(js->loop, &req->uv_req, req->fd, on_close_fd_complete);
  
  if (result < 0) {
    fs_request_fail(req, result);
    req->completed = 1;
    complete_request(req);
  }
  
  return req->promise;
}

static ant_value_t builtin_fs_watch(ant_params_t) {
  ant_value_t path_val = 0;
  ant_value_t watcher_obj = 0;
  fs_watch_options_t opts;
  fs_watcher_t *watcher = NULL;
  uv_handle_t *handle = NULL;
  
  const char *path = NULL;
  size_t path_len = 0;
  int rc = 0;

  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "watch() requires a path argument");
  if (!fs_parse_watch_options(js, args, nargs, &opts))
    return js_mkerr_typed(js, JS_ERR_TYPE, "watch() options must be a string, object, or callback");

  path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr_typed(js, JS_ERR_TYPE, "watch() path must be a string or URL");

  path = js_getstr(js, path_val, &path_len);
  if (!path || path_len == 0) return js_mkerr(js, "watch() path must not be empty");

  watcher = fs_watcher_new(js, FS_WATCH_MODE_EVENT);
  if (!watcher) return Ant_Error_CreateOutOfMemory(js);

  watcher_obj = fs_watcher_make_object(js, watcher);
  if (is_err(watcher_obj)) {
    fs_watcher_free(watcher);
    return watcher_obj;
  }

  watcher->buffer_encoding = opts.buffer_encoding;
  rc = fs_watcher_start_event(js, watcher, path, opts.persistent, opts.recursive);
  if (rc != 0) {
    js_clear_native(watcher_obj, FS_WATCHER_NATIVE_TAG);
    fs_watcher_free(watcher);
    return fs_watch_error(js, rc, path);
  }

  fs_add_active_watcher(watcher);
  if (!opts.persistent) {
    handle = fs_watcher_uv_handle(watcher);
    if (handle) uv_unref(handle);
  }
  if (is_callable(opts.listener))
    eventemitter_add_listener(js, watcher_obj, "change", opts.listener, false);
  return watcher_obj;
}

static ant_value_t builtin_fs_watchFile(ant_params_t) {
  ant_value_t path_val = 0;
  fs_watchfile_options_t opts;
  
  fs_watcher_t *watcher = NULL;
  uv_handle_t *handle = NULL;
  
  const char *path = NULL;
  size_t path_len = 0;
  int rc = 0;

  if (nargs < 2)
    return js_mkerr_typed(js, JS_ERR_TYPE, "watchFile() requires a path and listener");
  if (!fs_parse_watchfile_options(js, args, nargs, &opts))
    return js_mkerr_typed(js, JS_ERR_TYPE, "watchFile() requires a listener callback");

  path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return js_mkerr_typed(js, JS_ERR_TYPE, "watchFile() path must be a string or URL");

  path = js_getstr(js, path_val, &path_len);
  if (!path || path_len == 0) return js_mkerr(js, "watchFile() path must not be empty");

  watcher = fs_watcher_new(js, FS_WATCH_MODE_STAT);
  if (!watcher) return Ant_Error_CreateOutOfMemory(js);

  watcher->callback = opts.listener;
  watcher->last_stat_valid = fs_stat_path_sync(path, &watcher->last_stat);

  rc = fs_watcher_start_poll(js, watcher, path, opts.persistent, opts.interval_ms);
  if (rc != 0) {
    fs_watcher_free(watcher);
    return fs_watch_error(js, rc, path);
  }

  fs_add_active_watcher(watcher);
  if (!opts.persistent) {
    handle = fs_watcher_uv_handle(watcher);
    if (handle) uv_unref(handle);
  }
  return Ant_Value_Undefined;
}

void cleanup_fs_module(ant_t *js) {
  for (fs_watcher_t *watcher = js->fs_watchers, *next; watcher; watcher = next) {
    next = watcher->next;
    fs_watcher_close_native(watcher);
  }
  for (fs_request_t *req = js->fs_requests; req; req = req->next)
    uv_cancel((uv_req_t *)&req->uv_req);
}

static ant_value_t builtin_fs_unwatchFile(ant_params_t) {
  ant_value_t path_val = 0;
  ant_value_t listener = Ant_Value_Undefined;
  
  char *resolved = NULL;
  fs_watcher_t *watcher = NULL;
  fs_watcher_t *next = NULL;
  
  const char *path = NULL;
  size_t path_len = 0;

  if (nargs < 1) return Ant_Value_Undefined;

  path_val = args[0] = fs_coerce_path(js, args[0]);
  if (is_err(path_val)) return path_val;
  if (vtype(path_val) != kTypeString) return Ant_Value_Undefined;

  path = js_getstr(js, path_val, &path_len);
  if (!path || path_len == 0) return Ant_Value_Undefined;
  if (nargs > 1 && is_callable(args[1])) listener = args[1];

  resolved = ant_watch_resolve_path(path);
  if (!resolved) return Ant_Value_Undefined;

  for (watcher = js->fs_watchers; watcher; watcher = next) {
    next = watcher->next;
    if (watcher->mode != FS_WATCH_MODE_STAT) continue;
    if (!watcher->path || strcmp(watcher->path, resolved) != 0) continue;
    if (is_callable(listener) && watcher->callback != listener) continue;
    fs_watcher_close_native(watcher);
  }

  free(resolved);
  return Ant_Value_Undefined;
}

void init_fs_module(ant_t *js) {
  js->builtins.stats_proto = Ant_Object_Create(js);
  js_define_methods(js, js->builtins.stats_proto, stat_methods, countof(stat_methods), ANT_PROP_ATTR_DEFAULT);
  js_set_tostringtag(js, js->builtins.stats_proto, js_mkstr(js, "Stats", 5));
  js->builtins.stats_ctor = Ant_Function_CreateConstructor(js, stats_ctor, js->builtins.stats_proto, "Stats", 0);

  js->builtins.dirent_proto = Ant_Object_Create(js);
  js_define_methods(js, js->builtins.dirent_proto, dirent_methods, countof(dirent_methods), ANT_PROP_ATTR_METHOD);
  js_set_tostringtag(js, js->builtins.dirent_proto, js_mkstr(js, "Dirent", 6));
  js->builtins.dirent_ctor = Ant_Function_CreateConstructor(js, dirent_ctor, js->builtins.dirent_proto, "Dirent", 3);
}

static ant_value_t fs_callback_success_handler(ant_params_t) {
  ant_value_t ctx = js_func_data(call_func);
  ant_value_t callback = js_get_slot(ctx, SLOT_DATA);

  if (!is_callable(callback)) return Ant_Value_Undefined;

  if (js_truthy(js, js_get(js, ctx, "existsStyle"))) {
    ant_value_t cb_args[1] = { nargs > 0 ? args[0] : Ant_Value_False };
    fs_call_callback(js, callback, cb_args, 1);
    return Ant_Value_Undefined;
  }

  ant_value_t cb_args[2] = { Ant_Value_Null, nargs > 0 ? args[0] : Ant_Value_Undefined };
  fs_call_callback(js, callback, cb_args, 2);
  return Ant_Value_Undefined;
}

static ant_value_t fs_callback_error_handler(ant_params_t) {
  ant_value_t ctx = js_func_data(call_func);
  ant_value_t callback = js_get_slot(ctx, SLOT_DATA);
  ant_value_t cb_args[1];

  if (!is_callable(callback)) return Ant_Value_Undefined;

  if (js_truthy(js, js_get(js, ctx, "existsStyle"))) {
    cb_args[0] = Ant_Value_False;
    fs_call_callback(js, callback, cb_args, 1);
    return Ant_Value_Undefined;
  }

  cb_args[0] = nargs > 0 ? args[0] : Ant_Value_Undefined;
  fs_call_callback(js, callback, cb_args, 1);
  return Ant_Value_Undefined;
}

static void fs_callback_emit_success(
  ant_t *js,
  ant_value_t callback,
  bool exists_style,
  ant_value_t value
) {
  if (exists_style) {
    ant_value_t cb_args[1] = { value };
    fs_call_callback(js, callback, cb_args, 1);
    return;
  }

  ant_value_t cb_args[2] = { Ant_Value_Null, value };
  fs_call_callback(js, callback, cb_args, 2);
}

static void fs_callback_emit_error(
  ant_t *js,
  ant_value_t callback,
  bool exists_style,
  ant_value_t error
) {
  ant_value_t cb_args[1];

  cb_args[0] = exists_style ? Ant_Value_False : error;
  fs_call_callback(js, callback, cb_args, 1);
}

static ant_value_t fs_callback_attach_promise(
  ant_t *js,
  ant_value_t promise,
  ant_value_t callback,
  bool exists_style
) {
  GC_ROOT_SAVE(root_mark, js);
  ant_value_t success_fn = Ant_Value_Undefined;
  ant_value_t error_fn = Ant_Value_Undefined;

  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, callback);

  ant_value_t success_ctx = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, success_ctx);
  ant_value_t error_ctx = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, error_ctx);

  js_set_slot(success_ctx, SLOT_DATA, callback);
  js_set_slot(error_ctx, SLOT_DATA, callback);
  if (exists_style) {
    js_set(js, success_ctx, "existsStyle", Ant_Value_True);
    js_set(js, error_ctx, "existsStyle", Ant_Value_True);
  }

  success_fn = js_heavy_mkfun(js, fs_callback_success_handler, success_ctx);
  GC_ROOT_PIN(js, success_fn);
  error_fn = js_heavy_mkfun(js, fs_callback_error_handler, error_ctx);
  GC_ROOT_PIN(js, error_fn);

  Ant_Promise_Observe(js, promise, success_fn, error_fn);
  GC_ROOT_RESTORE(js, root_mark);
  return Ant_Value_Undefined;
}

static ant_value_t fs_callback_wrapper_call(ant_params_t) {
  GC_ROOT_SAVE(root_mark, js);
  ant_value_t config = js_get_slot(call_func, SLOT_DATA);
  ant_value_t original = js_get_slot(config, SLOT_DATA);
  
  ant_value_t callback = Ant_Value_Undefined;
  ant_value_t result = Ant_Value_Undefined;
  ant_value_t ex = Ant_Value_Undefined;
  
  bool exists_style = false;
  int call_nargs = nargs;

  GC_ROOT_PIN(js, original);
  GC_ROOT_PIN(js, call_this);

  exists_style = js_truthy(js, js_get(js, config, "existsStyle"));
  if (nargs > 0 && is_callable(args[nargs - 1])) {
    callback = args[nargs - 1];
    GC_ROOT_PIN(js, callback);
    call_nargs--;
  }

  result = sv_call_value(js, original, call_this, args, call_nargs);
  GC_ROOT_PIN(js, result);

  if (!is_callable(callback)) {
    GC_ROOT_RESTORE(js, root_mark);
    return result;
  }

  if (is_err(result) || Ant_Exception_Pending(js)) {
    ex = js_take_thrown(js, result);
    GC_ROOT_PIN(js, ex);
    fs_callback_emit_error(js, callback, exists_style, ex);
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_Undefined;
  }

  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) != kTypePromise) {
    fs_callback_emit_success(js, callback, exists_style, result);
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_Undefined;
  }

  ant_value_t attach_result = fs_callback_attach_promise(js, result, callback, exists_style);
  GC_ROOT_RESTORE(js, root_mark);
  
  return attach_result;
}

static ant_value_t fs_make_callback_wrapper(ant_t *js, ant_value_t original, bool exists_style, const char *name, int length) {
  ant_value_t config = Ant_Object_CreateBare(js);

  js_set_slot(config, SLOT_DATA, original);
  if (exists_style) js_set(js, config, "existsStyle", Ant_Value_True);

  ant_value_t wrapper = js_heavy_mkfun(js, fs_callback_wrapper_call, config);
  js_define_function_length(js, wrapper, length);
  js_set_function_name(js, wrapper, name, strlen(name));
  return wrapper;
}

static ant_value_t fs_promise_wrapper_call(ant_params_t) {
  GC_ROOT_SAVE(root_mark, js);
  
  ant_value_t original = js_get_slot(call_func, SLOT_DATA);
  ant_value_t result = Ant_Value_Undefined;
  ant_value_t error = Ant_Value_Undefined;

  GC_ROOT_PIN(js, original);
  GC_ROOT_PIN(js, call_this);

  result = sv_call_value(js, original, call_this, args, nargs);
  GC_ROOT_PIN(js, result);

  if (is_err(result) || Ant_Exception_Pending(js)) {
    error = js_take_thrown(js, result);
    GC_ROOT_PIN(js, error);
    result = fs_rejected_promise(js, error);
  } else if (vtype(result) != kTypePromise) result = fs_resolved_promise(js, result);

  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

static ant_value_t fs_make_promise_wrapper(ant_t *js, ant_value_t original, const char *name, int length) {
  ant_value_t wrapper = js_heavy_mkfun(js, fs_promise_wrapper_call, original);
  js_define_function_length(js, wrapper, length);
  js_set_function_name(js, wrapper, name, strlen(name));
  return wrapper;
}

typedef struct {
  char *name;
  uv_dirent_type_t type;
} fs_dir_entry_t;

typedef struct {
  uv_dir_t *dir;
  uv_dirent_t *dirents;
  fs_dir_entry_t *entries;

  char *path;
  char *current;
  char **pending;

  fs_request_t *ops_head;
  fs_request_t *ops_tail;

  size_t nentries;
  size_t pos;
  size_t count;
  size_t pending_head;
  size_t pending_len;
  size_t pending_cap;

  bool buffer_encoding;
  bool recursive;
  bool closed;
} fs_dir_t;

static void fs_dir_clear_entries(fs_dir_t *d) {
  for (size_t i = 0; i < d->count; i++) free(d->entries[i].name);
  d->pos = d->count = 0;
}

static void fs_dir_store_entries(fs_dir_t *d, size_t count) {
  fs_dir_clear_entries(d);
  for (size_t i = 0; i < count; i++) {
    char *name = strdup(d->dirents[i].name);
    if (!name) continue;
    d->entries[d->count].name = name;
    d->entries[d->count++].type = d->dirents[i].type;
  }
}

static bool fs_dir_push_pending(fs_dir_t *d, char *path) {
  if (d->pending_head + d->pending_len == d->pending_cap) {
    if (d->pending_head > 0) {
      memmove(d->pending, d->pending + d->pending_head, d->pending_len * sizeof(char *));
      d->pending_head = 0;
    } else {
      size_t cap = d->pending_cap ? d->pending_cap * 2 : 8;
      char **grown = realloc(d->pending, cap * sizeof(char *));
      if (!grown) return false;
      d->pending = grown;
      d->pending_cap = cap;
    }
  }
  d->pending[d->pending_head + d->pending_len++] = path;
  return true;
}

static char *fs_dir_pop_pending(fs_dir_t *d) {
  if (d->pending_len == 0) return NULL;
  d->pending_len--;
  return d->pending[d->pending_head++];
}

static const char *fs_dir_current_path(fs_dir_t *d) {
  return d->current ? d->current : d->path;
}

static int fs_dir_close_handle(fs_dir_t *d) {
  if (!d->dir) return 0;
  uv_fs_t req;
  int rc = uv_fs_closedir(NULL, &req, d->dir, NULL);
  uv_fs_req_cleanup(&req);
  d->dir = NULL;
  return rc;
}

static int fs_dir_release(fs_dir_t *d) {
  int rc = fs_dir_close_handle(d);
  fs_dir_clear_entries(d);
  while (d->pending_len > 0) free(fs_dir_pop_pending(d));
  free(d->current);
  d->current = NULL;
  d->closed = true;
  return rc;
}

static void fs_dir_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  fs_dir_t *d = (fs_dir_t *)js_get_native(value, FS_DIR_NATIVE_TAG);
  js_clear_native(value, FS_DIR_NATIVE_TAG);
  if (!d) return;

  fs_dir_release(d);
  free(d->pending);
  free(d->entries);
  free(d->dirents);
  free(d->path);
  free(d);
}

static ant_value_t fs_dir_closed_error(ant_t *js) {
  return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_DIR_CLOSED", "Directory handle was closed");
}

static fs_dir_t *fs_dir_data(ant_t *js, ant_value_t obj, ant_value_t *err) {
  fs_dir_t *d = js_get_native(obj, FS_DIR_NATIVE_TAG);
  if (!d) *err = js_mkerr_typed(js, JS_ERR_TYPE, "Value of \"this\" must be of type Dir");
  return d;
}

static fs_dir_t *fs_dir_sync_data(ant_t *js, ant_value_t obj, ant_value_t *err) {
  fs_dir_t *d = fs_dir_data(js, obj, err);
  if (!d) return NULL;
  if (d->closed) {
    *err = fs_dir_closed_error(js);
    return NULL;
  }
  if (d->ops_head) {
    *err = js_mkerr_code(js, JS_ERR_GENERIC, "ERR_DIR_CONCURRENT_OPERATION",
      "Cannot do synchronous work on directory handle with concurrent asynchronous operations"
    );
    return NULL;
  }
  return d;
}

static ant_value_t fs_dir_queue_subdir(ant_t *js, fs_dir_t *d, const char *name) {
  ant_value_t joined = fs_path_join(js, fs_dir_current_path(d), name);
  if (is_err(joined)) return joined;

  size_t len = 0;
  const char *str = js_getstr(js, joined, &len);
  char *copy = str ? strndup(str, len) : NULL;
  if (!copy || !fs_dir_push_pending(d, copy)) {
    free(copy);
    return Ant_Error_CreateOutOfMemory(js);
  }

  return Ant_Value_Undefined;
}

static ant_value_t fs_dir_take_entry(ant_t *js, ant_value_t dir_obj, fs_dir_t *d) {
  fs_dir_entry_t *entry = &d->entries[d->pos++];
  GC_ROOT_SAVE(root_mark, js);

  ant_value_t parent = d->current
    ? js_mkstr_utf8(js, d->current, strlen(d->current))
    : js_get(js, dir_obj, "path");
  
  GC_ROOT_PIN(js, parent);
  ant_value_t dirent = create_dirent_object(
    js, entry->name, strlen(entry->name),
    entry->type, d->buffer_encoding, parent
  );

  if (!is_err(dirent) && d->recursive && entry->type == UV_DIRENT_DIR) {
    GC_ROOT_PIN(js, dirent);
    ant_value_t queued = fs_dir_queue_subdir(js, d, entry->name);
    if (is_err(queued)) dirent = queued;
  }

  GC_ROOT_RESTORE(js, root_mark);
  return dirent;
}

static ant_value_t fs_dir_read_sync(ant_t *js, ant_value_t dir_obj, fs_dir_t *d) {
  for (;;) {
    if (d->pos < d->count) return fs_dir_take_entry(js, dir_obj, d);

    uv_fs_t req;
    if (!d->dir) {
      char *next = fs_dir_pop_pending(d);
      if (!next) return Ant_Value_Null;

      int rc = uv_fs_opendir(NULL, &req, next, NULL);
      uv_dir_t *handle = rc < 0 ? NULL : (uv_dir_t *)req.ptr;
      uv_fs_req_cleanup(&req);

      if (rc < 0) {
        ant_value_t err = fs_mk_uv_error(js, rc, "opendir", next, NULL);
        free(next);
        return err;
      }

      free(d->current);
      d->current = next;
      d->dir = handle;
    }

    d->dir->dirents = d->dirents;
    d->dir->nentries = d->nentries;
    int rc = uv_fs_readdir(NULL, &req, d->dir, NULL);

    if (rc < 0) {
      uv_fs_req_cleanup(&req);
      return fs_mk_uv_error(js, rc, "readdir", fs_dir_current_path(d), NULL);
    }

    fs_dir_store_entries(d, (size_t)rc);
    uv_fs_req_cleanup(&req);
    if (rc == 0) fs_dir_close_handle(d);
  }
}

static void fs_dir_run_ops(fs_dir_t *d);

static void fs_dir_complete_op(fs_request_t *req, fs_dir_t *d, ant_value_t value, bool reject) {
  ant_t *js = fs_req_isolate(req);
  if (reject) js_reject_promise(js, req->promise, value);
  else js_resolve_promise(js, req->promise, value);

  d->ops_head = req->dir_next;
  if (!d->ops_head) d->ops_tail = NULL;

  Ant_List_Remove(req);
  free_fs_request(req);
  if (d->ops_head) fs_dir_run_ops(d);
}

static void fs_dir_finish_op(fs_request_t *req, fs_dir_t *d, ant_value_t result) {
  if (is_err(result)) fs_dir_complete_op(req, d, js_take_thrown(fs_req_isolate(req), result), true);
  else fs_dir_complete_op(req, d, result, false);
}

static fs_dir_t *fs_dir_of_op(fs_request_t *req) {
  return (fs_dir_t *)js_get_native(req->owner, FS_DIR_NATIVE_TAG);
}

static void fs_dir_iter_finish(fs_request_t *req, fs_dir_t *d, ant_value_t outcome) {
  if (d->closed) {
    fs_dir_finish_op(req, d, outcome);
    return;
  }
  req->failed = is_err(outcome);
  req->target_buffer = req->failed ? js_take_thrown(fs_req_isolate(req), outcome) : outcome;
  req->op_type = FS_OP_DIR_ITER_CLOSE;
  fs_dir_run_ops(d);
}

static void fs_dir_settle_read(fs_request_t *req, fs_dir_t *d, ant_value_t value) {
  ant_t *js = fs_req_isolate(req);
  if (req->op_type != FS_OP_DIR_ITER_NEXT) {
    fs_dir_finish_op(req, d, value);
    return;
  }

  if (is_err(value)) {
    fs_dir_iter_finish(req, d, value);
    return;
  }

  if (vtype(value) == kTypeNull) {
    fs_dir_iter_finish(req, d, js_iter_result(js, false, Ant_Value_Undefined));
    return;
  }

  fs_dir_finish_op(req, d, js_iter_result(js, true, value));
}

static void on_dir_op_closed(uv_fs_t *uv_req);
static void fs_dir_after_close(fs_request_t *req, fs_dir_t *d, int rc);

static void on_dir_op_opened(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  fs_dir_t *d = fs_dir_of_op(req);
  int rc = (int)uv_req->result;
  uv_dir_t *handle = rc < 0 ? NULL : (uv_dir_t *)uv_req->ptr;
  uv_fs_req_cleanup(uv_req);

  if (rc < 0) {
    fs_dir_settle_read(req, d, fs_mk_uv_error(fs_req_isolate(req), rc, "opendir", req->path, NULL));
    return;
  }

  free(d->current);
  d->current = req->path;
  req->path = NULL;
  d->dir = handle;
  fs_dir_run_ops(d);
}

static void on_dir_op_read(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  fs_dir_t *d = fs_dir_of_op(req);
  int rc = (int)uv_req->result;

  if (rc < 0) {
    uv_fs_req_cleanup(uv_req);
    fs_dir_settle_read(req, d, fs_mk_uv_error(fs_req_isolate(req), rc, "readdir", fs_dir_current_path(d), NULL));
    return;
  }

  fs_dir_store_entries(d, (size_t)rc);
  uv_fs_req_cleanup(uv_req);

  if (rc > 0) {
    fs_dir_run_ops(d);
    return;
  }

  uv_dir_t *handle = d->dir;
  d->dir = NULL;
  int close_rc = uv_fs_closedir(uv_req->loop, &req->uv_req, handle, on_dir_op_closed);
  if (close_rc < 0) fs_dir_after_close(req, d, close_rc);
}

static void fs_dir_after_close(fs_request_t *req, fs_dir_t *d, int rc) {
  if (req->op_type == FS_OP_DIR_READ || req->op_type == FS_OP_DIR_ITER_NEXT) {
    fs_dir_run_ops(d);
    return;
  }

  if (req->op_type == FS_OP_DIR_ITER_CLOSE) {
    fs_dir_complete_op(req, d, req->target_buffer, req->failed);
    return;
  }

  fs_dir_finish_op(req, d, rc < 0
    ? fs_mk_uv_error(fs_req_isolate(req), rc, "closedir", d->path, NULL)
    : Ant_Value_Undefined
  );
}

static void on_dir_op_closed(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  int rc = (int)uv_req->result;
  uv_fs_req_cleanup(uv_req);
  fs_dir_after_close(req, fs_dir_of_op(req), rc);
}

static void fs_dir_run_ops(fs_dir_t *d) {
  fs_request_t *req = d->ops_head;
  if (!req) return;
  ant_t *js = fs_req_isolate(req);

  bool closing =
    req->op_type == FS_OP_DIR_CLOSE ||
    req->op_type == FS_OP_DIR_ITER_CLOSE ||
    req->op_type == FS_OP_DIR_ITER_RETURN;

  if (closing) {
    if (d->closed && req->op_type == FS_OP_DIR_CLOSE) {
      fs_dir_finish_op(req, d, fs_dir_closed_error(js));
      return;
    }
    if (req->op_type == FS_OP_DIR_ITER_RETURN) req->op_type = FS_OP_DIR_ITER_CLOSE;

    uv_dir_t *handle = d->dir;
    d->dir = NULL;
    fs_dir_release(d);

    int rc = handle ? uv_fs_closedir(js->loop, &req->uv_req, handle, on_dir_op_closed) : 0;
    if (!handle || rc < 0) fs_dir_after_close(req, d, rc);
    return;
  }

  if (d->closed) {
    fs_dir_settle_read(req, d, fs_dir_closed_error(js));
    return;
  }

  if (d->pos < d->count) {
    fs_dir_settle_read(req, d, fs_dir_take_entry(js, req->owner, d));
    return;
  }

  int rc = 0;
  if (!d->dir) {
    char *next = fs_dir_pop_pending(d);
    if (!next) {
      fs_dir_settle_read(req, d, Ant_Value_Null);
      return;
    }
    free(req->path);
    req->path = next;
    rc = uv_fs_opendir(js->loop, &req->uv_req, req->path, on_dir_op_opened);
    if (rc < 0) fs_dir_settle_read(req, d, fs_mk_uv_error(js, rc, "opendir", req->path, NULL));
    return;
  }

  d->dir->dirents = d->dirents;
  d->dir->nentries = d->nentries;
  rc = uv_fs_readdir(js->loop, &req->uv_req, d->dir, on_dir_op_read);
  if (rc < 0) fs_dir_settle_read(req, d, fs_mk_uv_error(js, rc, "readdir", fs_dir_current_path(d), NULL));
}

static ant_value_t fs_dir_enqueue(
  ant_t *js, ant_value_t dir_obj, fs_dir_t *d,
  fs_op_type_t op_type, ant_value_t stash
) {
  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) return Ant_Error_CreateOutOfMemory(js);

  req->uv_req.loop = js->loop;
  req->op_type = op_type;
  req->promise = js_mkpromise(js);
  req->owner = dir_obj;
  req->target_buffer = stash;
  req->uv_req.data = req;

  Ant_List_Insert(&js->fs_requests, req);
  ant_value_t promise = req->promise;

  if (d->ops_tail) d->ops_tail->dir_next = req;
  else d->ops_head = req;
  d->ops_tail = req;

  if (d->ops_head == req) fs_dir_run_ops(d);
  return promise;
}

static ant_value_t builtin_fs_dir_readSync(ant_params_t) {
  ant_value_t err = Ant_Value_Undefined;
  fs_dir_t *d = fs_dir_sync_data(js, call_this, &err);
  if (!d) return err;
  return fs_dir_read_sync(js, call_this, d);
}

static ant_value_t builtin_fs_dir_read(ant_params_t) {
  ant_value_t err = Ant_Value_Undefined;
  fs_dir_t *d = fs_dir_data(js, call_this, &err);
  if (!d) return fs_rejected_promise(js, err);
  if (d->closed && !d->ops_head) return fs_rejected_promise(js, fs_dir_closed_error(js));
  return fs_dir_enqueue(js, call_this, d, FS_OP_DIR_READ, Ant_Value_Undefined);
}

static ant_value_t builtin_fs_dir_closeSync(ant_params_t) {
  ant_value_t err = Ant_Value_Undefined;
  fs_dir_t *d = fs_dir_sync_data(js, call_this, &err);
  if (!d) return err;

  int rc = fs_dir_release(d);
  if (rc < 0) return fs_mk_uv_error(js, rc, "closedir", d->path, NULL);
  return Ant_Value_Undefined;
}

static ant_value_t builtin_fs_dir_close(ant_params_t) {
  ant_value_t err = Ant_Value_Undefined;
  fs_dir_t *d = fs_dir_data(js, call_this, &err);
  if (!d) return fs_rejected_promise(js, err);
  if (d->closed && !d->ops_head) return fs_rejected_promise(js, fs_dir_closed_error(js));
  return fs_dir_enqueue(js, call_this, d, FS_OP_DIR_CLOSE, Ant_Value_Undefined);
}

static ant_value_t builtin_fs_dir_dispose(ant_params_t) {
  fs_dir_t *d = (fs_dir_t *)js_get_native(call_this, FS_DIR_NATIVE_TAG);
  if (!d || d->closed) return Ant_Value_Undefined;
  return builtin_fs_dir_closeSync(js, args, nargs, call_new_target, call_this, call_func);
}

static ant_value_t builtin_fs_dir_asyncDispose(ant_params_t) {
  fs_dir_t *d = (fs_dir_t *)js_get_native(call_this, FS_DIR_NATIVE_TAG);
  if (!d || d->closed) return fs_resolved_promise(js, Ant_Value_Undefined);
  return fs_dir_enqueue(js, call_this, d, FS_OP_DIR_CLOSE, Ant_Value_Undefined);
}

static ant_value_t fs_dir_iter_next(ant_params_t) {
  ant_value_t dir_obj = js_func_data(call_func);
  ant_value_t err = Ant_Value_Undefined;

  fs_dir_t *d = fs_dir_data(js, dir_obj, &err);
  if (!d) return fs_rejected_promise(js, err);
  if (d->closed && !d->ops_head) return fs_rejected_promise(js, fs_dir_closed_error(js));

  return fs_dir_enqueue(js, dir_obj, d, FS_OP_DIR_ITER_NEXT, Ant_Value_Undefined);
}

static ant_value_t fs_dir_iter_return(ant_params_t) {
  ant_value_t dir_obj = js_func_data(call_func);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;

  fs_dir_t *d = (fs_dir_t *)js_get_native(dir_obj, FS_DIR_NATIVE_TAG);
  GC_ROOT_SAVE(root_mark, js);
  
  ant_value_t done = Ant_Iterator_CreateResult(js, value, true);
  GC_ROOT_PIN(js, done);

  ant_value_t promise = (!d || (d->closed && !d->ops_head))
    ? fs_resolved_promise(js, done)
    : fs_dir_enqueue(js, dir_obj, d, FS_OP_DIR_ITER_RETURN, done);
  
  GC_ROOT_RESTORE(js, root_mark);
  return promise;
}

static ant_value_t builtin_fs_dir_asyncIterator(ant_params_t) {
  if (!js_get_native(call_this, FS_DIR_NATIVE_TAG))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Value of \"this\" must be of type Dir");

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t iter = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, iter);

  js_set_proto_init(iter, js->sym.async_iterator_proto);
  js_set(js, iter, "next", js_heavy_mkfun(js, fs_dir_iter_next, call_this));
  js_set(js, iter, "return", js_heavy_mkfun(js, fs_dir_iter_return, call_this));

  GC_ROOT_RESTORE(js, root_mark);
  return iter;
}

static void fs_init_dir_proto(ant_t *js) {
  if (is_object_type(js->builtins.dir_proto)) return;
  ant_value_t proto = js->builtins.dir_proto = Ant_Object_CreateBare(js);

  js_set(js, proto, "read", fs_make_callback_wrapper(js, Ant_Function_Create(builtin_fs_dir_read), false, "read", 1));
  js_set(js, proto, "readSync", Ant_Function_Create(builtin_fs_dir_readSync));
  js_set(js, proto, "close", fs_make_callback_wrapper(js, Ant_Function_Create(builtin_fs_dir_close), false, "close", 1));
  js_set(js, proto, "closeSync", Ant_Function_Create(builtin_fs_dir_closeSync));

  js_set_sym(js, proto, js->sym.asyncIterator_sym, Ant_Function_Create(builtin_fs_dir_asyncIterator));
  js_set_sym(js, proto, js->sym.dispose_sym, Ant_Function_Create(builtin_fs_dir_dispose));
  js_set_sym(js, proto, js->sym.asyncDispose_sym, Ant_Function_Create(builtin_fs_dir_asyncDispose));
  js_set_tostringtag(js, proto, js_mkstr(js, "Dir", 3));
}

typedef struct {
  ant_value_t path_value;
  char *path;
  size_t nentries;
  bool buffer_encoding;
  bool recursive;
} fs_opendir_options_t;

static ant_value_t fs_parse_opendir_args(
  ant_native_params_t,
  const char *fn_name, fs_opendir_options_t *out
) {
  memset(out, 0, sizeof(*out));
  out->nentries = 32;

  if (nargs < 1) return js_mkerr(js, "%s() requires a path argument", fn_name);
  ant_value_t original_path = args[0];

  args[0] = fs_coerce_path(js, args[0]);
  if (is_err(args[0])) return args[0];
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "%s() path must be a string", fn_name);

  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;
  if (is_object_type(options)) {
    ant_value_t size_val = js_get(js, options, "bufferSize");
    if (is_err(size_val)) return size_val;
    if (vtype(size_val) != kTypeUndefined) {
      double size = vtype(size_val) == kTypeNumber ? Ant_Value_AsNumberUnchecked(size_val) : 0;
      if (!(size >= 1 && size <= 4294967295.0) || size != (double)(size_t)size) return js_mkerr_typed(
        js, JS_ERR_RANGE,
        "The value of \"options.bufferSize\" is out of range. It must be >= 1 && <= 4294967295. Received %g", size
      );
      out->nentries = (size_t)size;
    }

    ant_value_t recursive = js_get(js, options, "recursive");
    if (is_err(recursive)) return recursive;
    out->recursive = js_truthy(js, recursive);
  }

  size_t path_len = 0;
  const char *path = js_getstr(js, args[0], &path_len);
  if (!path) return js_mkerr(js, "Failed to get path string");

  out->path = strndup(path, path_len);
  if (!out->path) return Ant_Error_CreateOutOfMemory(js);

  out->buffer_encoding = fs_buffer_encoding(js, options);
  out->path_value = fs_parent_path_value(original_path, args[0]);

  return Ant_Value_Undefined;
}

static ant_value_t fs_make_dir(ant_t *js, uv_dir_t *handle, fs_opendir_options_t *opts) {
  fs_dir_t *d = calloc(1, sizeof(fs_dir_t));
  if (d) {
    d->dirents = calloc(opts->nentries, sizeof(uv_dirent_t));
    d->entries = calloc(opts->nentries, sizeof(fs_dir_entry_t));
  }

  if (!d || !d->dirents || !d->entries) {
    if (d) { free(d->dirents); free(d->entries); }
    free(d);
    uv_fs_t req;
    uv_fs_closedir(NULL, &req, handle, NULL);
    uv_fs_req_cleanup(&req);
    free(opts->path);
    return Ant_Error_CreateOutOfMemory(js);
  }

  d->dir = handle;
  d->path = opts->path;
  d->nentries = opts->nentries;
  d->buffer_encoding = opts->buffer_encoding;
  d->recursive = opts->recursive;

  fs_init_dir_proto(js);
  GC_ROOT_SAVE(root_mark, js);

  ant_value_t obj = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, obj);

  js_set_proto_init(obj, js->builtins.dir_proto);
  js_set_native(obj, d, FS_DIR_NATIVE_TAG);
  js_set_finalizer(obj, fs_dir_finalize);
  js_set(js, obj, "path", opts->path_value);

  GC_ROOT_RESTORE(js, root_mark);
  return obj;
}

static ant_value_t builtin_fs_opendirSync(ant_params_t) {
  fs_opendir_options_t opts;
  ant_value_t parsed = fs_parse_opendir_args(js, args, nargs, "opendirSync", &opts);
  if (is_err(parsed)) {
    free(opts.path);
    return parsed;
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, opts.path_value);

  uv_fs_t req;
  int rc = uv_fs_opendir(NULL, &req, opts.path, NULL);

  if (rc == UV_EMFILE || rc == UV_ENFILE) {
    uv_fs_req_cleanup(&req);
    gc_run_complete(js);
    rc = uv_fs_opendir(NULL, &req, opts.path, NULL);
  }

  uv_dir_t *handle = rc < 0 ? NULL : (uv_dir_t *)req.ptr;
  uv_fs_req_cleanup(&req);

  ant_value_t result = rc < 0
    ? fs_mk_uv_error(js, rc, "opendir", opts.path, NULL)
    : fs_make_dir(js, handle, &opts);

  if (rc < 0) free(opts.path);
  GC_ROOT_RESTORE(js, root_mark);

  return result;
}

static void on_opendir_complete(uv_fs_t *uv_req) {
  GC_UV_CALLBACK();
  fs_request_t *req = (fs_request_t *)uv_req->data;
  ant_t *js = fs_req_isolate(req);
  int rc = (int)uv_req->result;
  uv_dir_t *handle = rc < 0 ? NULL : (uv_dir_t *)uv_req->ptr;
  uv_fs_req_cleanup(uv_req);

  if ((rc == UV_EMFILE || rc == UV_ENFILE) && !req->retried) {
    req->retried = true;
    gc_run_complete(js);
    if (uv_fs_opendir(js->loop, &req->uv_req, req->path, on_opendir_complete) == 0) return;
  }

  ant_value_t result;
  if (rc < 0) result = fs_mk_uv_error(js, rc, "opendir", req->path, NULL);
  else {
    fs_opendir_options_t opts = {
      .path_value = is_object_type(req->owner) ? req->owner : js_mkstr(js, req->path, strlen(req->path)),
      .path = req->path,
      .nentries = req->data_len,
      .buffer_encoding = req->buffer_encoding,
      .recursive = req->recursive,
    };
    GC_ROOT_SAVE(root_mark, js);
    GC_ROOT_PIN(js, opts.path_value);
    req->path = NULL;
    result = fs_make_dir(js, handle, &opts);
    GC_ROOT_RESTORE(js, root_mark);
  }

  if (is_err(result)) js_reject_promise(js, req->promise, js_take_thrown(js, result));
  else js_resolve_promise(js, req->promise, result);

  req->completed = 1;
  Ant_List_Remove(req);
  free_fs_request(req);
}

static ant_value_t builtin_fs_opendir(ant_params_t) {
  fs_opendir_options_t opts;
  ant_value_t parsed = fs_parse_opendir_args(js, args, nargs, "opendir", &opts);
  if (is_err(parsed)) {
    free(opts.path);
    return fs_rejected_promise(js, parsed);
  }

  fs_request_t *req = calloc(1, sizeof(fs_request_t));
  if (!req) {
    free(opts.path);
    return Ant_Error_CreateOutOfMemory(js);
  }

  req->uv_req.loop = js->loop;
  req->op_type = FS_OP_OPENDIR;
  req->promise = js_mkpromise(js);
  req->path = opts.path;
  req->owner = is_object_type(opts.path_value) ? opts.path_value : Ant_Value_Undefined;
  req->data_len = opts.nentries;
  req->buffer_encoding = opts.buffer_encoding;
  req->recursive = opts.recursive;
  req->uv_req.data = req;

  ant_value_t promise = req->promise;
  Ant_List_Insert(&js->fs_requests, req);

  int rc = uv_fs_opendir(js->loop, &req->uv_req, req->path, on_opendir_complete);
  if (rc < 0) {
    fs_request_fail(req, rc);
    req->completed = 1;
    complete_request(req);
  }

  return promise;
}

typedef struct {
  const char *name;
  ant_cfunc_t promise_fn;
  ant_cfunc_t callback_fn;
  uint8_t promise_length;
  uint8_t callback_length;
  bool exists_style;
} fs_wrapped_method_t;

static const fs_wrapped_method_t fs_wrapped_methods[] = {
  { "appendFile", builtin_fs_appendFile,      builtin_fs_appendFile, 3, 4, false },
  { "cp",         builtin_fs_cp,              builtin_fs_cp,         3, 4, false },
  { "copyFile",   builtin_fs_copyFile,        builtin_fs_copyFile,   3, 4, false },
  { "readFile",   builtin_fs_readFile,        builtin_fs_readFile,   2, 3, false },
  { "open",       builtin_fs_open_filehandle, builtin_fs_open_fd,    3, 4, false },
  { "close",      builtin_fs_close_fd,        builtin_fs_close_fd,   1, 1, false },
  { "writeFile",  builtin_fs_writeFile,       builtin_fs_writeFile,  3, 4, false },
  { "write",      builtin_fs_write_fd,        builtin_fs_write_fd,   5, 6, false },
  { "writev",     builtin_fs_writev_fd,       builtin_fs_writev_fd,  3, 4, false },
  { "rename",     builtin_fs_rename,          builtin_fs_rename,     2, 3, false },
  { "rm",         builtin_fs_rm,              builtin_fs_rm,         2, 3, false },
  { "unlink",     builtin_fs_unlink,          builtin_fs_unlink,     1, 2, false },
  { "mkdir",      builtin_fs_mkdir,           builtin_fs_mkdir,      2, 3, false },
  { "mkdtemp",    builtin_fs_mkdtemp,         builtin_fs_mkdtemp,    2, 3, false },
  { "rmdir",      builtin_fs_rmdir,           builtin_fs_rmdir,      2, 3, false },
  { "stat",       builtin_fs_stat,            builtin_fs_stat,       1, 1, false },
  { "lstat",      builtin_fs_lstat,           builtin_fs_lstat,      1, 1, false },
  { "fstat",      builtin_fs_fstat,           builtin_fs_fstat,      1, 1, false },
  { "utimes",     builtin_fs_utimes,          builtin_fs_utimes,     3, 4, false },
  { "futimes",    builtin_fs_futimes,         builtin_fs_futimes,    3, 4, false },
  { "exists",     builtin_fs_exists,          builtin_fs_exists,     1, 2, true  },
  { "access",     builtin_fs_access,          builtin_fs_access,     1, 3, false },
  { "chmod",      builtin_fs_chmod,           builtin_fs_chmod,      2, 3, false },
  { "readdir",    builtin_fs_readdir,         builtin_fs_readdir,    2, 3, false },
  { "realpath",   builtin_fs_realpath,        builtin_fs_realpath,   2, 3, false },
  { "readlink",   builtin_fs_readlink,        builtin_fs_readlink,   2, 3, false },
  { "symlink",    builtin_fs_symlink,         builtin_fs_symlink,    3, 4, false },
  { "link",       builtin_fs_link,            builtin_fs_link,       2, 3, false },
  { "opendir",    builtin_fs_opendir,         builtin_fs_opendir,    3, 3, false },
};

static void fs_set_promise_methods(ant_t *js, ant_value_t lib) {
  for (size_t i = 0; i < countof(fs_wrapped_methods); i++) {
    const fs_wrapped_method_t *m = &fs_wrapped_methods[i];
    js_set(js, lib, m->name, fs_make_promise_wrapper(js, js_mkfun_dyn(m->promise_fn), m->name, m->promise_length));
  }
}

static void fs_set_callback_compatible_methods(ant_t *js, ant_value_t lib) {
  for (size_t i = 0; i < countof(fs_wrapped_methods); i++) {
    const fs_wrapped_method_t *m = &fs_wrapped_methods[i];
    js_set(js, lib, m->name, fs_make_callback_wrapper(js, js_mkfun_dyn(m->callback_fn), m->exists_style, m->name, m->callback_length));
  }

  ant_value_t realpath = js_get(js, lib, "realpath");
  js_set(js, realpath, "native", realpath);
}

ant_value_t fs_make_constants(ant_t *js) {
  ant_value_t constants = Ant_Object_Create(js);
  js_set(js, constants, "F_OK", Ant_Value_FromNumber(F_OK));
  js_set(js, constants, "R_OK", Ant_Value_FromNumber(R_OK));
  js_set(js, constants, "W_OK", Ant_Value_FromNumber(W_OK));
  js_set(js, constants, "X_OK", Ant_Value_FromNumber(X_OK));
  js_set(js, constants, "COPYFILE_EXCL", Ant_Value_FromNumber(UV_FS_COPYFILE_EXCL));
  js_set(js, constants, "COPYFILE_FICLONE", Ant_Value_FromNumber(UV_FS_COPYFILE_FICLONE));
  js_set(js, constants, "COPYFILE_FICLONE_FORCE", Ant_Value_FromNumber(UV_FS_COPYFILE_FICLONE_FORCE));
  js_set(js, constants, "O_RDONLY", Ant_Value_FromNumber(O_RDONLY));
  js_set(js, constants, "O_WRONLY", Ant_Value_FromNumber(O_WRONLY));
  js_set(js, constants, "O_RDWR", Ant_Value_FromNumber(O_RDWR));
  js_set(js, constants, "O_CREAT", Ant_Value_FromNumber(O_CREAT));
  js_set(js, constants, "O_EXCL", Ant_Value_FromNumber(O_EXCL));
#ifdef O_NOCTTY
  js_set(js, constants, "O_NOCTTY", Ant_Value_FromNumber(O_NOCTTY));
#else
  js_set(js, constants, "O_NOCTTY", Ant_Value_FromNumber(0));
#endif
  js_set(js, constants, "O_TRUNC", Ant_Value_FromNumber(O_TRUNC));
  js_set(js, constants, "O_APPEND", Ant_Value_FromNumber(O_APPEND));
#ifdef O_SYNC
  js_set(js, constants, "O_SYNC", Ant_Value_FromNumber(O_SYNC));
#else
  js_set(js, constants, "O_SYNC", Ant_Value_FromNumber(0));
#endif
#ifdef O_SYMLINK
  js_set(js, constants, "O_SYMLINK", Ant_Value_FromNumber(O_SYMLINK));
#endif
#ifdef O_NOFOLLOW
  js_set(js, constants, "O_NOFOLLOW", Ant_Value_FromNumber(O_NOFOLLOW));
#endif
#ifdef S_IFMT
  js_set(js, constants, "S_IFMT", Ant_Value_FromNumber(S_IFMT));
#endif
#ifdef S_IFREG
  js_set(js, constants, "S_IFREG", Ant_Value_FromNumber(S_IFREG));
#endif
#ifdef S_IFDIR
  js_set(js, constants, "S_IFDIR", Ant_Value_FromNumber(S_IFDIR));
#endif
#ifdef S_IFLNK
  js_set(js, constants, "S_IFLNK", Ant_Value_FromNumber(S_IFLNK));
#endif
  return constants;
}

static ant_value_t builtin_fs_promises_getter(ant_params_t) {
  ant_value_t cached = js_get_slot(call_func, SLOT_DATA);
  if (is_object_type(cached)) return cached;
  ant_value_t promises = fs_promises_library(js);
  js_set_slot_wb(js, call_func, SLOT_DATA, promises);
  return promises;
}

ant_value_t fs_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  ant_value_t realpath_sync = Ant_Function_CreateWithData(js, builtin_fs_realpathSync, "realpathSync", 2, Ant_Value_Undefined);
  
  fs_set_callback_compatible_methods(js, lib);
  fs_init_watch_constructors(js);
  fs_init_stream_constructors(js);

  js_set(js, lib, "read", Ant_Function_CreateWithArity(builtin_fs_read_fd, 6));
  js_set(js, lib, "readFileSync", Ant_Function_CreateWithArity(builtin_fs_readFileSync, 2));
  js_set(js, lib, "readSync", Ant_Function_CreateWithArity(builtin_fs_readSync, 5));
  js_set(js, lib, "fsync", Ant_Function_CreateWithArity(builtin_fs_fsync, 2));
  js_set(js, lib, "stream", Ant_Function_Create(builtin_fs_stream));
  #define FS_STREAM(Name, ...) js_set(js, lib, "create" #Name "Stream", Ant_Function_CreateWithArity(builtin_fs_create##Name##Stream, 2));
  #include "fs/streams.h"
  js_set(js, lib, "openSync", Ant_Function_CreateWithArity(builtin_fs_openSync, 3));
  js_set(js, lib, "closeSync", Ant_Function_CreateWithArity(builtin_fs_closeSync, 1));
  js_set(js, lib, "writeFileSync", Ant_Function_CreateWithArity(builtin_fs_writeFileSync, 3));
  js_set(js, lib, "writeSync", Ant_Function_CreateWithArity(builtin_fs_writeSync, 5));
  js_set(js, lib, "writevSync", Ant_Function_CreateWithArity(builtin_fs_writevSync, 3));
  js_set(js, lib, "appendFileSync", Ant_Function_CreateWithArity(builtin_fs_appendFileSync, 3));
  js_set(js, lib, "cpSync", Ant_Function_CreateWithArity(builtin_fs_cpSync, 3));
  js_set(js, lib, "copyFileSync", Ant_Function_CreateWithArity(builtin_fs_copyFileSync, 3));
  js_set(js, lib, "renameSync", Ant_Function_CreateWithArity(builtin_fs_renameSync, 2));
  js_set(js, lib, "rmSync", Ant_Function_CreateWithArity(builtin_fs_rmSync, 2));
  js_set(js, lib, "unlinkSync", Ant_Function_CreateWithArity(builtin_fs_unlinkSync, 1));
  js_set(js, lib, "mkdirSync", Ant_Function_CreateWithArity(builtin_fs_mkdirSync, 2));
  js_set(js, lib, "mkdtempSync", Ant_Function_CreateWithArity(builtin_fs_mkdtempSync, 2));
  js_set(js, lib, "rmdirSync", Ant_Function_CreateWithArity(builtin_fs_rmdirSync, 2));
  js_set(js, lib, "statSync", Ant_Function_CreateWithArity(builtin_fs_statSync, 1));
  js_set(js, lib, "lstatSync", Ant_Function_CreateWithArity(builtin_fs_lstatSync, 1));
  js_set(js, lib, "fstatSync", Ant_Function_CreateWithArity(builtin_fs_fstatSync, 1));
  js_set(js, lib, "fsyncSync", Ant_Function_CreateWithArity(builtin_fs_fsyncSync, 1));
  js_set(js, lib, "utimesSync", Ant_Function_CreateWithArity(builtin_fs_utimesSync, 3));
  js_set(js, lib, "futimesSync", Ant_Function_CreateWithArity(builtin_fs_futimesSync, 3));
  js_set(js, lib, "truncateSync", Ant_Function_CreateWithArity(builtin_fs_truncateSync, 2));
  js_set(js, lib, "ftruncateSync", Ant_Function_CreateWithArity(builtin_fs_ftruncateSync, 1));
  js_set(js, lib, "existsSync", Ant_Function_CreateWithArity(builtin_fs_existsSync, 1));
  js_set(js, lib, "accessSync", Ant_Function_CreateWithArity(builtin_fs_accessSync, 2));
  js_set(js, lib, "chmodSync", Ant_Function_CreateWithArity(builtin_fs_chmodSync, 2));
  js_set(js, lib, "readdirSync", Ant_Function_CreateWithArity(builtin_fs_readdirSync, 2));
  js_set(js, lib, "realpathSync", realpath_sync);
  js_set(js, lib, "readlinkSync", Ant_Function_CreateWithArity(builtin_fs_readlinkSync, 2));
  js_set(js, lib, "symlinkSync", Ant_Function_CreateWithArity(builtin_fs_symlinkSync, 3));
  js_set(js, lib, "linkSync", Ant_Function_CreateWithArity(builtin_fs_linkSync, 2));
  js_set(js, lib, "opendirSync", Ant_Function_CreateWithArity(builtin_fs_opendirSync, 2));
  js_set(js, lib, "glob", Ant_Function_CreateWithArity(builtin_fs_glob, 3));
  js_set(js, lib, "globSync", Ant_Function_CreateWithArity(builtin_fs_globSync, 2));
  js_set(js, lib, "watch", Ant_Function_CreateWithArity(builtin_fs_watch, 3));
  js_set(js, lib, "watchFile", Ant_Function_CreateWithArity(builtin_fs_watchFile, 3));
  js_set(js, lib, "unwatchFile", Ant_Function_CreateWithArity(builtin_fs_unwatchFile, 2));
  js_set(js, lib, "FSWatcher", js->builtins.fswatcher_ctor);
  #define FS_STREAM(Name, name, ...) js_set(js, lib, #Name "Stream", js->builtins.name##stream_ctor);
  #include "fs/streams.h"
  js_set(js, lib, "Stats", js->builtins.stats_ctor);
  js_set(js, lib, "Dirent", js->builtins.dirent_ctor);
  js_set(js, realpath_sync, "native", realpath_sync);
  
  js_set_getter_desc(
    js, lib,
    "promises", 8,
    js_heavy_mkfun(js, builtin_fs_promises_getter, Ant_Value_Undefined),
    JS_DESC_E | JS_DESC_C
  );
  
  js_set(js, lib, "constants", fs_make_constants(js));
  js_set_tostringtag(js, lib, js_mkstr(js, "fs", 2));
  
  return lib;
}

ant_value_t fs_promises_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);

  fs_set_promise_methods(js, lib);
  js_set(js, lib, "glob", Ant_Function_CreateWithArity(builtin_fs_promises_glob, 2));
  js_set(js, lib, "constants", fs_make_constants(js));

  js_set_tostringtag(js, lib, js_mkstr(js, "fs/promises", 11));
  return lib;
}

ant_value_t fs_constants_library(ant_t *js) {
  ant_value_t constants = fs_make_constants(js);
  js_set(js, constants, "default", constants);
  js_set_slot_wb(js, constants, SLOT_DEFAULT, constants);
  js_set_tostringtag(js, constants, js_mkstr(js, "constants", 9));
  return constants;
}

int has_pending_fs_ops(ant_t *js) {
  return js->fs_requests != NULL;
}

void gc_mark_fs(ant_t *js, gc_mark_fn mark) {
  for (fs_request_t *req = js->fs_requests; req; req = req->next) {
    mark(js, req->promise);
    if (is_object_type(req->target_buffer)) mark(js, req->target_buffer);
    if (is_object_type(req->owner))         mark(js, req->owner);
    if (is_callable(req->callback_fn))      mark(js, req->callback_fn);
    if (is_object_type(req->signal))        mark(js, req->signal);
    if (is_object_type(req->stream_error))  mark(js, req->stream_error);
  }

  for (fs_watcher_t *watcher = js->fs_watchers; watcher; watcher = watcher->next) {
    if (vtype(watcher->obj) == kTypeObject) mark(js, watcher->obj);
    if (vtype(watcher->callback) != kTypeUndefined) mark(js, watcher->callback);
  }
}
