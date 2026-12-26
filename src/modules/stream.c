// TODO: split into multiple files!

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ptr.h"
#include "ant.h"
#include "gc.h"
#include "keys.h"
#include "cfunc.h"
#include "tokens.h"
#include "errors.h"
#include "protectors.h"
#include "descriptors.h"
#include "internal.h"
#include "silver/call.h"
#include "esm/loader.h"
#include "gc/modules.h"
#include "gc/roots.h"

#include "modules/async_context.h"
#include "modules/blob.h"
#include "modules/abort.h"
#include "modules/assert.h"
#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/process.h"
#include "modules/stream.h"
#include "modules/iterator.h"
#include "modules/domexception.h"
#include "modules/string_decoder.h"
#include "streams/readable.h"
#include "streams/writable.h"

static constexpr uint32_t STREAM_OP_TAG = Ant_NativeTag("STRO");
static constexpr uint32_t STREAM_NATIVE_TAG = Ant_NativeTag("STRM");
static constexpr uint32_t STREAM_READABLE_STATE_TAG = Ant_NativeTag("STRR");
static constexpr uint32_t STREAM_WRITABLE_STATE_TAG = Ant_NativeTag("STRW");

typedef struct {
  ant_value_t chunk;
  ant_value_t encoding;
  ant_value_t callback;
  double size;
} stream_write_entry_t;

#define STREAM_OP(name, ...) typedef struct { ant_value_t __VA_ARGS__; } stream_##name##_op_t;
#include "stream/ops.h"

typedef union {
#define STREAM_OP(name, ...) stream_##name##_op_t name;
#include "stream/ops.h"
} stream_op_fields_t;

static constexpr int STREAM_OP_VALUES = sizeof(stream_op_fields_t) / sizeof(ant_value_t);

typedef enum : uint8_t {
#define STREAM_OP(name, ...) STREAM_OP_KIND_##name,
#include "stream/ops.h"
  STREAM_OP_KIND_COUNT,
} stream_op_kind_t;

typedef enum {
  STREAM_FROM_VALUE,
  STREAM_FROM_ASYNC,
  STREAM_FROM_SYNC,
  STREAM_FROM_ARRAY,
  STREAM_FROM_READER,
} stream_from_mode_t;

typedef struct {
  ant_get_cache_t write_cache;
  ant_get_cache_t pause_cache;
  ant_get_cache_t resume_cache;
} stream_pipe_extra_t;

typedef struct {
  js_iter_advance_fn advance;
  stream_from_mode_t mode;
  uint32_t index;
} stream_from_extra_t;

typedef struct {
  ant_get_cache_t read_cache;
  void *priv;
  ant_offset_t head;
} stream_iter_extra_t;

static const uint8_t stream_op_value_counts[STREAM_OP_KIND_COUNT] = {
#define STREAM_OP(name, ...) sizeof(stream_##name##_op_t) / sizeof(ant_value_t),
#include "stream/ops.h"
};

static const uint8_t stream_op_extra_sizes[STREAM_OP_KIND_COUNT] = {
  [STREAM_OP_KIND_pipe] = sizeof(stream_pipe_extra_t),
  [STREAM_OP_KIND_from] = sizeof(stream_from_extra_t),
  [STREAM_OP_KIND_iter] = sizeof(stream_iter_extra_t),
};

typedef struct {
  ant_object_t *holder;
  stream_op_kind_t kind;

  bool called: 1;
  bool pipe_end_dest: 1;
  bool pipe_cleaned: 1;
  bool web_closed: 1;
  bool from_reading: 1;
  bool iter_has_error: 1;
  bool iter_finished: 1;
  bool iter_draining: 1;
  bool iter_detached: 1;
  bool iter_ended: 1;
  bool iter_keep_open: 1;
  bool writer_closed: 1;
  bool settle_fixed: 1;
  bool duplex_reading: 1;
  bool duplex_closed: 1;
  bool gen_buffered: 1;
  bool gen_final: 1;
  bool gen_ended: 1;
  bool gen_aborted: 1;
  bool finished_readable: 1;
  bool finished_writable: 1;

  union {
    ant_value_t values[STREAM_OP_VALUES];
#define STREAM_OP(name, ...) stream_##name##_op_t name;
#include "stream/ops.h"
  };
} stream_op_t;

#define stream_op_new(js, name, holder_out) stream_op_alloc(js, STREAM_OP_KIND_##name, holder_out)
#define stream_op_extra(op, name) ((stream_##name##_extra_t *)(&(op)->name + 1))

typedef enum {
  STREAM_WRITE_THROWN = -1,
  STREAM_WRITE_PENDING = 0,
  STREAM_WRITE_COMPLETE = 1,
} stream_write_status_t;

typedef enum {
#define STREAM_METHOD(id, name) STREAM_METHOD_##id,
#include "stream/methods.h"
  STREAM_METHOD_COUNT
} stream_method_t;

static const struct { const char *name; size_t len; } stream_method_keys[] = {
#define STREAM_METHOD(id, name) { name, sizeof(name) - 1 },
#include "stream/methods.h"
};

typedef enum {
  STREAM_TRI_NULL = -1,
  STREAM_TRI_FALSE = 0,
  STREAM_TRI_TRUE = 1,
} stream_tristate_t;

typedef struct {
  ant_value_t value;
  double size;
} stream_chunk_t;

typedef struct {
  stream_chunk_t *chunks;
  ant_value_t decoder;
  ant_value_t encoding;
  ant_value_t default_encoding;
  ant_value_t errored;
  double length;
  double high_water_mark;
  uint32_t chunk_head;
  uint32_t chunk_count;
  uint32_t chunk_cap;
  size_t head_offset;
  stream_tristate_t flowing;
  stream_tristate_t paused;
  bool object_mode;
  bool auto_destroy;
  bool ended;
  bool end_emitted;
  bool end_scheduled;
  bool readable_listening;
  bool need_readable;
  bool emitted_readable;
  bool resume_scheduled;
  bool reading_more;
  bool data_emitted;
  bool reading;
  bool sync;
  bool in_read;
} stream_readable_state_t;

typedef struct {
  stream_write_entry_t *queue;
  ant_value_t errored;
  ant_value_t onwrite;
  ant_value_t write_callback;
  ant_value_t end_callback;
  ant_value_t default_encoding;
  double length;
  double corked;
  double high_water_mark;
  double write_size;
  uint32_t queue_head;
  uint32_t queue_len;
  uint32_t queue_cap;
  uint32_t write_seq;
  uint32_t write_done_seq;
  bool object_mode;
  bool auto_destroy;
  bool ended;
  bool finished;
  bool need_drain;
  bool write_pending;
  bool writing;
  bool pending_final;
  bool final_started;
  bool draining;
  bool sync;
  bool decode_strings;
} stream_writable_state_t;

typedef struct {
  ant_object_t *obj;
  ant_value_t self;
  stream_readable_state_t readable;
  stream_writable_state_t writable;
  ant_value_t pipes;
  ant_value_t destroy_error;
  ant_value_t readable_state_obj;
  ant_value_t writable_state_obj;
  ant_value_t transform_done;
  ant_value_t transform_callback;
  ant_value_t from_read;
  ant_value_t from_state;
  ant_value_t raw_reader;
  void *iter_waiter;
  void *attached_state;
  stream_finalize_fn attached_state_finalize;
  stream_end_fn end_hook;
  ant_get_cache_t methods[STREAM_METHOD_COUNT];
  eventemitter_ref_t data_event;
  eventemitter_ref_t readable_event;
  alignas(max_align_t) unsigned char inline_state[STREAM_INLINE_STATE_SIZE];
  bool has_readable;
  bool has_writable;
  bool is_readable;
  bool destroyed;
  bool paused;
  bool emit_close;
  bool error_emitted;
  bool close_emitted;
  bool closed;
  bool constructing;
  bool destroy_pending;
  bool transform_pending;
  bool transform_parked;
  bool raw_paused;
} stream_private_state_t;

typedef enum {
  STREAM_FIELD_BOOL,
  STREAM_FIELD_NUM,
  STREAM_FIELD_VALUE,
  STREAM_FIELD_BUFFER,
  STREAM_FIELD_TRI,
} stream_field_kind_t;

typedef enum {
  STREAM_ON_STREAM,
  STREAM_ON_ENDPOINT,
  STREAM_ON_READABLE,
  STREAM_ON_WRITABLE,
  STREAM_ON_READABLE_STATE,
  STREAM_ON_WRITABLE_STATE,
} stream_field_target_t;

typedef struct {
  const char *name;
  stream_field_target_t target;
  stream_field_kind_t kind;
  size_t offset;
  bool readonly;
} stream_field_t;

#define STREAM_FIELD(target, name, kind, field, readonly) \
  { name, STREAM_ON_##target, STREAM_FIELD_##kind, offsetof(stream_private_state_t, field), readonly }

static const stream_field_t stream_fields[] = {
  STREAM_FIELD(STREAM,         "destroyed",             BOOL,   destroyed,                   false),
  STREAM_FIELD(STREAM,         "readable",              BOOL,   is_readable,                 false),
  STREAM_FIELD(ENDPOINT,       "closed",                BOOL,   closed,                      true),
  STREAM_FIELD(READABLE,       "readableEnded",         BOOL,   readable.end_emitted,        true),
  STREAM_FIELD(READABLE,       "readableHighWaterMark", NUM,    readable.high_water_mark,    true),
  STREAM_FIELD(READABLE,       "readableLength",        NUM,    readable.length,             true),
  STREAM_FIELD(READABLE,       "readableObjectMode",    BOOL,   readable.object_mode,        true),
  STREAM_FIELD(READABLE,       "readableFlowing",       TRI,    readable.flowing,            false),
  STREAM_FIELD(READABLE,       "readableEncoding",      VALUE,  readable.encoding,           true),
  STREAM_FIELD(READABLE,       "readableDidRead",       BOOL,   readable.data_emitted,       true),
  STREAM_FIELD(READABLE,       "errored",               VALUE,  readable.errored,            true),
  STREAM_FIELD(WRITABLE,       "writableEnded",         BOOL,   writable.ended,              true),
  STREAM_FIELD(WRITABLE,       "writableFinished",      BOOL,   writable.finished,           true),
  STREAM_FIELD(WRITABLE,       "writableHighWaterMark", NUM,    writable.high_water_mark,    true),
  STREAM_FIELD(WRITABLE,       "writableLength",        NUM,    writable.length,             true),
  STREAM_FIELD(WRITABLE,       "writableObjectMode",    BOOL,   writable.object_mode,        true),
  STREAM_FIELD(WRITABLE,       "writableNeedDrain",     BOOL,   writable.need_drain,         true),
  STREAM_FIELD(WRITABLE,       "writableCorked",        NUM,    writable.corked,             true),
  STREAM_FIELD(READABLE_STATE, "objectMode",            BOOL,   readable.object_mode,        false),
  STREAM_FIELD(READABLE_STATE, "highWaterMark",         NUM,    readable.high_water_mark,    false),
  STREAM_FIELD(READABLE_STATE, "buffer",                BUFFER, readable.chunks,             false),
  STREAM_FIELD(READABLE_STATE, "length",                NUM,    readable.length,             false),
  STREAM_FIELD(READABLE_STATE, "flowing",               TRI,    readable.flowing,            false),
  STREAM_FIELD(READABLE_STATE, "ended",                 BOOL,   readable.ended,              false),
  STREAM_FIELD(READABLE_STATE, "endEmitted",            BOOL,   readable.end_emitted,        false),
  STREAM_FIELD(READABLE_STATE, "reading",               BOOL,   readable.reading,            false),
  STREAM_FIELD(READABLE_STATE, "sync",                  BOOL,   readable.sync,               false),
  STREAM_FIELD(READABLE_STATE, "needReadable",          BOOL,   readable.need_readable,      false),
  STREAM_FIELD(READABLE_STATE, "emittedReadable",       BOOL,   readable.emitted_readable,   false),
  STREAM_FIELD(READABLE_STATE, "readableListening",     BOOL,   readable.readable_listening, false),
  STREAM_FIELD(READABLE_STATE, "resumeScheduled",       BOOL,   readable.resume_scheduled,   false),
  STREAM_FIELD(READABLE_STATE, "readingMore",           BOOL,   readable.reading_more,       false),
  STREAM_FIELD(READABLE_STATE, "dataEmitted",           BOOL,   readable.data_emitted,       false),
  STREAM_FIELD(READABLE_STATE, "autoDestroy",           BOOL,   readable.auto_destroy,       false),
  STREAM_FIELD(READABLE_STATE, "emitClose",             BOOL,   emit_close,                  false),
  STREAM_FIELD(READABLE_STATE, "errorEmitted",          BOOL,   error_emitted,               false),
  STREAM_FIELD(READABLE_STATE, "closeEmitted",          BOOL,   close_emitted,               false),
  STREAM_FIELD(READABLE_STATE, "closed",                BOOL,   closed,                      false),
  STREAM_FIELD(READABLE_STATE, "destroyed",             BOOL,   destroyed,                   false),
  STREAM_FIELD(READABLE_STATE, "errored",               VALUE,  readable.errored,            false),
  STREAM_FIELD(READABLE_STATE, "decoder",               VALUE,  readable.decoder,            false),
  STREAM_FIELD(READABLE_STATE, "encoding",              VALUE,  readable.encoding,           false),
  STREAM_FIELD(WRITABLE_STATE, "objectMode",            BOOL,   writable.object_mode,        false),
  STREAM_FIELD(WRITABLE_STATE, "highWaterMark",         NUM,    writable.high_water_mark,    false),
  STREAM_FIELD(WRITABLE_STATE, "length",                NUM,    writable.length,             false),
  STREAM_FIELD(WRITABLE_STATE, "needDrain",             BOOL,   writable.need_drain,         false),
  STREAM_FIELD(WRITABLE_STATE, "ended",                 BOOL,   writable.ended,              false),
  STREAM_FIELD(WRITABLE_STATE, "finished",              BOOL,   writable.finished,           false),
  STREAM_FIELD(WRITABLE_STATE, "autoDestroy",           BOOL,   writable.auto_destroy,       false),
  STREAM_FIELD(WRITABLE_STATE, "destroyed",             BOOL,   destroyed,                   false),
  STREAM_FIELD(WRITABLE_STATE, "closed",                BOOL,   closed,                      false),
  STREAM_FIELD(WRITABLE_STATE, "errored",               VALUE,  writable.errored,            false),
  STREAM_FIELD(WRITABLE_STATE, "defaultEncoding",       VALUE,  writable.default_encoding,   false),
  STREAM_FIELD(WRITABLE_STATE, "decodeStrings",         BOOL,   writable.decode_strings,     false),
  STREAM_FIELD(WRITABLE_STATE, "corked",                NUM,    writable.corked,             false),
};

static bool stream_is_instance(ant_value_t value) {
  return is_object_type(value) && js_check_native_tag(value, STREAM_NATIVE_TAG);
}

static inline stream_private_state_t *stream_private_state(ant_value_t value) {
  return js_get_native(value, STREAM_NATIVE_TAG);
}

static stream_private_state_t *stream_readable_of(ant_value_t value) {
  stream_private_state_t *priv = stream_private_state(value);
  return priv && priv->has_readable ? priv : NULL;
}

static stream_private_state_t *stream_writable_of(ant_value_t value) {
  stream_private_state_t *priv = stream_private_state(value);
  return priv && priv->has_writable ? priv : NULL;
}

static ant_value_t stream_require_this(ant_t *js, ant_value_t value, const char *label) {
  if (!stream_is_instance(value))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid %s", label);
  return value;
}

static inline void stream_store(ant_t *js, stream_private_state_t *priv, ant_value_t *field, ant_value_t value) {
  *field = value;
  gc_write_barrier(js, priv->obj, value);
}

bool stream_is_destroyed(ant_t *js, ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  return priv ? priv->destroyed : js_truthy(js, js_get(js, stream_obj, "destroyed"));
}

static stream_op_t *stream_op_alloc(ant_t *js, stream_op_kind_t kind, ant_value_t *holder_out) {
  uint8_t count = stream_op_value_counts[kind];
  stream_op_t *op = calloc(1, offsetof(stream_op_t, values) + count * sizeof(ant_value_t) + stream_op_extra_sizes[kind]);
  if (!op) return NULL;

  ant_value_t holder = Ant_Object_CreateBare(js);
  if (is_err(holder)) {
    free(op);
    return NULL;
  }

  for (int i = 0; i < count; i++) op->values[i] = Ant_Value_Undefined;
  op->holder = js_obj_ptr(holder);
  op->kind = kind;
  
  js_set_native(holder, op, STREAM_OP_TAG);
  *holder_out = holder;
  
  return op;
}

static inline stream_op_t *stream_op(ant_value_t holder) {
  ant_object_t *obj = js_obj_ptr(holder);
  return obj && obj->native_tag == STREAM_OP_TAG ? obj->native_ptr : NULL;
}

static inline stream_op_t *stream_op_current(ant_t *js, ant_value_t call_func) {
  return stream_op(js_func_data(call_func));
}

static inline ant_value_t stream_op_value(stream_op_t *op) {
  return js_obj_from_ptr(op->holder);
}

static void stream_op_barrier(ant_t *js, stream_op_t *op) {
  for (int i = 0; i < stream_op_value_counts[op->kind]; i++) gc_write_barrier(js, op->holder, op->values[i]);
}

static inline void stream_op_store(ant_t *js, stream_op_t *op, ant_value_t *field, ant_value_t value) {
  *field = value;
  gc_write_barrier(js, op->holder, value);
}

static void stream_next_tick(ant_t *js, ant_cfunc_t fn, int count, ...) {
  ant_value_t args[2];
  va_list ap;

  va_start(ap, count);
  for (int i = 0; i < count; i++) args[i] = va_arg(ap, ant_value_t);
  va_end(ap);

  queue_next_tick_with_args(js, js_mkfun_dyn(fn), args, count);
}

static stream_private_state_t *stream_attach(ant_t *js, ant_value_t obj) {
  stream_private_state_t *priv = stream_private_state(obj);
  ant_value_t readable_state_obj = Ant_Value_Undefined;
  ant_value_t writable_state_obj = Ant_Value_Undefined;
  void *attached_state = NULL;
  stream_finalize_fn attached_state_finalize = NULL;
  unsigned char inline_state[STREAM_INLINE_STATE_SIZE] = {0};

  if (priv) {
    readable_state_obj = priv->readable_state_obj;
    writable_state_obj = priv->writable_state_obj;
    attached_state = priv->attached_state;
    attached_state_finalize = priv->attached_state_finalize;
    memcpy(inline_state, priv->inline_state, sizeof(inline_state));
    free(priv->writable.queue);
    free(priv->readable.chunks);
    for (int i = 0; i < STREAM_METHOD_COUNT; i++) js_get_cache_release(&priv->methods[i]);
    memset(priv, 0, sizeof(*priv));
  } else {
    if (!(priv = calloc(1, sizeof(*priv)))) return NULL;
    js_set_native(obj, priv, STREAM_NATIVE_TAG);
  }

  priv->obj = js_obj_ptr(obj);
  priv->self = js_obj_from_ptr(priv->obj);
  priv->attached_state = attached_state;
  priv->attached_state_finalize = attached_state_finalize;
  memcpy(priv->inline_state, inline_state, sizeof(inline_state));
  priv->readable_state_obj = readable_state_obj;
  priv->writable_state_obj = writable_state_obj;
  priv->pipes = Ant_Value_Undefined;
  priv->destroy_error = Ant_Value_Undefined;
  priv->transform_done = Ant_Value_Undefined;
  priv->transform_callback = Ant_Value_Undefined;
  priv->from_read = Ant_Value_Undefined;
  priv->from_state = Ant_Value_Undefined;
  priv->raw_reader = Ant_Value_Undefined;
  priv->data_event = (eventemitter_ref_t){ .name = "data" };
  priv->readable_event = (eventemitter_ref_t){ .name = "readable" };
  priv->readable.decoder = Ant_Value_Undefined;
  priv->readable.encoding = Ant_Value_Null;
  priv->readable.default_encoding = Ant_Value_Undefined;
  priv->writable.default_encoding = Ant_Value_Undefined;
  priv->readable.errored = Ant_Value_Null;
  priv->readable.flowing = STREAM_TRI_NULL;
  priv->readable.paused = STREAM_TRI_NULL;
  priv->readable.sync = true;
  priv->writable.errored = Ant_Value_Null;
  priv->writable.onwrite = Ant_Value_Undefined;
  priv->writable.write_callback = Ant_Value_Undefined;
  priv->writable.end_callback = Ant_Value_Undefined;
  priv->is_readable = true;
  priv->emit_close = true;

  return priv;
}

void gc_mark_stream_object(ant_t *js, ant_value_t value, gc_mark_fn mark) {
  stream_op_t *op = stream_op(value);
  if (op) {
    for (int i = 0; i < stream_op_value_counts[op->kind]; i++) mark(js, op->values[i]);
    return;
  }

  stream_private_state_t *priv = js_get_native(value, STREAM_NATIVE_TAG);
  if (!priv) return;

  mark(js, priv->pipes);
  mark(js, priv->destroy_error);
  mark(js, priv->readable_state_obj);
  mark(js, priv->writable_state_obj);
  mark(js, priv->transform_done);
  mark(js, priv->transform_callback);
  mark(js, priv->from_read);
  mark(js, priv->from_state);
  mark(js, priv->raw_reader);
  stream_readable_state_t *rs = &priv->readable;
  for (uint32_t i = 0; i < rs->chunk_count; i++)
    mark(js, rs->chunks[(rs->chunk_head + i) & (rs->chunk_cap - 1)].value);
  mark(js, priv->readable.decoder);
  mark(js, priv->readable.encoding);
  mark(js, priv->readable.default_encoding);
  mark(js, priv->writable.default_encoding);
  mark(js, priv->readable.errored);
  
  stream_writable_state_t *ws = &priv->writable;
  for (uint32_t i = ws->queue_head; i < ws->queue_len; i++) {
    mark(js, ws->queue[i].chunk);
    mark(js, ws->queue[i].encoding);
    mark(js, ws->queue[i].callback);
  }
  
  mark(js, priv->writable.errored);
  mark(js, priv->writable.onwrite);
  mark(js, priv->writable.write_callback);
  mark(js, priv->writable.end_callback);
}

void gc_finalize_stream_object(ant_t *js, ant_value_t value) {
  stream_op_t *op = stream_op(value);
  if (op) {
    js_clear_native(value, STREAM_OP_TAG);
    if (op->kind == STREAM_OP_KIND_pipe) {
      stream_pipe_extra_t *extra = stream_op_extra(op, pipe);
      js_get_cache_release(&extra->write_cache);
      js_get_cache_release(&extra->pause_cache);
      js_get_cache_release(&extra->resume_cache);
    }
    free(op);
    return;
  }

  stream_private_state_t *priv = js_get_native(value, STREAM_NATIVE_TAG);
  if (!priv) return;

  js_clear_native(value, STREAM_NATIVE_TAG);
  if (priv->attached_state && priv->attached_state_finalize)
    priv->attached_state_finalize(js, value, priv->attached_state);
  for (int i = 0; i < STREAM_METHOD_COUNT; i++) js_get_cache_release(&priv->methods[i]);
  free(priv->readable.chunks);
  free(priv->writable.queue);
  free(priv);
}

void *stream_get_attached_state(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  return priv ? priv->attached_state : NULL;
}

void *stream_get_inline_state(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  return priv ? priv->inline_state : NULL;
}

void stream_set_end_hook(ant_value_t stream_obj, stream_end_fn hook) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (priv) priv->end_hook = hook;
}

void stream_set_attached_state(ant_value_t stream_obj, void *state, stream_finalize_fn finalize) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv) return;
  priv->attached_state = state;
  priv->attached_state_finalize = finalize;
  if (state && finalize) fixed_arena_note_finalizer(js_obj_ptr(stream_obj));
}

bool stream_object_holds_attached_state(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  return priv && priv->attached_state && priv->attached_state_finalize;
}

void stream_clear_attached_state(ant_value_t stream_obj) {
  stream_set_attached_state(stream_obj, NULL, NULL);
}

void stream_set_destroyed(ant_t *js, ant_value_t stream_obj, bool destroyed) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (priv) priv->destroyed = destroyed;
  else if (is_object_type(stream_obj)) js_set(js, stream_obj, "destroyed", Ant_Value_FromBool(destroyed));
}

bool stream_is_closed(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  return priv && priv->closed;
}

bool stream_get_auto_destroy(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv) return false;
  return priv->has_readable ? priv->readable.auto_destroy : priv->writable.auto_destroy;
}

void stream_set_auto_destroy(ant_value_t stream_obj, bool auto_destroy) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv) return;
  if (priv->has_readable) priv->readable.auto_destroy = auto_destroy;
  if (priv->has_writable) priv->writable.auto_destroy = auto_destroy;
}

void stream_set_readable(ant_t *js, ant_value_t stream_obj, bool readable) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (priv) priv->is_readable = readable;
  else if (is_object_type(stream_obj)) js_set(js, stream_obj, "readable", Ant_Value_FromBool(readable));
}

static uint32_t stream_field_tag(stream_field_target_t target) {
  if (target == STREAM_ON_READABLE_STATE) return STREAM_READABLE_STATE_TAG;
  if (target == STREAM_ON_WRITABLE_STATE) return STREAM_WRITABLE_STATE_TAG;
  return STREAM_NATIVE_TAG;
}

static const stream_field_t *stream_current_field(ant_t *js, ant_value_t call_func) {
  ant_value_t index = js_func_data(call_func);
  return &stream_fields[(size_t)Ant_Value_AsNumberUnchecked(index)];
}

static inline stream_private_state_t *stream_field_owner(ant_value_t receiver, const stream_field_t *field) {
  return js_get_native(receiver, stream_field_tag(field->target));
}

static inline stream_chunk_t *stream_chunk_at(stream_readable_state_t *rs, uint32_t i) {
  return &rs->chunks[(rs->chunk_head + i) & (rs->chunk_cap - 1)];
}

static bool stream_chunks_reserve(stream_readable_state_t *rs) {
  if (rs->chunk_count < rs->chunk_cap) return true;

  uint32_t cap = rs->chunk_cap ? rs->chunk_cap * 2 : 16;
  stream_chunk_t *next = malloc(cap * sizeof(*next));
  if (!next) return false;

  for (uint32_t i = 0; i < rs->chunk_count; i++) next[i] = *stream_chunk_at(rs, i);
  free(rs->chunks);
  rs->chunks = next;
  rs->chunk_cap = cap;
  rs->chunk_head = 0;

  return true;
}

static bool stream_chunks_add(ant_t *js, stream_private_state_t *priv, ant_value_t value, double size, bool front) {
  stream_readable_state_t *rs = &priv->readable;
  if (!stream_chunks_reserve(rs)) return false;

  if (front) {
    rs->chunk_head = (rs->chunk_head - 1) & (rs->chunk_cap - 1);
    *stream_chunk_at(rs, 0) = (stream_chunk_t){ value, size };
  } else *stream_chunk_at(rs, rs->chunk_count) = (stream_chunk_t){ value, size };

  rs->chunk_count++;
  gc_write_barrier(js, priv->obj, value);
  return true;
}

static void stream_chunks_set_head(ant_t *js, stream_private_state_t *priv, ant_value_t value, double size) {
  *stream_chunk_at(&priv->readable, 0) = (stream_chunk_t){ value, size };
  gc_write_barrier(js, priv->obj, value);
}

static void stream_chunks_clear(stream_readable_state_t *rs) {
  rs->chunk_head = 0;
  rs->chunk_count = 0;
  rs->head_offset = 0;
}

static ant_value_t stream_readable_buffer_array(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t arr = Ant_Array_Create(js);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, arr);
  for (uint32_t i = 0; i < rs->chunk_count; i++) js_arr_push(js, arr, stream_chunk_at(rs, i)->value);

  return arr;
}

static double stream_chunk_size(ant_t *js, ant_value_t chunk, bool object_mode);

static ant_value_t stream_field_set(ant_params_t) {
  const stream_field_t *field = stream_current_field(js, call_func);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_field_owner(call_this, field);

  if (!priv) {
    if (field->target == STREAM_ON_STREAM && is_object_type(call_this)) js_set(js, call_this, field->name, value);
    return Ant_Value_Undefined;
  }

  void *ptr = (char *)priv + field->offset;
  switch (field->kind) {
    case STREAM_FIELD_BOOL: *(bool *)ptr = js_truthy(js, value); break;
    case STREAM_FIELD_NUM: {
      double number = js_to_number(js, value);
      if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
      if (!isnan(number)) *(double *)ptr = number;
      break;
    }
    case STREAM_FIELD_VALUE: stream_store(js, priv, ptr, value); break;
    case STREAM_FIELD_TRI:
      *(stream_tristate_t *)ptr = is_null(value) || is_undefined(value)
        ? STREAM_TRI_NULL
        : js_truthy(js, value) ? STREAM_TRI_TRUE : STREAM_TRI_FALSE;
      break;
    case STREAM_FIELD_BUFFER: {
      stream_readable_state_t *rs = &priv->readable;
      stream_chunks_clear(rs);
      ant_offset_t len = vtype(value) == kTypeArray ? js_arr_len(js, value) : 0;
      for (ant_offset_t i = 0; i < len; i++) {
        ant_value_t chunk = js_arr_get(js, value, i);
        if (!stream_chunks_add(js, priv, chunk, stream_chunk_size(js, chunk, rs->object_mode), false))
          return Ant_Error_CreateOutOfMemory(js);
      }
      break;
    }
  }

  return Ant_Value_Undefined;
}

static ant_value_t stream_state_object(ant_t *js, stream_private_state_t *priv, bool readable) {
  ant_value_t *cached = readable ? &priv->readable_state_obj : &priv->writable_state_obj;
  if (is_object_type(*cached)) return *cached;

  ant_value_t state = Ant_Object_CreateBare(js);
  js_set_proto_init(state, readable ? js->builtins.readable_state_proto : js->builtins.writable_state_proto);
  js_set_native(state, priv, readable ? STREAM_READABLE_STATE_TAG : STREAM_WRITABLE_STATE_TAG);
  js_set_slot_wb(js, state, SLOT_DATA, priv->self);
  stream_store(js, priv, cached, state);

  return state;
}

static ant_value_t js_stream_readable_state_getter(ant_params_t) {
  stream_private_state_t *priv = stream_readable_of(call_this);
  return priv ? stream_state_object(js, priv, true) : Ant_Value_Undefined;
}

static ant_value_t js_stream_writable_state_getter(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(call_this);
  return priv ? stream_state_object(js, priv, false) : Ant_Value_Undefined;
}

static ant_value_t js_stream_readable_state_setter(ant_params_t) {
  if (is_object_type(call_this)) js_set(js, call_this, "_readableState", nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t js_stream_writable_state_setter(ant_params_t) {
  if (is_object_type(call_this)) js_set(js, call_this, "_writableState", nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t js_writable_writable_getter(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(call_this);
  return Ant_Value_FromBool(priv && !priv->destroyed && !priv->writable.ended);
}

static bool stream_key_is_cstr(ant_t *js, ant_value_t value, const char *expected) {
  size_t len = 0;
  const char *s = NULL;
  if (vtype(value) != kTypeString) return false;
  s = js_getstr(js, value, &len);
  return s && len == strlen(expected) && memcmp(s, expected, len) == 0;
}

static ant_value_t stream_event_key(ant_t *js, ant_value_t value) {
  uint8_t t = vtype(value);
  if (t == kTypeString || t == kTypeSymbol) return value;
  return js_mkerr(js, "event must be a string or Symbol");
}

static ant_value_t stream_call(ant_t *js, ant_value_t fn, ant_value_t this_val, ant_args_t) {
  if (!is_callable(fn)) return Ant_Value_Undefined;
  if (sv_check_c_stack_overflow(js)) return Ant_Error_CreateStackOverflow(js);

  if (vtype(fn) == kTypeFunction) {
    sv_closure_t *closure = js_func_closure(fn);
    if (sv_closure_fast_callable(closure)) return sv_call_closure_fast(js, fn, closure, this_val, args, nargs);
  }

  ant_value_t cfunc = sv_native_closure_cfunc(fn);
  if (cfunc && sv_native_direct_allowed(js))
    return sv_invoke_builtin(js, cfunc, this_val, fn, args, nargs, Ant_Value_Undefined);

  return sv_vm_call_mode(
    js->vm, js, fn, this_val, args, nargs, NULL,
    SV_CALL_MODE_NORMAL, Ant_Value_Undefined
  );
}

static inline ant_value_t stream_priv_method(ant_t *js, stream_private_state_t *priv, stream_method_t id) {
  return js_get_cached(js, priv->self, stream_method_keys[id].name, stream_method_keys[id].len, &priv->methods[id]);
}

static ant_value_t stream_method(ant_t *js, ant_value_t stream_obj, stream_method_t id) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (priv) return stream_priv_method(js, priv, id);
  return js_getprop_fallback_len(js, stream_obj, stream_method_keys[id].name, stream_method_keys[id].len);
}

static ant_value_t stream_call_prop(
  ant_t *js, ant_value_t target,
  const char *name, ant_args_t
) {
  ant_value_t fn = js_getprop_fallback(js, target, name);
  if (is_err(fn)) return fn;
  if (!is_callable(fn)) return Ant_Value_Undefined;
  return stream_call(js, fn, target, args, nargs);
}

static void stream_call_callback(ant_t *js, ant_value_t fn, ant_args_t) {
  if (!is_callable(fn)) return;
  stream_call(js, fn, Ant_Value_Undefined, args, nargs);
}

static ant_value_t stream_buffer_ctor(ant_t *js) {
  ant_value_t ns = js_esm_import_sync_cstr(js, "buffer", 6);
  if (is_err(ns)) return ns;
  return js_get(js, ns, "Buffer");
}

static ant_value_t stream_readable_decode_chunk(
  ant_t *js, stream_readable_state_t *rs,
  ant_value_t chunk, bool flush
) {
  if (!is_object_type(rs->decoder)) return chunk;
  return string_decoder_decode_value(js, rs->decoder, chunk, flush);
}

static bool stream_value_is_empty_string(ant_t *js, ant_value_t value) {
  size_t len = 0;
  if (vtype(value) != kTypeString) return false;
  (void)js_getstr(js, value, &len);
  return len == 0;
}

static ant_value_t stream_make_buffer(ant_t *js, ant_value_t value, ant_value_t encoding) {
  if (vtype(value) == kTypeString) return Ant_Buffer_FromString(js, value, encoding);
  ant_value_t buffer_ctor = stream_buffer_ctor(js);
  ant_value_t from_fn = 0;
  ant_value_t args[2];

  if (is_err(buffer_ctor)) return buffer_ctor;
  from_fn = js_get(js, buffer_ctor, "from");
  if (is_err(from_fn) || !is_callable(from_fn))
    return js_mkerr(js, "Buffer.from is not available");
    
  args[0] = value;
  args[1] = encoding;
  return stream_call(js, from_fn, buffer_ctor, args, 2);
}

static ant_value_t stream_coded_error(ant_t *js, const char *code, const char *message) {
  ant_value_t err = Ant_Error_Create(js, JS_ERR_GENERIC, message);
  if (is_object_type(err)) js_set(js, err, "code", js_mkstr(js, code, strlen(code)));
  return err;
}

static double stream_chunk_size(ant_t *js, ant_value_t chunk, bool object_mode) {
  const uint8_t *bytes = NULL;
  size_t byte_len = 0;
  if (object_mode) return 1;
  if (vtype(chunk) == kTypeString) return (double)str_utf16_len(js, chunk);
  if (buffer_source_get_bytes(js, chunk, &bytes, &byte_len)) return (double)byte_len;
  return 1;
}

static inline uint32_t stream_readable_buffer_len(stream_readable_state_t *rs) {
  return rs->chunk_count;
}

static ant_value_t stream_buffer_push_sized(ant_t *js, stream_private_state_t *priv, ant_value_t value, double size) {
  if (!stream_chunks_add(js, priv, value, size, false)) return Ant_Error_CreateOutOfMemory(js);
  priv->readable.length += size;
  return Ant_Value_Undefined;
}

static ant_value_t stream_buffer_push(ant_t *js, stream_private_state_t *priv, ant_value_t value) {
  return stream_buffer_push_sized(js, priv, value, stream_chunk_size(js, value, priv->readable.object_mode));
}

static ant_value_t stream_bytes_view(ant_t *js, ant_value_t chunk, double start, double end) {
  if (!buffer_get_typedarray_data(chunk)) {
    chunk = stream_make_buffer(js, chunk, Ant_Value_Undefined);
    if (is_err(chunk)) return chunk;
  }
  
  return buffer_byte_subarray(js, chunk, (size_t)start, (size_t)end);
}

static inline ant_value_t stream_readable_head(stream_readable_state_t *rs) {
  return stream_chunk_at(rs, 0)->value;
}

static inline double stream_rs_head_size(stream_readable_state_t *rs) {
  return stream_chunk_at(rs, 0)->size - (double)rs->head_offset;
}

static ant_value_t stream_readable_head_rest(ant_t *js, stream_readable_state_t *rs) {
  stream_chunk_t *chunk = stream_chunk_at(rs, 0);
  ant_value_t head = chunk->value;
  if (rs->head_offset == 0) return head;

  double start = (double)rs->head_offset;
  double end = chunk->size;

  return vtype(head) == kTypeString
    ? js_string_slice(js, head, start, end)
    : stream_bytes_view(js, head, start, end);
}

static ant_value_t stream_readable_settle_head(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (rs->head_offset == 0) return Ant_Value_Undefined;

  if (stream_readable_buffer_len(rs) == 0) {
    rs->head_offset = 0;
    return Ant_Value_Undefined;
  }

  double rest_size = stream_rs_head_size(rs);
  ant_value_t rest = stream_readable_head_rest(js, rs);
  if (is_err(rest)) return rest;

  stream_chunks_set_head(js, priv, rest, rest_size);
  rs->head_offset = 0;

  return Ant_Value_Undefined;
}

static ant_value_t stream_field_get(ant_params_t) {
  const stream_field_t *field = stream_current_field(js, call_func);
  stream_private_state_t *priv = stream_field_owner(call_this, field);
  if (!priv) return Ant_Value_Undefined;

  void *ptr = (char *)priv + field->offset;
  switch (field->kind) {
    case STREAM_FIELD_BOOL: return Ant_Value_FromBool(*(bool *)ptr);
    case STREAM_FIELD_NUM: return Ant_Value_FromNumber(*(double *)ptr);
    case STREAM_FIELD_VALUE: return *(ant_value_t *)ptr;
    case STREAM_FIELD_TRI: {
      stream_tristate_t tri = *(stream_tristate_t *)ptr;
      return tri == STREAM_TRI_NULL ? Ant_Value_Null : Ant_Value_FromBool(tri == STREAM_TRI_TRUE);
    }
    case STREAM_FIELD_BUFFER: {
      ant_value_t settled = stream_readable_settle_head(js, priv);
      return is_err(settled) ? settled : stream_readable_buffer_array(js, priv);
    }
  }

  return Ant_Value_Undefined;
}

static void stream_define_fields(ant_t *js, ant_value_t target, stream_field_target_t on) {
  int flags = on == STREAM_ON_READABLE_STATE || on == STREAM_ON_WRITABLE_STATE ? JS_DESC_E | JS_DESC_C : JS_DESC_C;
  if (on == STREAM_ON_ENDPOINT) flags = 0;

  for (size_t i = 0; i < countof(stream_fields); i++) {
    const stream_field_t *field = &stream_fields[i];
    if (field->target != on) continue;

    ant_value_t getter = js_heavy_mkfun(js, stream_field_get, Ant_Value_FromNumber((double)i));
    ant_value_t setter = field->readonly ? Ant_Value_Undefined : js_heavy_mkfun(js, stream_field_set, Ant_Value_FromNumber((double)i));
    js_set_accessor_desc(js, target, field->name, strlen(field->name), getter, setter, flags);
  }
}

static void stream_define_writable_accessors(ant_t *js, ant_value_t target) {
  stream_define_fields(js, target, STREAM_ON_WRITABLE);
  js_set_getter_desc(js, target, "writable", 8, Ant_Function_Create(js_writable_writable_getter), JS_DESC_C);
}

static ant_value_t js_readable_aborted_getter(ant_params_t) {
  stream_private_state_t *priv = stream_readable_of(call_this);
  if (!priv) return Ant_Value_False;

  stream_readable_state_t *rs = &priv->readable;
  bool errored = !is_undefined(rs->errored) && !is_null(rs->errored);
  return Ant_Value_FromBool((priv->destroyed || errored) && !rs->end_emitted);
}

static void stream_define_readable_accessors(ant_t *js, ant_value_t target) {
  stream_define_fields(js, target, STREAM_ON_READABLE);
  js_set_getter_desc(js, target, "readableAborted", 15, Ant_Function_Create(js_readable_aborted_getter), JS_DESC_C);
}

static void stream_define_stream_accessors(ant_t *js, ant_value_t target) {
  stream_define_fields(js, target, STREAM_ON_STREAM);

  js_set_accessor_desc(
    js, target, "_readableState", 14,
    Ant_Function_Create(js_stream_readable_state_getter),
    Ant_Function_Create(js_stream_readable_state_setter), JS_DESC_C
  );

  js_set_accessor_desc(
    js, target, "_writableState", 14,
    Ant_Function_Create(js_stream_writable_state_getter),
    Ant_Function_Create(js_stream_writable_state_setter), JS_DESC_C
  );
}

static void stream_buffer_consume(stream_readable_state_t *rs, double n) {
  rs->length = rs->length > n ? rs->length - n : 0;
  rs->data_emitted = true;
}

static void stream_buffer_drop_head(stream_private_state_t *priv, double rest_size) {
  stream_readable_state_t *rs = &priv->readable;
  rs->chunk_head = (rs->chunk_head + 1) & (rs->chunk_cap - 1);
  rs->chunk_count--;
  rs->head_offset = 0;
  stream_buffer_consume(rs, rest_size);
}

static ant_value_t stream_buffer_shift(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (stream_readable_buffer_len(rs) == 0) return Ant_Value_Undefined;

  double size = stream_rs_head_size(rs);
  ant_value_t value = stream_readable_head_rest(js, rs);
  if (is_err(value)) return value;

  stream_buffer_drop_head(priv, size);
  return value;
}

static ant_value_t stream_buffer_unshift(ant_t *js, stream_private_state_t *priv, ant_value_t value) {
  stream_readable_state_t *rs = &priv->readable;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, value);
  ant_value_t settled = stream_readable_settle_head(js, priv);
  GC_ROOT_RESTORE(js, root_mark);
  if (is_err(settled)) return settled;

  double size = stream_chunk_size(js, value, rs->object_mode);
  if (!stream_chunks_add(js, priv, value, size, true)) return Ant_Error_CreateOutOfMemory(js);
  rs->length += size;

  return Ant_Value_Undefined;
}

static ant_value_t stream_buffer_take_bytes(ant_t *js, stream_private_state_t *priv, double n) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t head = stream_readable_head(rs);
  double head_rest = stream_rs_head_size(rs);

  if (n == head_rest) return stream_buffer_shift(js, priv);
  if (n < head_rest) {
    double start = (double)rs->head_offset;
    ant_value_t out = stream_bytes_view(js, head, start, start + n);
    if (is_err(out)) return out;

    rs->head_offset += (size_t)n;
    stream_buffer_consume(rs, n);

    return out;
  }

  ArrayBufferData *ab = create_array_buffer_data(js, (size_t)n);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t out = create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, (size_t)n, js->builtins.buffer_proto);
  if (is_err(out)) return out;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, out);

  size_t filled = 0;
  while (filled < (size_t)n && stream_readable_buffer_len(rs) > 0) {
    ant_value_t chunk = stream_readable_head(rs);
    const uint8_t *bytes = NULL;
    size_t len = 0;

    if (!buffer_source_get_bytes(js, chunk, &bytes, &len)) {
      ant_value_t settled = stream_readable_settle_head(js, priv);
      chunk = is_err(settled) ? settled : stream_make_buffer(js, stream_readable_head(rs), Ant_Value_Undefined);
      if (is_err(chunk) || !buffer_source_get_bytes(js, chunk, &bytes, &len)) {
        return is_err(chunk) ? chunk : js_mkerr(js, "readable chunk is not binary");
      }
    } else {
      bytes += rs->head_offset;
      len -= rs->head_offset;
    }

    size_t take = len < (size_t)n - filled ? len : (size_t)n - filled;
    if (take > 0) memcpy(ab->data + filled, bytes, take);
    filled += take;

    if (take == len) stream_buffer_drop_head(priv, (double)len);
    else {
      rs->head_offset += take;
      stream_buffer_consume(rs, (double)take);
    }
  }

  return out;
}

static ant_value_t stream_buffer_take_chars(ant_t *js, stream_private_state_t *priv, double n) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t out = Ant_Value_Undefined;
  double filled = 0;

  GC_ROOT_SAVE(root_mark, js);
  while (filled < n && stream_readable_buffer_len(rs) > 0) {
    GC_ROOT_RESTORE(js, root_mark);
    GC_ROOT_PIN(js, out);

    ant_value_t head = stream_readable_head(rs);
    if (vtype(head) != kTypeString) {
      ant_value_t settled = stream_readable_settle_head(js, priv);
      head = is_err(settled) ? settled : js_tostring_val(js, stream_readable_head(rs));
      if (is_err(head)) { out = head; break; }
      stream_chunks_set_head(js, priv, head, stream_chunk_size(js, head, false));
    }

    double start = (double)rs->head_offset;
    double rest = stream_rs_head_size(rs);
    double take = rest < n - filled ? rest : n - filled;
    
    ant_value_t piece = start == 0 && take == rest ? head : js_string_slice(js, head, start, start + take);
    if (is_err(piece)) { out = piece; break; }
    GC_ROOT_PIN(js, piece);

    if (take == rest) stream_buffer_drop_head(priv, rest);
    else {
      rs->head_offset += (size_t)take;
      stream_buffer_consume(rs, take);
    }

    out = is_undefined(out) ? piece : do_string_op(js, TOK_PLUS, out, piece);
    if (is_err(out)) break;
    filled += take;
  }

  GC_ROOT_RESTORE(js, root_mark);
  return is_undefined(out) ? js_mkstr(js, "", 0) : out;
}

static ant_value_t stream_readable_redecode_buffer(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (rs->object_mode || stream_readable_buffer_len(rs) == 0) return Ant_Value_Undefined;

  ant_value_t settled = stream_readable_settle_head(js, priv);
  if (is_err(settled)) return settled;

  ant_value_t content = js_mkstr(js, "", 0);
  uint32_t len = stream_readable_buffer_len(rs);

  GC_ROOT_SAVE(root_mark, js);
  for (uint32_t i = 0; i < len; i++) {
    GC_ROOT_RESTORE(js, root_mark);
    GC_ROOT_PIN(js, content);

    ant_value_t chunk = stream_chunk_at(rs, i)->value;
    ant_value_t part = vtype(chunk) == kTypeString ? chunk : stream_readable_decode_chunk(js, rs, chunk, false);
    if (is_err(part)) {
      GC_ROOT_RESTORE(js, root_mark);
      return part;
    }

    content = do_string_op(js, TOK_PLUS, content, part);
    if (is_err(content)) {
      GC_ROOT_RESTORE(js, root_mark);
      return content;
    }
  }

  GC_ROOT_RESTORE(js, root_mark);
  GC_ROOT_PIN(js, content);

  stream_chunks_clear(rs);
  rs->length = 0;

  ant_value_t pushed = stream_value_is_empty_string(js, content) ? Ant_Value_Undefined : stream_buffer_push(js, priv, content);
  GC_ROOT_RESTORE(js, root_mark);

  return pushed;
}

static double stream_grow_high_water_mark(double n) {
  if (n >= 1073741824.0) return 1073741824.0;
  double hwm = 1;
  while (hwm < n) hwm *= 2;
  return hwm;
}

static bool stream_listener_count_positive(ant_t *js, ant_value_t target, const char *event_name) {
  ant_value_t args[1];
  ant_value_t result = 0;

  args[0] = js_mkstr(js, event_name, strlen(event_name));
  result = stream_call_prop(js, target, "listenerCount", args, 1);
  return vtype(result) == kTypeNumber && Ant_Value_AsNumberUnchecked(result) > 0;
}

static void stream_remove_listener(
  ant_t *js,
  ant_value_t target,
  const char *event_name,
  ant_value_t listener
) {
  ant_value_t args[2];
  args[0] = js_mkstr(js, event_name, strlen(event_name));
  args[1] = listener;
  stream_call_prop(js, target, "removeListener", args, 2);
}

static ant_value_t stream_add_listener(
  ant_t *js,
  ant_value_t target,
  const char *event_name,
  ant_value_t listener,
  bool once
) {
  const char *method = once ? "once" : "on";
  ant_value_t add = js_getprop_fallback(js, target, method);
  if (is_err(add)) return add;

  if (is_callable(add)) {
    ant_value_t args[2];
    args[0] = js_mkstr(js, event_name, strlen(event_name));
    args[1] = listener;
    return stream_call(js, add, target, args, 2);
  }

  eventemitter_add_listener(js, target, event_name, listener, once);
  return Ant_Value_Undefined;
}

static ant_value_t stream_get_option(ant_t *js, ant_value_t options, const char *name) {
  if (!is_object_type(options)) return Ant_Value_Undefined;
  ant_value_t value;
  if (chain_plain_get_interned(options, intern_find(js, name, strlen(name)), &value)) return value;
  return js_get(js, options, name);
}

static double stream_default_high_water_mark(ant_t *js, bool object_mode) {
  return object_mode 
    ? js->defaults.stream_object_high_water_mark 
    : js->defaults.stream_high_water_mark;
}

static double stream_high_water_mark_from_options(
  ant_t *js, ant_value_t options,
  const char *side_key, bool object_mode
) {
  ant_value_t hwm = stream_get_option(js, options, "highWaterMark");
  if ((is_undefined(hwm) || is_null(hwm)) && side_key) hwm = stream_get_option(js, options, side_key);

  return (vtype(hwm) == kTypeNumber && Ant_Value_AsNumberUnchecked(hwm) >= 0)
    ? floor(Ant_Value_AsNumberUnchecked(hwm))
    : stream_default_high_water_mark(js, object_mode);
}

static bool stream_auto_destroy_from_options(ant_t *js, ant_value_t options) {
  ant_value_t auto_destroy = stream_get_option(js, options, "autoDestroy");
  return is_undefined(auto_destroy) || js_truthy(js, auto_destroy);
}

static stream_private_state_t *stream_init_base(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_private_state_t *priv = stream_attach(js, obj);
  if (!priv) return NULL;

  ant_value_t construct_fn = stream_get_option(js, options, "construct");
  ant_value_t destroy_fn = stream_get_option(js, options, "destroy");
  priv->emit_close = stream_get_option(js, options, "emitClose") != Ant_Value_False;
  
  if (is_callable(construct_fn)) {
    js_set(js, obj, "_construct", construct_fn);
    stream_begin_construct(js, obj);
  }
  
  if (is_callable(destroy_fn)) js_set(js, obj, "_destroy", destroy_fn);
  return priv;
}

static ant_value_t stream_readable_apply_encoding(ant_t *js, stream_private_state_t *priv, ant_value_t encoding);

static void stream_init_readable_side(ant_t *js, stream_private_state_t *priv, ant_value_t options, bool duplex) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t read_fn = stream_get_option(js, options, "read");
  ant_value_t encoding = stream_get_option(js, options, "encoding");
  ant_value_t default_encoding = stream_get_option(js, options, "defaultEncoding");

  priv->has_readable = true;
  rs->object_mode =
    js_truthy(js, stream_get_option(js, options, "objectMode")) ||
    (duplex && js_truthy(js, stream_get_option(js, options, "readableObjectMode")));
  rs->high_water_mark = stream_high_water_mark_from_options(
    js, options, duplex ? "readableHighWaterMark" : NULL, rs->object_mode
  );
  rs->auto_destroy = stream_auto_destroy_from_options(js, options);
  if (vtype(default_encoding) == kTypeString) stream_store(js, priv, &rs->default_encoding, default_encoding);

  if (is_callable(read_fn)) js_set(js, priv->self, "_read", read_fn);
  if (vtype(encoding) == kTypeString) {
    ant_value_t applied = stream_readable_apply_encoding(js, priv, encoding);
    if (is_err(applied)) Ant_Error_ConsumeMarker(js, applied);
  }
}

static void stream_init_writable_side(ant_t *js, stream_private_state_t *priv, ant_value_t options, bool duplex) {
  stream_writable_state_t *ws = &priv->writable;
  ant_value_t write_fn = stream_get_option(js, options, "write");
  ant_value_t writev_fn = stream_get_option(js, options, "writev");
  ant_value_t final_fn = stream_get_option(js, options, "final");
  ant_value_t default_encoding = stream_get_option(js, options, "defaultEncoding");

  priv->has_writable = true;
  ws->decode_strings = stream_get_option(js, options, "decodeStrings") != Ant_Value_False;
  stream_store(js, priv, &ws->default_encoding, js->builtins.stream_utf8);

  if (!is_undefined(default_encoding) && !is_null(default_encoding)) {
    if (Ant_Buffer_IsEncoding(js, default_encoding)) stream_store(js, priv, &ws->default_encoding, default_encoding);
    else Ant_Exception_Set(js, Ant_Buffer_UnknownEncodingError(js, default_encoding));
  }

  ws->object_mode =
    js_truthy(js, stream_get_option(js, options, "objectMode")) ||
    (duplex && js_truthy(js, stream_get_option(js, options, "writableObjectMode")));
  ws->high_water_mark = stream_high_water_mark_from_options(
    js, options, duplex ? "writableHighWaterMark" : NULL, ws->object_mode
  );
  ws->auto_destroy = stream_auto_destroy_from_options(js, options);

  if (is_callable(write_fn)) js_set(js, priv->self, "_write", write_fn);
  if (is_callable(writev_fn)) js_set(js, priv->self, "_writev", writev_fn);
  if (is_callable(final_fn)) js_set(js, priv->self, "_final", final_fn);
}

static void stream_init_legacy(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_init_base(js, obj, options);
}

static void stream_init_readable(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_private_state_t *priv = stream_init_base(js, obj, options);
  if (priv) stream_init_readable_side(js, priv, options, false);
}

static void stream_init_writable(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_private_state_t *priv = stream_init_base(js, obj, options);
  if (!priv) return;
  priv->is_readable = false;
  stream_init_writable_side(js, priv, options, false);
}

static void stream_init_duplex(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_private_state_t *priv = stream_init_base(js, obj, options);
  if (!priv) return;
  stream_init_readable_side(js, priv, options, true);
  stream_init_writable_side(js, priv, options, true);
}

static ant_value_t stream_emit_named(ant_t *js, ant_value_t stream_obj, const char *event_name) {
  return Ant_Value_FromBool(eventemitter_emit_args(js, stream_obj, event_name, NULL, 0));
}

static void stream_set_errored(ant_t *js, stream_private_state_t *priv, ant_value_t error) {
  if (priv->has_readable) stream_store(js, priv, &priv->readable.errored, error);
  if (priv->has_writable) stream_store(js, priv, &priv->writable.errored, error);
}

static void stream_emit_error(ant_t *js, stream_private_state_t *priv, ant_value_t error) {
  stream_set_errored(js, priv, error);
  eventemitter_report_error(js, priv->self, error);
}

static bool stream_auto_destroy(stream_private_state_t *priv) {
  if (priv->has_readable && !priv->readable.auto_destroy) return false;
  if (priv->has_writable && !priv->writable.auto_destroy) return false;
  return true;
}

static ant_value_t stream_set_paused(ant_t *js, stream_private_state_t *priv, bool paused) {
  ant_value_t stream_obj = priv->self;
  priv->paused = paused;
  stream_emit_named(js, stream_obj, paused ? "pause" : "resume");
  return stream_obj;
}

static ant_value_t js_stream_pause(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "stream");
  if (is_err(stream_obj)) return stream_obj;
  return stream_set_paused(js, stream_private_state(stream_obj), true);
}

static ant_value_t js_stream_resume(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "stream");
  if (is_err(stream_obj)) return stream_obj;
  return stream_set_paused(js, stream_private_state(stream_obj), false);
}

static ant_value_t js_stream_is_paused(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "stream");
  if (is_err(stream_obj)) return stream_obj;
  return Ant_Value_FromBool(stream_private_state(stream_obj)->paused);
}

static void stream_pipe_remove_state(ant_t *js, stream_private_state_t *priv, ant_value_t state) {
  ant_value_t pipes = priv->pipes;
  ant_offset_t len = vtype(pipes) == kTypeArray ? js_arr_len(js, pipes) : 0;
  ant_value_t next = Ant_Array_Create(js);

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t item = js_arr_get(js, pipes, i);
    if (item != state) js_arr_push(js, next, item);
  }

  stream_store(js, priv, &priv->pipes, next);
}

static void stream_pipe_cleanup(ant_t *js, stream_op_t *op) {
  if (op->pipe_cleaned) return;
  op->pipe_cleaned = true;

  stream_pipe_op_t *pipe = &op->pipe;
  stream_private_state_t *priv = stream_private_state(pipe->source);

  if (priv) {
    stream_remove_listener(js, pipe->source, "data", pipe->on_data);
    stream_remove_listener(js, pipe->source, "end", pipe->on_end);
    stream_remove_listener(js, pipe->source, "close", pipe->on_close);
    stream_remove_listener(js, pipe->source, "error", pipe->on_error);
    stream_pipe_remove_state(js, priv, stream_op_value(op));
  }

  if (is_object_type(pipe->dest)) stream_remove_listener(js, pipe->dest, "drain", pipe->on_drain);
}

static ant_value_t stream_writable_write_impl(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding,
  ant_value_t callback, bool allow_after_end
);

static ant_value_t js_writable_write(ant_params_t);
static ant_value_t js_readable_pause(ant_params_t);
static ant_value_t js_readable_resume(ant_params_t);

static void stream_pipe_flow(ant_t *js, stream_op_t *op, bool pause) {
  ant_value_t source = op->pipe.source;
  
  ant_value_t fn = pause
    ? js_get_cached(js, source, "pause", 5, &stream_op_extra(op, pipe)->pause_cache)
    : js_get_cached(js, source, "resume", 6, &stream_op_extra(op, pipe)->resume_cache);

  if (vtype(fn) == kTypeBuiltin && js_cfunc_same_entrypoint(fn, pause ? js_readable_pause : js_readable_resume) && stream_readable_of(source)) {
    if (pause) stream_readable_pause(js, source);
    else stream_readable_resume(js, source);
    return;
  }

  if (is_callable(fn)) stream_call(js, fn, source, NULL, 0);
}

static ant_value_t stream_pipe_deliver(ant_t *js, stream_op_t *op, ant_args_t) {
  ant_value_t dest = op->pipe.dest;
  
  if (!is_object_type(dest)) return Ant_Value_Undefined;
  ant_value_t write_fn = js_get_cached(js, dest, "write", 5, &stream_op_extra(op, pipe)->write_cache);
  
  stream_private_state_t *dest_priv = vtype(write_fn) == kTypeBuiltin && 
    js_cfunc_same_entrypoint(write_fn, js_writable_write)
    ? stream_writable_of(dest) : NULL;
  
  ant_value_t chunk = nargs > 0 ? args[0] : Ant_Value_Undefined;

  ant_value_t result = dest_priv
    ? stream_writable_write_impl(js, dest_priv, chunk, Ant_Value_Undefined, Ant_Value_Undefined, false)
    : is_err(write_fn) ? write_fn
    : !is_callable(write_fn) ? Ant_Value_Undefined
    : stream_call(js, write_fn, dest, nargs > 0 ? &args[0] : NULL, nargs > 0 ? 1 : 0);
  
  if (is_err(result) || result != Ant_Value_False) return is_err(result) ? result : Ant_Value_Undefined;
  bool need_drain = dest_priv ? dest_priv->writable.need_drain : js_get(js, op->pipe.dest, "writableNeedDrain") != Ant_Value_False;
  if (need_drain || stream_is_destroyed(js, op->pipe.dest)) stream_pipe_flow(js, op, true);

  return Ant_Value_Undefined;
}

static ant_value_t stream_pipe_on_data(ant_params_t) {
  return stream_pipe_deliver(js, stream_op_current(js, call_func), args, nargs);
}

static stream_op_t *stream_pipe_data_op(ant_value_t listener) {
  ant_value_t cfunc = sv_native_closure_cfunc(listener);
  return cfunc && js_cfunc_same_entrypoint(cfunc, stream_pipe_on_data) ? stream_op(js_func_data(listener)) : NULL;
}

static void stream_emit_data(ant_t *js, stream_private_state_t *priv, ant_value_t chunk) {
  ant_value_t stream_obj = priv->self;
  stream_op_t *op = vtype(priv->pipes) == kTypeArray ? stream_pipe_data_op(eventemitter_sole_listener_ref(stream_obj, &priv->data_event)) : NULL;

  if (!op) {
    eventemitter_emit_ref(js, stream_obj, &priv->data_event, &chunk, 1);
    return;
  }

  if (sv_check_c_stack_overflow(js)) {
    Ant_Exception_Set(js, Ant_Error_CreateStackOverflow(js));
    return;
  }

  Ant_Silver_FinishNativeCall(js, stream_pipe_deliver(js, op, &chunk, 1));
}

static ant_value_t stream_pipe_on_drain(ant_params_t) {
  stream_pipe_flow(js, stream_op_current(js, call_func), false);
  return Ant_Value_Undefined;
}

static ant_value_t stream_pipe_on_end(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);

  stream_pipe_cleanup(js, op);
  if (op->pipe_end_dest) stream_call_prop(js, op->pipe.dest, "end", NULL, 0);

  return Ant_Value_Undefined;
}

static ant_value_t stream_pipe_on_close(ant_params_t) {
  stream_pipe_cleanup(js, stream_op_current(js, call_func));
  return Ant_Value_Undefined;
}

static ant_value_t stream_pipe_on_error(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t dest = op->pipe.dest;

  stream_pipe_cleanup(js, op);
  if (is_object_type(dest) && stream_listener_count_positive(js, dest, "error") && nargs > 0)
    eventemitter_emit_args(js, dest, "error", &args[0], 1);

  return Ant_Value_Undefined;
}

static ant_value_t js_stream_pipe(ant_params_t) {
  ant_value_t source = stream_require_this(js, call_this, "stream");
  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;
  bool end_dest = true;

  if (is_err(source)) return source;
  if (nargs < 1 || !is_object_type(args[0])) return js_mkerr(js, "pipe requires a destination stream");
  if (is_object_type(options)) {
    ant_value_t end_val = js_get(js, options, "end");
    if (!is_undefined(end_val)) end_dest = end_val != Ant_Value_False;
  }

  ant_value_t dest = args[0];
  ant_value_t state;
  stream_op_t *op = stream_op_new(js, pipe, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t on_data = js_heavy_mkfun(js, stream_pipe_on_data, state);
  ant_value_t on_drain = js_heavy_mkfun(js, stream_pipe_on_drain, state);
  ant_value_t on_end = js_heavy_mkfun(js, stream_pipe_on_end, state);
  ant_value_t on_close = js_heavy_mkfun(js, stream_pipe_on_close, state);
  ant_value_t on_error = js_heavy_mkfun(js, stream_pipe_on_error, state);

  op->pipe_end_dest = end_dest;
  op->pipe.source = source;
  op->pipe.dest = dest;
  op->pipe.on_data = on_data;
  op->pipe.on_drain = on_drain;
  op->pipe.on_end = on_end;
  op->pipe.on_close = on_close;
  op->pipe.on_error = on_error;
  
  stream_op_barrier(js, op);
  stream_private_state_t *priv = stream_private_state(source);
  
  if (vtype(priv->pipes) != kTypeArray) stream_store(js, priv, &priv->pipes, Ant_Array_Create(js));
  js_arr_push(js, priv->pipes, state);

  stream_add_listener(js, source, "data", on_data, false);
  stream_add_listener(js, source, "end", on_end, true);
  stream_add_listener(js, source, "close", on_close, true);
  stream_add_listener(js, source, "error", on_error, false);
  stream_add_listener(js, dest, "drain", on_drain, false);
  eventemitter_emit_args(js, dest, "pipe", &source, 1);

  stream_call_prop(js, source, "resume", NULL, 0);

  return dest;
}

static ant_value_t js_stream_unpipe(ant_params_t) {
  ant_value_t source = stream_require_this(js, call_this, "stream");
  ant_value_t dest = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (is_err(source)) return source;
  ant_value_t pipes = stream_private_state(source)->pipes;
  if (vtype(pipes) != kTypeArray) return source;

  ant_value_t matches = Ant_Array_Create(js);
  ant_offset_t len = js_arr_len(js, pipes);

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t state = js_arr_get(js, pipes, i);
    if (!is_object_type(dest) || stream_op(state)->pipe.dest == dest) js_arr_push(js, matches, state);
  }

  len = js_arr_len(js, matches);
  for (ant_offset_t i = 0; i < len; i++) stream_pipe_cleanup(js, stream_op(js_arr_get(js, matches, i)));

  return source;
}

static ant_value_t stream_destroy_emit_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t destroyed_err = nargs > 1 ? args[1] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_private_state(stream_obj);
  bool failed = !is_null(destroyed_err) && !is_undefined(destroyed_err);

  if (!priv) {
    stream_emit_named(js, stream_obj, "close");
    return Ant_Value_Undefined;
  }

  if (failed && !priv->error_emitted) {
    priv->error_emitted = true;
    stream_emit_error(js, priv, destroyed_err);
  }

  priv->close_emitted = true;
  if (priv->emit_close) stream_emit_named(js, stream_obj, "close");

  return Ant_Value_Undefined;
}

static ant_value_t stream_destroy_done(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  stream_private_state_t *priv = stream_private_state(op->destroy.stream);
  if (priv) priv->closed = true;
  stream_next_tick(js, stream_destroy_emit_tick, 2, op->destroy.stream, nargs > 0 ? args[0] : Ant_Value_Undefined);

  return Ant_Value_Undefined;
}

static ant_value_t stream_once_call(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  return stream_call(js, op->once.fn, op->once.this_val, args, nargs);
}

static ant_value_t stream_make_once(ant_t *js, ant_value_t fn, ant_value_t this_val) {
  if (is_err(fn)) return fn;

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, once, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->once.fn = fn;
  op->once.this_val = this_val;
  stream_op_barrier(js, op);
  return js_heavy_mkfun(js, stream_once_call, state);
}

static ant_value_t stream_make_call(ant_t *js, ant_value_t (*fn)(ant_params_t), ant_value_t stream_obj, ant_value_t callback) {
  ant_value_t state;
  stream_op_t *op = stream_op_new(js, call, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->call.stream = stream_obj;
  op->call.callback = callback;
  stream_op_barrier(js, op);
  return js_heavy_mkfun(js, fn, state);
}

static ant_value_t js_stream__destroy(ant_params_t) {
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  stream_call_callback(js, nargs > 1 ? args[1] : Ant_Value_Undefined, &error, 1);
  return Ant_Value_Undefined;
  }

static ant_value_t stream_run_destroy(ant_t *js, stream_private_state_t *priv, ant_value_t error) {
  ant_value_t stream_obj = priv->self;
  
  ant_value_t destroy_fn = stream_priv_method(js, priv, STREAM_METHOD_DESTROY);
  ant_value_t destroy_error = is_undefined(error) ? Ant_Value_Null : error;
  
  if (!is_callable(destroy_fn) || destroy_fn == js->builtins.stream_default_destroy) {
    priv->closed = true;
    stream_next_tick(js, stream_destroy_emit_tick, 2, stream_obj, destroy_error);
  return stream_obj;
  }

  ant_value_t done_state;
  stream_op_t *op = stream_op_new(js, destroy, &done_state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->destroy.stream = stream_obj;
  stream_op_barrier(js, op);

  ant_value_t destroy_args[2] = { destroy_error, js_heavy_mkfun(js, stream_destroy_done, done_state) };
  ant_value_t result = stream_call(js, destroy_fn, stream_obj, destroy_args, 2);

  return is_err(result) ? result : stream_obj;
}

static ant_value_t js_stream_destroy(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "stream");
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (is_err(stream_obj)) return stream_obj;
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (priv->destroyed) return stream_obj;

  priv->destroyed = true;
  if (priv->has_readable) priv->is_readable = false;
  if (!is_undefined(error) && !is_null(error)) stream_set_errored(js, priv, error);
  
  if (priv->constructing) {
    priv->destroy_pending = true;
    stream_store(js, priv, &priv->destroy_error, error);
    return stream_obj;
  }

  return stream_run_destroy(js, priv, error);
}

static ant_value_t js_readable__read(ant_params_t) {
  return Ant_Value_Undefined;
}

static inline bool stream_rs_flowing(stream_readable_state_t *rs) {
  return rs->flowing == STREAM_TRI_TRUE;
}

static inline bool stream_rs_errored(stream_readable_state_t *rs) {
  return !is_undefined(rs->errored) && !is_null(rs->errored);
}

static ant_value_t stream_error_or_destroy(ant_t *js, stream_private_state_t *priv, ant_value_t error) {
  if (priv->destroyed) return Ant_Value_Undefined;

  bool auto_destroy =
    (priv->has_readable && priv->readable.auto_destroy) ||
    (priv->has_writable && priv->writable.auto_destroy);

  if (auto_destroy) return stream_destroy(js, priv->self, error);
  if (priv->has_readable && !stream_rs_errored(&priv->readable)) stream_store(js, priv, &priv->readable.errored, error);
  if (priv->has_writable && is_null(priv->writable.errored)) stream_store(js, priv, &priv->writable.errored, error);
  if (priv->error_emitted) return Ant_Value_Undefined;

  priv->error_emitted = true;
  eventemitter_report_error(js, priv->self, error);

  return Ant_Value_Undefined;
}

static double stream_rs_how_much(ant_t *js, stream_readable_state_t *rs, double n, bool head_chunk) {
  if (n <= 0 || (rs->length == 0 && rs->ended)) return 0;
  if (rs->object_mode) return 1;

  if (isnan(n)) {
    if ((head_chunk || stream_rs_flowing(rs)) && rs->length > 0) return stream_rs_head_size(rs);
    return rs->length;
  }

  if (n <= rs->length) return n;
  return rs->ended ? rs->length : 0;
}

static ant_value_t stream_rs_from_list(ant_t *js, stream_private_state_t *priv, double n) {
  stream_readable_state_t *rs = &priv->readable;

  if (rs->length <= 0 || stream_readable_buffer_len(rs) == 0) return Ant_Value_Null;
  if (rs->object_mode) return stream_buffer_shift(js, priv);

  if (isnan(n) || n <= 0 || n >= rs->length) {
    if (stream_readable_buffer_len(rs) == 1) return stream_buffer_shift(js, priv);
    n = rs->length;
  }

  return is_object_type(rs->decoder)
    ? stream_buffer_take_chars(js, priv, n)
    : stream_buffer_take_bytes(js, priv, n);
}

static ant_value_t stream_rs_read(ant_t *js, stream_private_state_t *priv, double n, bool head_chunk);
static ant_value_t js_transform__read(ant_params_t);
static void stream_transform_release(ant_t *js, stream_private_state_t *priv, ant_value_t error);

static bool stream_builtin_read(ant_t *js, stream_private_state_t *priv, ant_value_t read_fn) {
  if (vtype(read_fn) != kTypeBuiltin) return false;
  if (js_cfunc_same_entrypoint(read_fn, js_readable__read)) return true;
  if (!js_cfunc_same_entrypoint(read_fn, js_transform__read)) return false;
  if (priv->transform_parked) stream_transform_release(js, priv, Ant_Value_Undefined);
  return true;
}
static ant_value_t stream_readable_from_read_state(ant_t *js, ant_value_t state);
static ant_value_t stream_readable_emit_readable(ant_params_t);
static ant_value_t stream_readable_emit_end(ant_params_t);
static ant_value_t stream_readable_read_more_tick(ant_params_t);
static ant_value_t stream_readable_update_listening_tick(ant_params_t);

static void stream_rs_emit_readable(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  rs->need_readable = false;
  if (rs->emitted_readable) return;

  rs->emitted_readable = true;
  stream_next_tick(js, stream_readable_emit_readable, 1, priv->self);
}

static void stream_rs_end(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (rs->end_emitted || rs->end_scheduled) return;

  rs->ended = true;
  rs->end_scheduled = true;
  stream_next_tick(js, stream_readable_emit_end, 1, priv->self);
}

static void stream_rs_maybe_read_more(ant_t *js, stream_private_state_t *priv) {
  if (priv->readable.reading_more || priv->constructing) return;
  priv->readable.reading_more = true;
  stream_next_tick(js, stream_readable_read_more_tick, 1, priv->self);
}

static bool stream_rs_flow_object(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (!rs->object_mode || rs->chunk_count == 0 || rs->length <= 0) return false;

  bool skip_read =
    rs->ended || rs->reading || priv->destroyed || priv->constructing ||
    stream_rs_errored(rs) || (!rs->need_readable && rs->length - 1 >= rs->high_water_mark);
  
  if (!skip_read) return false;
  rs->emitted_readable = false;
  ant_value_t chunk = stream_buffer_shift(js, priv);

  if (rs->length == 0) {
    if (!rs->ended) rs->need_readable = true;
    else {
      GC_ROOT_SCOPE(root_mark, js);
      GC_ROOT_PIN(js, chunk);
      stream_rs_end(js, priv);
    }
  }

  if (!priv->error_emitted && !priv->close_emitted) {
    rs->data_emitted = true;
    stream_emit_data(js, priv, chunk);
  }

  return true;
}

static ant_value_t stream_rs_flow(ant_t *js, stream_private_state_t *priv) {
  while (stream_rs_flowing(&priv->readable)) {
    if (stream_rs_flow_object(js, priv)) continue;
    ant_value_t chunk = stream_rs_read(js, priv, (double)NAN, false);
    if (is_err(chunk)) return chunk;
    if (is_null(chunk)) break;
  }

  return Ant_Value_Undefined;
}

static ant_value_t stream_rs_emit_readable_now(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t stream_obj = priv->self;

  if (!priv->destroyed && !stream_rs_errored(rs) && (rs->length > 0 || rs->ended)) {
    ant_offset_t before = 0, after = 0;
    eventemitter_emit_ref_counted(js, stream_obj, &priv->readable_event, NULL, 0, &before, &after);
    rs->emitted_readable = false;
    if (after < before) stream_next_tick(js, stream_readable_update_listening_tick, 1, stream_obj);
  }

  rs->need_readable = !stream_rs_flowing(rs) && !rs->ended && rs->length <= rs->high_water_mark;
  return stream_rs_flow(js, priv);
}

static ant_value_t stream_readable_emit_readable(ant_params_t) {
  stream_private_state_t *priv = stream_readable_of(nargs > 0 ? args[0] : Ant_Value_Undefined);
  return priv ? stream_rs_emit_readable_now(js, priv) : Ant_Value_Undefined;
}

static ant_value_t stream_rs_read(ant_t *js, stream_private_state_t *priv, double n, bool head_chunk) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t stream_obj = priv->self;
  double n_orig = n;

  if (n > rs->high_water_mark) {
    if (n > 1073741824.0) return Ant_Error_CreateOutOfRange(js, "size", "<= 1GiB", Ant_Value_FromNumber(n));
    rs->high_water_mark = stream_grow_high_water_mark(n);
  }

  if (n != 0) rs->emitted_readable = false;

  if (
    n == 0 && rs->need_readable &&
    ((rs->high_water_mark != 0 ? rs->length >= rs->high_water_mark : rs->length > 0) || rs->ended)
  ) {
    if (rs->length == 0 && rs->ended) stream_rs_end(js, priv);
    else stream_rs_emit_readable(js, priv);
    return Ant_Value_Null;
  }

  n = stream_rs_how_much(js, rs, n, head_chunk);
  if (n == 0 && rs->ended) {
    if (rs->length == 0) stream_rs_end(js, priv);
    return Ant_Value_Null;
  }

  bool do_read = rs->need_readable || rs->length == 0 || rs->length - n < rs->high_water_mark;
  if (rs->ended || rs->reading || priv->destroyed || stream_rs_errored(rs) || priv->constructing) do_read = false;
  
  else if (do_read) {
    rs->reading = true;
    rs->sync = true;
    if (rs->length == 0) rs->need_readable = true;

    ant_value_t read_fn = stream_priv_method(js, priv, STREAM_METHOD_READ);
    ant_value_t read_args[1] = { Ant_Value_FromNumber(rs->high_water_mark) };
    bool prev_in_read = rs->in_read;

    rs->in_read = true;
    ant_value_t result = is_err(read_fn) ? read_fn
      : read_fn == priv->from_read ? stream_readable_from_read_state(js, priv->from_state)
      : stream_builtin_read(js, priv, read_fn) ? Ant_Value_Undefined
      : stream_call(js, read_fn, stream_obj, read_args, 1);
    
    rs->in_read = prev_in_read;
    rs->sync = false;

    if (is_err(result)) {
      ant_value_t destroyed = stream_error_or_destroy(js, priv, Ant_Error_ConsumeMarker(js, result));
      if (is_err(destroyed)) return destroyed;
    }

    if (!rs->reading) n = stream_rs_how_much(js, rs, n_orig, head_chunk);
    // a raw reader takes the data instead, so this read stays unanswered and must not block the next
    if (is_callable(priv->raw_reader)) rs->reading = false;
  }

  ant_value_t ret = n > 0 ? stream_rs_from_list(js, priv, n) : Ant_Value_Null;
  if (is_err(ret)) return ret;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ret);

  if (is_null(ret)) {
    rs->need_readable = rs->length <= rs->high_water_mark;
    n = 0;
  }

  if (rs->length == 0) {
    if (!rs->ended) rs->need_readable = true;
    if (n_orig != n && rs->ended) stream_rs_end(js, priv);
  }

  if (!is_null(ret) && !priv->error_emitted && !priv->close_emitted) {
    rs->data_emitted = true;
    stream_emit_data(js, priv, ret);
  }

  return ret;
}

static ant_value_t stream_readable_read_more_tick(ant_params_t) {
  stream_private_state_t *priv = stream_readable_of(nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (!priv) return Ant_Value_Undefined;

  stream_readable_state_t *rs = &priv->readable;
  while (
    !rs->reading && !rs->ended &&
    (rs->length < rs->high_water_mark || (stream_rs_flowing(rs) && rs->length == 0))
  ) {
    double length = rs->length;
    ant_value_t result = stream_rs_read(js, priv, 0, false);
    if (is_err(result)) {
      rs->reading_more = false;
      return result;
    }
    if (length == rs->length) break;
  }

  rs->reading_more = false;
  return Ant_Value_Undefined;
}

static ant_value_t stream_half_open_end_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_private_state(stream_obj);

  if (!priv || priv->destroyed || (priv->has_writable && priv->writable.ended)) return Ant_Value_Undefined;
  return stream_call_prop(js, stream_obj, "end", NULL, 0);
}

static ant_value_t stream_readable_emit_end(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_Undefined;

  stream_readable_state_t *rs = &priv->readable;
  rs->end_scheduled = false;

  if (stream_rs_errored(rs) || priv->close_emitted || rs->end_emitted || rs->length > 0) return Ant_Value_Undefined;

  rs->end_emitted = true;
  priv->is_readable = false;
  stream_emit_named(js, stream_obj, "end");
  if (priv->end_hook) priv->end_hook(js, stream_obj);

  bool writable_done = !priv->has_writable || priv->writable.finished;
  if (writable_done && stream_auto_destroy(priv))
    sv_call_native_this(js, js_stream_destroy, stream_obj, NULL, 0);
  else if (!writable_done && js_get(js, stream_obj, "allowHalfOpen") == Ant_Value_False)
    stream_next_tick(js, stream_half_open_end_tick, 1, stream_obj);

  return Ant_Value_Undefined;
}

static bool stream_iter_deliver(ant_t *js, stream_private_state_t *priv, ant_value_t chunk);

static ant_value_t stream_rs_add_chunk(ant_t *js, stream_private_state_t *priv, ant_value_t chunk, double size, bool add_to_front) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t stream_obj = priv->self;

  if (
    stream_rs_flowing(rs) && rs->length == 0 && !rs->sync &&
    eventemitter_listener_count_ref(stream_obj, &priv->data_event) > 0
  ) {
    rs->data_emitted = true;
    stream_emit_data(js, priv, chunk);
  } else if (
    priv->iter_waiter && !add_to_front && rs->length == 0 && !rs->sync &&
    eventemitter_listener_count_ref(stream_obj, &priv->readable_event) == 1 &&
    stream_iter_deliver(js, priv, chunk)
  ) {
  } else {
    ant_value_t added = add_to_front ? stream_buffer_unshift(js, priv, chunk) : stream_buffer_push_sized(js, priv, chunk, size);
    if (is_err(added)) return added;
    if (rs->need_readable) stream_rs_emit_readable(js, priv);
  }

  stream_rs_maybe_read_more(js, priv);
  return Ant_Value_Undefined;
}

static ant_value_t stream_rs_on_eof(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;
  if (rs->ended) return Ant_Value_Undefined;

  if (is_object_type(rs->decoder)) {
    ant_value_t tail = stream_readable_decode_chunk(js, rs, Ant_Value_Undefined, true);
    if (is_err(tail)) return tail;
    if (!is_undefined(tail) && !stream_value_is_empty_string(js, tail)) {
      ant_value_t pushed = stream_buffer_push(js, priv, tail);
      if (is_err(pushed)) return pushed;
    }
  }

  rs->ended = true;
  if (rs->sync) {
    stream_rs_emit_readable(js, priv);
    return Ant_Value_Undefined;
  }

  rs->need_readable = false;
  rs->emitted_readable = true;
  return stream_rs_emit_readable_now(js, priv);
}

static bool stream_encoding_is_utf8(const char *s, size_t len) {
  return (len == 4 && strncasecmp(s, "utf8", 4) == 0) || (len == 5 && strncasecmp(s, "utf-8", 5) == 0);
}

static bool stream_encoding_matches(ant_t *js, ant_value_t a, ant_value_t b) {
  size_t alen = 0, blen = 0;
  const char *as = vtype(a) == kTypeString ? js_getstr(js, a, &alen) : NULL;
  const char *bs = vtype(b) == kTypeString ? js_getstr(js, b, &blen) : NULL;

  if (!as || !bs) return false;
  if (alen == blen && strncasecmp(as, bs, alen) == 0) return true;
  return stream_encoding_is_utf8(as, alen) && stream_encoding_is_utf8(bs, blen);
}

static ant_value_t stream_view_to_buffer(ant_t *js, ant_value_t chunk) {
  if (vtype(chunk) == kTypeObject && ant_object_proto(js_obj_ptr(chunk)) == js->builtins.buffer_proto) return chunk;
  if (buffer_get_typedarray_data(chunk)) return buffer_byte_subarray(js, chunk, 0, SIZE_MAX);
  return stream_make_buffer(js, chunk, Ant_Value_Undefined);
}

static __attribute__((noinline)) ant_value_t stream_rs_add_slow(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding, bool add_to_front
) {
  stream_readable_state_t *rs = &priv->readable;
  ant_value_t result = Ant_Value_Undefined;
  bool raw_string = false;
  bool refused = false;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, chunk);
  GC_ROOT_PIN(js, encoding);

  if (!rs->object_mode && !is_null(chunk) && !is_undefined(chunk)) {
    if (vtype(chunk) == kTypeString) {
      if (is_undefined(encoding) || is_null(encoding))
        encoding = is_undefined(rs->default_encoding) ? js->builtins.stream_utf8 : rs->default_encoding;

      if (stream_encoding_matches(js, rs->encoding, encoding)) raw_string = true;
      else {
        chunk = stream_make_buffer(js, chunk, encoding);
        if (is_err(chunk)) { result = chunk; goto done; }
        if (add_to_front && vtype(rs->encoding) == kTypeString) {
          chunk = stream_call_prop(js, chunk, "toString", &rs->encoding, 1);
          if (is_err(chunk)) { result = chunk; goto done; }
          raw_string = true;
        }
      }
    } else if (vtype(chunk) == kTypeTypedArray || buffer_is_binary_source(chunk)) {
      chunk = stream_view_to_buffer(js, chunk);
      if (is_err(chunk)) { result = chunk; goto done; }
    } else {
      ant_value_t err = Ant_Error_ConsumeMarker(js, Ant_Error_CreateInvalidArgType(
        js, "chunk", "of type string or an instance of Buffer, TypedArray, or DataView", chunk
      ));
      result = stream_error_or_destroy(js, priv, err);
      goto done;
    }
  }

  if (is_null(chunk)) {
    rs->reading = false;
    result = stream_rs_on_eof(js, priv);
    goto done;
  }

  double size = rs->object_mode ? 1 : is_undefined(chunk) ? 0 : stream_chunk_size(js, chunk, false);
  if (!rs->object_mode && size <= 0) {
    if (!add_to_front) {
      rs->reading = false;
      stream_rs_maybe_read_more(js, priv);
    }
    goto done;
  }

  if (add_to_front) {
    if (rs->end_emitted) {
      result = stream_error_or_destroy(js, priv, stream_coded_error(
        js, "ERR_STREAM_UNSHIFT_AFTER_END_EVENT", "stream.unshift() after end event"
      ));
      goto done;
    }

    if (priv->destroyed || stream_rs_errored(rs)) { refused = true; goto done; }
    if (!rs->object_mode && is_object_type(rs->decoder) && vtype(chunk) != kTypeString) {
      chunk = stream_call_prop(js, chunk, "toString", &rs->encoding, 1);
      if (is_err(chunk)) { result = chunk; goto done; }
    }

    result = stream_rs_add_chunk(js, priv, chunk, size, true);
    goto done;
  }

  if (rs->ended) {
    result = stream_error_or_destroy(js, priv, stream_coded_error(
      js, "ERR_STREAM_PUSH_AFTER_EOF", "stream.push() after EOF"
    ));
    goto done;
  }

  if (priv->destroyed || stream_rs_errored(rs)) { refused = true; goto done; }
  rs->reading = false;

  if (is_object_type(rs->decoder) && !raw_string) {
    chunk = stream_readable_decode_chunk(js, rs, chunk, false);
    if (is_err(chunk)) { result = chunk; goto done; }
    if (!rs->object_mode && stream_value_is_empty_string(js, chunk)) {
      stream_rs_maybe_read_more(js, priv);
      goto done;
    }
    size = stream_chunk_size(js, chunk, rs->object_mode);
  }

  result = stream_rs_add_chunk(js, priv, chunk, size, false);

done:
  GC_ROOT_RESTORE(js, root_mark);
  if (is_err(result)) return result;
  if (refused) return Ant_Value_False;
  return Ant_Value_FromBool(!rs->ended && (rs->length < rs->high_water_mark || rs->length == 0));
}

static inline double stream_plain_buffer_size(ant_t *js, ant_value_t chunk) {
  if (vtype(chunk) != kTypeObject || ant_object_proto(js_obj_ptr(chunk)) != js->builtins.buffer_proto) return 0;
  TypedArrayData *ta = buffer_get_typedarray_data(chunk);
  return Ant_Buffer_ViewIsLive(ta) ? (double)ta->byte_length : 0;
}

static inline ant_value_t stream_rs_add(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding, bool add_to_front
) {
  stream_readable_state_t *rs = &priv->readable;
  double size = rs->object_mode ? !is_null(chunk) : stream_plain_buffer_size(js, chunk);
  
  if (
    size <= 0 || add_to_front || rs->ended ||
    priv->destroyed || stream_rs_errored(rs) || is_object_type(rs->decoder)
  ) return stream_rs_add_slow(js, priv, chunk, encoding, add_to_front);

  rs->reading = false;
  ant_value_t result = stream_rs_add_chunk(js, priv, chunk, size, false);
  if (is_err(result)) return result;
  
  return Ant_Value_FromBool(!rs->ended && (rs->length < rs->high_water_mark || rs->length == 0));
}

ant_value_t stream_readable_push_value(
  ant_t *js, ant_value_t stream_obj,
  ant_value_t chunk, ant_value_t encoding
) {
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  return priv ? stream_rs_add(js, priv, chunk, encoding, false) : Ant_Value_False;
}

static ant_value_t js_readable_push(ant_params_t) {
  stream_private_state_t *priv = stream_private_state(call_this);
  
  if (!priv) {
    ant_value_t checked = stream_require_this(js, call_this, "Readable");
    return is_err(checked) ? checked : Ant_Value_False;
  }

  ant_value_t chunk = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t encoding = nargs > 1 ? args[1] : Ant_Value_Undefined;
  
  return priv->has_readable ? stream_rs_add(js, priv, chunk, encoding, false) : Ant_Value_False;
}

static ant_value_t js_readable_unshift(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;

  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_False;

  ant_value_t chunk = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t encoding = nargs > 1 ? args[1] : Ant_Value_Undefined;
  return stream_rs_add(js, priv, chunk, encoding, true);
}

static ant_value_t js_readable_read(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;

  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_Null;

  double n = (double)NAN;
  if (nargs > 0 && !is_undefined(args[0])) {
    n = vtype(args[0]) == kTypeNumber ? Ant_Value_AsNumberUnchecked(args[0]) : js_to_number(js, args[0]);
    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    if (!isnan(n)) n = trunc(n);
  }

  return stream_rs_read(js, priv, n, false);
}

static ant_value_t stream_readable_apply_encoding(ant_t *js, stream_private_state_t *priv, ant_value_t encoding) {
  ant_value_t stream_obj = priv->self;
  ant_value_t decoder = string_decoder_create(js, encoding, Ant_Value_Undefined);
  if (is_err(decoder)) return decoder;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, decoder);

  ant_value_t normalized = js_get(js, decoder, "encoding");
  if (vtype(normalized) != kTypeString) normalized = js_tostring_val(js, encoding);
  if (is_err(normalized)) {
    GC_ROOT_RESTORE(js, root_mark);
    return normalized;
  }

  stream_store(js, priv, &priv->readable.decoder, decoder);
  stream_store(js, priv, &priv->readable.encoding, normalized);
  GC_ROOT_RESTORE(js, root_mark);

  ant_value_t redecoded = stream_readable_redecode_buffer(js, priv);
  if (is_err(redecoded)) return redecoded;

  return stream_obj;
}

static ant_value_t js_readable_set_encoding(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  ant_value_t encoding = nargs > 0 && !is_undefined(args[0]) ? args[0] : js->builtins.stream_utf8;

  if (is_err(stream_obj)) return stream_obj;
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return stream_obj;

  ant_value_t applied = stream_readable_apply_encoding(js, priv, encoding);
  return is_err(applied) ? applied : stream_obj;
}

static ant_value_t stream_readable_resume_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_Undefined;

  stream_readable_state_t *rs = &priv->readable;
  if (!rs->reading) {
    ant_value_t result = stream_rs_read(js, priv, 0, false);
    if (is_err(result)) return result;
  }

  rs->resume_scheduled = false;
  stream_emit_named(js, stream_obj, "resume");

  ant_value_t flowed = stream_rs_flow(js, priv);
  if (is_err(flowed)) return flowed;
  if (stream_rs_flowing(rs) && !rs->reading) return stream_rs_read(js, priv, 0, false);

  return Ant_Value_Undefined;
}

static void stream_rs_resume(ant_t *js, stream_private_state_t *priv) {
  stream_readable_state_t *rs = &priv->readable;

  if (!stream_rs_flowing(rs)) {
    rs->flowing = rs->readable_listening ? STREAM_TRI_FALSE : STREAM_TRI_TRUE;
    if (!rs->resume_scheduled) {
      rs->resume_scheduled = true;
      stream_next_tick(js, stream_readable_resume_tick, 1, priv->self);
    }
  }

  rs->paused = STREAM_TRI_FALSE;
  priv->paused = false;
}

static ant_value_t stream_readable_update_listening_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_Undefined;

  stream_readable_state_t *rs = &priv->readable;
  rs->readable_listening = eventemitter_listener_count(js, stream_obj, "readable") > 0;

  if (rs->resume_scheduled && rs->paused == STREAM_TRI_FALSE) rs->flowing = STREAM_TRI_TRUE;
  else if (eventemitter_listener_count(js, stream_obj, "data") > 0) stream_rs_resume(js, priv);
  else if (!rs->readable_listening) rs->flowing = STREAM_TRI_NULL;

  return Ant_Value_Undefined;
}

static ant_value_t stream_readable_read_zero_tick(ant_params_t) {
  stream_private_state_t *priv = stream_readable_of(nargs > 0 ? args[0] : Ant_Value_Undefined);
  return priv ? stream_rs_read(js, priv, 0, false) : Ant_Value_Undefined;
}

static ant_value_t js_readable_add(ant_native_params_t, ant_value_t call_this, bool once) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;
  if (nargs < 2) return js_mkerr(js, "on requires 2 arguments (event, listener)");

  ant_value_t key = stream_event_key(js, args[0]);
  if (is_err(key)) return key;
  
  if (!eventemitter_add_listener_val(js, stream_obj, key, args[1], once, false))
    return js_mkerr(js, "listener must be a function");

  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return stream_obj;
  stream_readable_state_t *rs = &priv->readable;

  if (stream_key_is_cstr(js, key, "data")) {
    rs->readable_listening = eventemitter_listener_count(js, stream_obj, "readable") > 0;
    if (rs->flowing != STREAM_TRI_FALSE) stream_rs_resume(js, priv);
  } else if (stream_key_is_cstr(js, key, "readable") && !rs->end_emitted && !rs->readable_listening) {
    rs->readable_listening = true;
    rs->need_readable = true;
    rs->flowing = STREAM_TRI_FALSE;
    rs->emitted_readable = false;
    if (rs->length > 0) stream_rs_emit_readable(js, priv);
    else if (!rs->reading) stream_next_tick(js, stream_readable_read_zero_tick, 1, stream_obj);
  }

  return stream_obj;
}

static ant_value_t js_readable_on(ant_params_t) {
  return js_readable_add(js, args, nargs, call_this, false);
}

static ant_value_t js_readable_once(ant_params_t) {
  return js_readable_add(js, args, nargs, call_this, true);
}

static ant_value_t stream_readable_remove(ant_native_params_t, ant_value_t call_this, const char *method, bool all) {
  
  ant_value_t remove = js_get(js, eventemitter_prototype(js), method);
  ant_value_t result = stream_call(js, remove, call_this, args, nargs);
  if (is_err(result)) return result;

  ant_value_t key = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (stream_readable_of(call_this) && ((all && is_undefined(key)) || stream_key_is_cstr(js, key, "readable")))
    stream_next_tick(js, stream_readable_update_listening_tick, 1, call_this);

  return result;
}

static ant_value_t js_readable_remove_listener(ant_params_t) {
  return stream_readable_remove(js, args, nargs, call_this, "removeListener", false);
}

static ant_value_t js_readable_remove_all_listeners(ant_params_t) {
  return stream_readable_remove(js, args, nargs, call_this, "removeAllListeners", true);
}

ant_value_t stream_readable_resume(ant_t *js, ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv) return stream_obj;
  if (!priv->has_readable) return stream_set_paused(js, priv, false);

  stream_rs_resume(js, priv);
  return stream_obj;
}

ant_value_t stream_readable_pause(ant_t *js, ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv) return stream_obj;
  if (!priv->has_readable) return stream_set_paused(js, priv, true);

  stream_readable_state_t *rs = &priv->readable;
  if (rs->flowing != STREAM_TRI_FALSE) {
    rs->flowing = STREAM_TRI_FALSE;
    stream_emit_named(js, stream_obj, "pause");
  }

  rs->paused = STREAM_TRI_TRUE;
  priv->paused = true;

  return stream_obj;
}

static ant_value_t js_readable_resume(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;
  return stream_readable_resume(js, stream_obj);
}

static ant_value_t js_readable_pause(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;
  return stream_readable_pause(js, stream_obj);
}

static ant_value_t js_readable_is_paused(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Readable");
  if (is_err(stream_obj)) return stream_obj;

  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv->has_readable) return Ant_Value_FromBool(priv->paused);
  return Ant_Value_FromBool(priv->readable.paused == STREAM_TRI_TRUE || priv->readable.flowing == STREAM_TRI_FALSE);
}

static ant_value_t js_writable__write(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(call_this);
  ant_value_t writev_fn = priv ? stream_priv_method(js, priv, STREAM_METHOD_WRITEV) : Ant_Value_Undefined;

  if (!is_callable(writev_fn))
    return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_METHOD_NOT_IMPLEMENTED", "The _write() method is not implemented");

  ant_value_t item = Ant_Object_Create(js);
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, item);
  js_set(js, item, "chunk", nargs > 0 ? args[0] : Ant_Value_Undefined);
  js_set(js, item, "encoding", nargs > 1 ? args[1] : Ant_Value_Undefined);

  ant_value_t chunks = Ant_Array_Create(js);
  GC_ROOT_PIN(js, chunks);
  js_arr_push(js, chunks, item);

  ant_value_t call_args[2] = { chunks, nargs > 2 ? args[2] : Ant_Value_Undefined };
  ant_value_t result = stream_call(js, writev_fn, call_this, call_args, 2);
  
  return result;
}

static ant_value_t js_writable__final(ant_params_t) {
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_call_callback(js, callback, NULL, 0);
  return Ant_Value_Undefined;
}

static stream_write_status_t stream_writable_start(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding,
  ant_value_t callback, double chunk_size
);

static ant_value_t stream_ws_begin_end(ant_t *js, stream_private_state_t *priv, ant_value_t callback);

static void stream_writable_set_length(stream_writable_state_t *ws, double length) {
  ws->length = length < 0 ? 0 : length;
}

static bool stream_writable_has_buffered(stream_writable_state_t *ws) {
  return ws->queue_head < ws->queue_len;
}

static bool stream_writable_enqueue(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding,
  ant_value_t callback, double chunk_size
) {
  stream_writable_state_t *ws = &priv->writable;

  if (ws->queue_len == ws->queue_cap && ws->queue_head > 0) {
    ws->queue_len -= ws->queue_head;
    memmove(ws->queue, ws->queue + ws->queue_head, ws->queue_len * sizeof(*ws->queue));
    ws->queue_head = 0;
  }

  if (ws->queue_len == ws->queue_cap) {
    uint32_t cap = ws->queue_cap ? ws->queue_cap * 2 : 8;
    stream_write_entry_t *queue = realloc(ws->queue, cap * sizeof(*queue));
    if (!queue) return false;
    ws->queue = queue;
    ws->queue_cap = cap;
  }

  ws->queue[ws->queue_len++] = (stream_write_entry_t){
    .chunk = chunk, .encoding = encoding,
    .callback = callback, .size = chunk_size,
  };

  gc_write_barrier(js, priv->obj, chunk);
  gc_write_barrier(js, priv->obj, encoding);
  gc_write_barrier(js, priv->obj, callback);
  
  return true;
}

static bool stream_writable_dequeue(stream_writable_state_t *ws, stream_write_entry_t *entry) {
  if (!stream_writable_has_buffered(ws)) return false;

  *entry = ws->queue[ws->queue_head++];
  if (ws->queue_head == ws->queue_len) ws->queue_head = ws->queue_len = 0;

  return true;
}

static void stream_writable_fail_buffered(ant_t *js, stream_private_state_t *priv, ant_value_t err) {
  stream_write_entry_t entry;

  while (stream_writable_dequeue(&priv->writable, &entry))
    if (is_callable(entry.callback)) stream_call_callback(js, entry.callback, &err, 1);

  stream_writable_set_length(&priv->writable, 0);
  priv->writable.need_drain = false;
}

static ant_value_t stream_writable_emit_drain(ant_params_t) {
  stream_emit_named(js, nargs > 0 ? args[0] : Ant_Value_Undefined, "drain");
  return Ant_Value_Undefined;
}

static ant_value_t stream_write_state_error(ant_t *js, bool ending) {
  return ending
    ? stream_coded_error(js, "ERR_STREAM_WRITE_AFTER_END", "write after end")
    : stream_coded_error(js, "ERR_STREAM_DESTROYED", "Cannot call write after a stream was destroyed");
}

static stream_write_status_t 
stream_writable_start_writev(ant_t *js, stream_private_state_t *priv, ant_value_t writev_fn);

static ant_value_t stream_writable_drain(ant_t *js, stream_private_state_t *priv) {
  stream_writable_state_t *ws = &priv->writable;
  
  ant_value_t stream_obj = priv->self;
  stream_write_entry_t entry;

  if (ws->draining) return Ant_Value_Undefined;
  ws->draining = true;

  while (!priv->destroyed && stream_writable_has_buffered(ws)) {
    if (ws->corked > 0) {
      ws->writing = false;
      break;
    }

    ant_value_t writev_fn = ws->queue_len - ws->queue_head > 1
      ? stream_priv_method(js, priv, STREAM_METHOD_WRITEV)
      : Ant_Value_Undefined;

    stream_write_status_t status;
    if (is_callable(writev_fn)) status = stream_writable_start_writev(js, priv, writev_fn);
    else {
      stream_writable_dequeue(ws, &entry);
      status = stream_writable_start(js, priv, entry.chunk, entry.encoding, entry.callback, entry.size);
    }

    if (status == STREAM_WRITE_COMPLETE) continue;
    if (status == STREAM_WRITE_THROWN) {
      ws->draining = false;
      return Ant_Exception_Current(js);
    }

    break;
  }

  ws->draining = false;

  if (!ws->writing && !stream_writable_has_buffered(ws) && ws->length <= 0 && ws->need_drain) {
    ws->need_drain = false;
    if (ws->sync) stream_next_tick(js, stream_writable_emit_drain, 1, stream_obj);
    else stream_emit_named(js, stream_obj, "drain");
  }

  if (!ws->writing && !stream_writable_has_buffered(ws) && ws->pending_final && !ws->final_started) {
    ant_value_t end_callback = ws->end_callback;
    ws->pending_final = false;
    stream_store(js, priv, &ws->end_callback, Ant_Value_Undefined);
    return stream_ws_begin_end(js, priv, end_callback);
  }

  return Ant_Value_Undefined;
}

static ant_value_t stream_writable_after_write(ant_t *js, stream_private_state_t *priv, ant_value_t err) {
  if (!priv->writable.write_pending) return Ant_Value_Undefined;

  ant_value_t stream_obj = priv->self;
  stream_writable_state_t *ws = &priv->writable;
  ant_value_t callback = ws->write_callback;

  ws->write_pending = false;
  ws->write_done_seq = ws->write_seq;
  stream_store(js, priv, &ws->write_callback, Ant_Value_Undefined);
  stream_writable_set_length(ws, ws->length - ws->write_size);
  if (!stream_writable_has_buffered(ws)) ws->writing = false;

  if (!is_undefined(err) && !is_null(err)) {
    ant_value_t destroy_args[1] = { err };

    ws->pending_final = false;
    ws->writing = false;

    stream_set_errored(js, priv, err);
    if (is_callable(callback)) stream_call_callback(js, callback, &err, 1);

    stream_writable_fail_buffered(js, priv, err);
    sv_call_native_this(js, js_stream_destroy, stream_obj, destroy_args, 1);

    return Ant_Value_Undefined;
  }

  if (is_callable(callback)) stream_call_callback(js, callback, NULL, 0);
  if (!stream_writable_has_buffered(ws) && !ws->need_drain && !ws->pending_final) return Ant_Value_Undefined;

  if (priv->destroyed && stream_writable_has_buffered(ws)) {
    stream_writable_fail_buffered(js, priv, stream_write_state_error(js, false));
    return Ant_Value_Undefined;
  }

  return stream_writable_drain(js, priv);
}

static ant_value_t stream_writable_onwrite(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(js_func_data(call_func));
  return priv ? stream_writable_after_write(js, priv, nargs > 0 ? args[0] : Ant_Value_Undefined) : Ant_Value_Undefined;
}

static ant_value_t stream_transform_write(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding, ant_value_t callback
);
static ant_value_t js_transform__write(ant_params_t);

static bool stream_is_buffer_encoding(ant_t *js, ant_value_t encoding) {
  if (encoding == js->builtins.stream_buffer) return true;
  size_t len = 0;
  const char *str = vtype(encoding) == kTypeString ? js_getstr(js, encoding, &len) : NULL;
  return str && len == 6 && memcmp(str, "buffer", 6) == 0;
}

static uint32_t stream_writable_begin(ant_t *js, stream_private_state_t *priv, ant_value_t callback, double size) {
  stream_writable_state_t *ws = &priv->writable;

  if (!is_callable(ws->onwrite))
    stream_store(js, priv, &ws->onwrite, js_heavy_mkfun(js, stream_writable_onwrite, priv->self));

  stream_store(js, priv, &ws->write_callback, callback);
  ws->write_size = size;
  ws->write_pending = true;
  ws->writing = true;
  return ++ws->write_seq;
}

static ant_value_t stream_writev_done(ant_params_t) {
  ant_value_t callbacks = stream_op_current(js, call_func)->call.callback;
  ant_offset_t len = js_arr_len(js, callbacks);

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t callback = js_arr_get(js, callbacks, i);
    if (is_callable(callback)) stream_call_callback(js, callback, args, nargs);
  }

  return Ant_Value_Undefined;
}

static stream_write_status_t stream_writable_start_writev(ant_t *js, stream_private_state_t *priv, ant_value_t writev_fn) {
  stream_writable_state_t *ws = &priv->writable;
  ant_value_t stream_obj = priv->self;
  ant_value_t chunks = Ant_Array_Create(js);
  ant_value_t callbacks = Ant_Array_Create(js);

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, chunks);
  GC_ROOT_PIN(js, callbacks);

  bool all_buffers = true;
  bool all_noop = true;
  double size = 0;

  for (uint32_t i = ws->queue_head; i < ws->queue_len; i++) {
    stream_write_entry_t *entry = &ws->queue[i];
    ant_value_t item = Ant_Object_Create(js);
    js_arr_push(js, chunks, item);
    js_set(js, item, "chunk", entry->chunk);
    js_set(js, item, "encoding", entry->encoding);
    js_arr_push(js, callbacks, entry->callback);
    all_buffers = all_buffers && stream_is_buffer_encoding(js, entry->encoding);
    all_noop = all_noop && !is_callable(entry->callback);
    size += entry->size;
  }

  setprop_cstr(js, chunks, "allBuffers", 10, Ant_Value_FromBool(all_buffers));
  ws->queue_head = ws->queue_len = 0;

  ant_value_t callback = all_noop ? Ant_Value_Undefined : stream_make_call(js, stream_writev_done, stream_obj, callbacks);
  uint32_t seq = stream_writable_begin(js, priv, callback, size);
  ant_value_t writev_args[2] = { chunks, ws->onwrite };

  bool prev_sync = ws->sync;
  ws->sync = true;
  ant_value_t result = stream_call(js, writev_fn, stream_obj, writev_args, 2);
  ws->sync = prev_sync;
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(result)) return STREAM_WRITE_THROWN;
  return (int32_t)(ws->write_done_seq - seq) >= 0 ? STREAM_WRITE_COMPLETE : STREAM_WRITE_PENDING;
}

static stream_write_status_t stream_writable_start(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding,
  ant_value_t callback, double chunk_size
) {
  stream_writable_state_t *ws = &priv->writable;
  ant_value_t stream_obj = priv->self;
  uint32_t seq = stream_writable_begin(js, priv, callback, chunk_size);

  ant_value_t write_fn = stream_priv_method(js, priv, STREAM_METHOD_WRITE);
  ant_value_t write_args[3] = { chunk, encoding, ws->onwrite };

  bool prev_sync = ws->sync;
  ws->sync = true;

  if (vtype(write_fn) == kTypeBuiltin && js_cfunc_same_entrypoint(write_fn, js_transform__write)) {
    ant_value_t result = stream_transform_write(js, priv, chunk, encoding, ws->onwrite);
    if (is_err(result)) {
      ws->sync = prev_sync;
      return STREAM_WRITE_THROWN;
    }
  } else if (is_callable(write_fn)) {
    ant_value_t result = stream_call(js, write_fn, stream_obj, write_args, 3);
    if (is_err(result)) {
      ws->sync = prev_sync;
      return STREAM_WRITE_THROWN;
    }
  } else stream_call_callback(js, ws->onwrite, NULL, 0);

  ws->sync = prev_sync;
  return (int32_t)(ws->write_done_seq - seq) >= 0 ? STREAM_WRITE_COMPLETE : STREAM_WRITE_PENDING;
}

static ant_value_t stream_errored_write_cb_tick(ant_params_t) {
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t error = nargs > 1 ? args[1] : Ant_Value_Undefined;
  if (is_callable(callback)) stream_call_callback(js, callback, &error, 1);
  return Ant_Value_Undefined;
}

static bool stream_is_buffer_instance(ant_t *js, ant_value_t chunk) {
  if (vtype(chunk) != kTypeObject || !buffer_get_typedarray_data(chunk)) return false;
  return ant_object_proto(js_obj_ptr(chunk)) == js->builtins.buffer_proto || js_instance_of_proto(js, chunk, js->builtins.buffer_proto);
}

static __attribute__((noinline)) ant_value_t stream_writable_prepare_slow(
  ant_t *js, stream_writable_state_t *ws,
  ant_value_t *chunk, ant_value_t *encoding, double *size
) {
  if (is_null(*chunk))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_STREAM_NULL_VALUES", "May not write null values to stream");

  *size = 1;
  if (ws->object_mode) return Ant_Value_Undefined;

  if (is_undefined(*encoding) || is_null(*encoding) || !js_truthy(js, *encoding)) *encoding = ws->default_encoding;
  else if (
    *encoding != js->builtins.stream_utf8 && !stream_is_buffer_encoding(js, *encoding) &&
    !Ant_Buffer_IsEncoding(js, *encoding)
  ) return Ant_Buffer_UnknownEncodingError(js, *encoding);

  double buffer_size = stream_plain_buffer_size(js, *chunk);
  if (buffer_size > 0) {
    *size = buffer_size;
    *encoding = js->builtins.stream_buffer;
    return Ant_Value_Undefined;
  }

  if (vtype(*chunk) == kTypeString) {
    if (!ws->decode_strings) {
      *size = stream_chunk_size(js, *chunk, false);
      return Ant_Value_Undefined;
    }
    ant_value_t buffer = stream_make_buffer(js, *chunk, *encoding);
    if (is_err(buffer)) return buffer;
    *chunk = buffer;
  } else if (!stream_is_buffer_instance(js, *chunk)) {
    if (!buffer_get_typedarray_data(*chunk) && !buffer_is_dataview(*chunk)) return Ant_Error_CreateInvalidArgType(
      js, "chunk", "of type string or an instance of Buffer, TypedArray, or DataView", *chunk
    );
    ant_value_t buffer = Ant_Buffer_FromView(js, *chunk);
    if (is_err(buffer)) return buffer;
    *chunk = buffer;
  }

  *encoding = js->builtins.stream_buffer;
  *size = stream_chunk_size(js, *chunk, false);
  return Ant_Value_Undefined;
}

static inline ant_value_t stream_writable_prepare(
  ant_t *js, stream_writable_state_t *ws,
  ant_value_t *chunk, ant_value_t *encoding, double *size
) {
  ant_value_t enc = *encoding;
  if (!ws->object_mode && (
    is_undefined(enc) || enc == js->builtins.stream_buffer ||
    enc == js->builtins.stream_utf8 || enc == ws->default_encoding
  )) {
    double buffer_size = stream_plain_buffer_size(js, *chunk);
    if (buffer_size > 0) {
      *size = buffer_size;
      *encoding = js->builtins.stream_buffer;
      return Ant_Value_Undefined;
    }
  }

  return stream_writable_prepare_slow(js, ws, chunk, encoding, size);
}

static ant_value_t stream_writable_write_impl(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding,
  ant_value_t callback, bool allow_after_end
) {
  stream_writable_state_t *ws = &priv->writable;

  double chunk_size = 1;
  ant_value_t prepared = stream_writable_prepare(js, ws, &chunk, &encoding, &chunk_size);
  if (is_err(prepared)) return prepared;
  
  if (!is_undefined(ws->errored) && !is_null(ws->errored)) {
    if (is_callable(callback)) stream_next_tick(js, stream_errored_write_cb_tick, 2, callback, ws->errored);
    return Ant_Value_False;
  }

  bool ending = !allow_after_end && ws->ended;
  if (ending || priv->destroyed) {
    ant_value_t err = stream_write_state_error(js, ending);
    stream_set_errored(js, priv, err);
    
    if (is_callable(callback)) stream_next_tick(js, stream_errored_write_cb_tick, 2, callback, err);
    else stream_emit_error(js, priv, err);
    
    return Ant_Value_False;
  }

  double length = ws->length + chunk_size;
  bool accepted = length < ws->high_water_mark;
  
  stream_writable_set_length(ws, length);
  if (!accepted) ws->need_drain = true;

  if (ws->writing || priv->constructing || ws->corked > 0) {
    if (!stream_writable_enqueue(js, priv, chunk, encoding, callback, chunk_size))
      return Ant_Error_CreateOutOfMemory(js);
  } else if (stream_writable_start(js, priv, chunk, encoding, callback, chunk_size) == STREAM_WRITE_THROWN)
    return Ant_Exception_Current(js);

  return Ant_Value_FromBool(accepted && !priv->destroyed);
}

static ant_value_t js_writable_write(ant_params_t) {
  ant_value_t encoding = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;

  stream_private_state_t *priv = stream_private_state(call_this);
  if (!priv) {
    ant_value_t stream_obj = stream_require_this(js, call_this, "Writable");
    return is_err(stream_obj) ? stream_obj : Ant_Value_False;
  }
  
  if (!priv->has_writable) return Ant_Value_False;
  
  if (is_callable(encoding)) {
    callback = encoding;
    encoding = Ant_Value_Null;
  }
  
  if (!is_callable(callback)) callback = Ant_Value_Undefined;
  return stream_writable_write_impl(js, priv, nargs > 0 ? args[0] : Ant_Value_Undefined, encoding, callback, false);
}

static ant_value_t stream_writable_finish_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_writable_of(stream_obj);
  if (!priv) return Ant_Value_Undefined;

  if (priv->destroyed) {
    if (is_callable(callback)) stream_call_callback(js, callback, NULL, 0);
    return Ant_Value_Undefined;
  }
  
  priv->writable.finished = true;
  if (is_callable(callback)) stream_call_callback(js, callback, NULL, 0);
  stream_emit_named(js, stream_obj, "finish");

  if (!priv->is_readable && stream_auto_destroy(priv))
    sv_call_native_this(js, js_stream_destroy, stream_obj, NULL, 0);

  return Ant_Value_Undefined;
}

static ant_value_t stream_writable_end_done(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  ant_value_t stream_obj = op->call.stream;
  ant_value_t callback = op->call.callback;
  ant_value_t err = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (!is_undefined(err) && !is_null(err)) {
    ant_value_t destroy_args[1] = { err };
    sv_call_native_this(js, js_stream_destroy, stream_obj, destroy_args, 1);
    if (is_callable(callback)) stream_call_callback(js, callback, &err, 1);
    return Ant_Value_Undefined;
  }

  stream_next_tick(js, stream_writable_finish_tick, 2, stream_obj, callback);
  return Ant_Value_Undefined;
}

static ant_value_t stream_ws_begin_end(ant_t *js, stream_private_state_t *priv, ant_value_t callback) {
  stream_writable_state_t *ws = &priv->writable;
  ant_value_t stream_obj = priv->self;
  ant_value_t done = stream_make_call(js, stream_writable_end_done, stream_obj, callback);
  if (is_err(done)) return done;

  ws->final_started = true;
  ws->pending_final = false;
  stream_store(js, priv, &ws->end_callback, Ant_Value_Undefined);
  
  ant_value_t final_fn = stream_priv_method(js, priv, STREAM_METHOD_FINAL);
  if (is_callable(final_fn)) stream_call(js, final_fn, stream_obj, &done, 1);
  else stream_call_callback(js, done, NULL, 0);

  return stream_obj;
}

static ant_value_t stream_writable_end_after_write(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  ant_value_t stream_obj = op->call.stream;
  ant_value_t callback = op->call.callback;
  ant_value_t err = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_private_state_t *priv = stream_writable_of(stream_obj);

  if (!is_undefined(err) && !is_null(err)) {
    ant_value_t destroy_args[1] = { err };
    sv_call_native_this(js, js_stream_destroy, stream_obj, destroy_args, 1);
    if (is_callable(callback)) stream_call_callback(js, callback, &err, 1);
    return Ant_Value_Undefined;
  }

  return priv ? stream_ws_begin_end(js, priv, callback) : Ant_Value_Undefined;
}

static ant_value_t stream_writable_uncork_all(ant_t *js, stream_private_state_t *priv) {
  if (priv->writable.corked <= 0) return Ant_Value_Undefined;
  priv->writable.corked = 0;
  return priv->writable.writing ? Ant_Value_Undefined : stream_writable_drain(js, priv);
}

static ant_value_t js_writable_end(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Writable");
  ant_value_t callback = Ant_Value_Undefined;
  ant_value_t chunk = Ant_Value_Undefined;
  ant_value_t encoding = Ant_Value_Undefined;

  if (is_err(stream_obj)) return stream_obj;
  if (nargs > 0 && is_callable(args[0])) callback = args[0];
  else {
    if (nargs > 0) chunk = args[0];
    if (nargs > 1 && is_callable(args[1])) callback = args[1];
    else if (nargs > 1) encoding = args[1];
    if (nargs > 2 && is_callable(args[2])) callback = args[2];
  }

  stream_private_state_t *priv = stream_writable_of(stream_obj);
  if (!priv || priv->writable.ended) {
    if (is_callable(callback)) stream_call_callback(js, callback, NULL, 0);
    return stream_obj;
  }

  stream_writable_state_t *ws = &priv->writable;
  if (!is_undefined(chunk) && !is_null(chunk)) {
    double chunk_size = 1;
    ant_value_t prepared = stream_writable_prepare(js, ws, &chunk, &encoding, &chunk_size);
    if (is_err(prepared)) return prepared;
  }

  ws->ended = true;

  if (!is_undefined(chunk) && !is_null(chunk)) {
    ant_value_t after_write = stream_make_call(js, stream_writable_end_after_write, stream_obj, callback);
    if (is_err(after_write)) return after_write;
    ant_value_t result = stream_writable_write_impl(js, priv, chunk, encoding, after_write, true);
    if (is_err(result)) return result;
    ant_value_t flushed = stream_writable_uncork_all(js, priv);
    return is_err(flushed) ? flushed : stream_obj;
  }

  ant_value_t flushed = stream_writable_uncork_all(js, priv);
  if (is_err(flushed)) return flushed;

  if ((ws->writing || priv->constructing) && !ws->final_started) {
    ws->pending_final = true;
    stream_store(js, priv, &ws->end_callback, callback);
    return stream_obj;
  }

  return stream_ws_begin_end(js, priv, callback);
}

static ant_value_t js_transform__transform(ant_params_t) {
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;
  ant_value_t cb_args[2];
  cb_args[0] = Ant_Value_Null;
  cb_args[1] = nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_call_callback(js, callback, cb_args, 2);
  return Ant_Value_Undefined;
}

static void stream_transform_release(ant_t *js, stream_private_state_t *priv, ant_value_t error) {
  ant_value_t callback = priv->transform_callback;
  priv->transform_parked = false;
  stream_store(js, priv, &priv->transform_callback, Ant_Value_Undefined);

  bool own_onwrite = callback == priv->writable.onwrite && priv->has_writable;
  bool failed = !is_undefined(error);
  if (own_onwrite) stream_writable_after_write(js, priv, error);
  else if (is_callable(callback)) stream_call(js, callback, priv->self, failed ? &error : NULL, failed ? 1 : 0);
}

static ant_value_t stream_transform_done(ant_params_t) {
  ant_value_t stream_obj = js_func_data(call_func);
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv || !priv->transform_pending) return Ant_Value_Undefined;

  priv->transform_pending = false;
  if (nargs > 0 && !is_null(args[0]) && !is_undefined(args[0])) {
    stream_transform_release(js, priv, args[0]);
    return Ant_Value_Undefined;
  }

  stream_readable_state_t *rs = &priv->readable;
  double length = rs->length;
  if (nargs > 1 && !is_null(args[1]) && !is_undefined(args[1]))
    stream_readable_push_value(js, stream_obj, args[1], Ant_Value_Undefined);

  if (!rs->ended && rs->length != length && rs->length >= rs->high_water_mark) priv->transform_parked = true;
  else stream_transform_release(js, priv, Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t js_transform__read(ant_params_t) {
  stream_private_state_t *priv = stream_private_state(call_this);
  if (priv && priv->transform_parked) stream_transform_release(js, priv, Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t stream_transform_write(
  ant_t *js, stream_private_state_t *priv,
  ant_value_t chunk, ant_value_t encoding, ant_value_t callback
) {
  ant_value_t stream_obj = priv->self;
  ant_value_t transform_fn = stream_priv_method(js, priv, STREAM_METHOD_TRANSFORM);

  if (!is_callable(priv->transform_done))
    stream_store(js, priv, &priv->transform_done, js_heavy_mkfun(js, stream_transform_done, stream_obj));

  stream_store(js, priv, &priv->transform_callback, callback);
  priv->transform_pending = true;

  ant_value_t call_args[3] = { chunk, encoding, priv->transform_done };
  return stream_call(js, transform_fn, stream_obj, call_args, 3);
}

static ant_value_t js_transform__write(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Transform");
  if (is_err(stream_obj)) return stream_obj;

  return stream_transform_write(
    js, stream_private_state(stream_obj),
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    nargs > 1 ? args[1] : js->builtins.stream_utf8,
    nargs > 2 ? args[2] : Ant_Value_Undefined
  );
}

static ant_value_t stream_transform_final_callback(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t stream_obj = op->call.stream;
  ant_value_t callback = op->call.callback;

  if (nargs > 0 && !is_null(args[0]) && !is_undefined(args[0])) {
    if (is_callable(callback)) stream_call(js, callback, stream_obj, &args[0], 1);
    return Ant_Value_Undefined;
  }

  if (nargs > 1 && !is_null(args[1]) && !is_undefined(args[1]))
    stream_readable_push_value(js, stream_obj, args[1], Ant_Value_Undefined);
  stream_readable_push_value(js, stream_obj, Ant_Value_Null, Ant_Value_Undefined);
  if (is_callable(callback)) stream_call(js, callback, stream_obj, NULL, 0);
  
  return Ant_Value_Undefined;
}

static ant_value_t js_transform__final(ant_params_t) {
  ant_value_t stream_obj = stream_require_this(js, call_this, "Transform");
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (is_err(stream_obj)) return stream_obj;
  ant_value_t flush_fn = stream_method(js, stream_obj, STREAM_METHOD_FLUSH);
  
  if (!is_callable(flush_fn)) {
    stream_readable_push_value(js, stream_obj, Ant_Value_Null, Ant_Value_Undefined);
    stream_call_callback(js, callback, NULL, 0);
    return Ant_Value_Undefined;
  }

  ant_value_t cb = stream_make_call(js, stream_transform_final_callback, stream_obj, callback);
  return is_err(cb) ? cb : stream_call(js, flush_fn, stream_obj, &cb, 1);
}

static ant_value_t js_passthrough__transform(ant_params_t) {
  return js_transform__transform(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
}

static void stream_finished_cleanup(ant_t *js, stream_finished_op_t *finished) {
  ant_value_t stream_obj = finished->stream;
  if (!is_object_type(stream_obj)) return;

  stream_remove_listener(js, stream_obj, "end", finished->on_finish);
  stream_remove_listener(js, stream_obj, "finish", finished->on_finish);
  stream_remove_listener(js, stream_obj, "close", finished->on_close);
  stream_remove_listener(js, stream_obj, "error", finished->on_error);
}

static ant_value_t stream_finished_fire(ant_t *js, stream_op_t *op, ant_value_t error) {
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  stream_finished_cleanup(js, &op->finished);

  if (is_undefined(error)) stream_call_callback(js, op->finished.callback, NULL, 0);
  else stream_call_callback(js, op->finished.callback, &error, 1);

  return Ant_Value_Undefined;
}

static bool stream_finished_pending(stream_op_t *op) {
  stream_private_state_t *priv = stream_private_state(op->finished.stream);
  if (!priv) return false;

  if (op->finished_readable && priv->has_readable && !priv->readable.end_emitted) return true;
  return op->finished_writable && priv->has_writable && !priv->writable.finished;
}

static ant_value_t stream_finished_on_finish(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (stream_finished_pending(op)) return Ant_Value_Undefined;
  return stream_finished_fire(js, op, Ant_Value_Undefined);
}

static ant_value_t stream_finished_on_close(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called || !stream_finished_pending(op)) return stream_finished_fire(js, op, Ant_Value_Undefined);
  return stream_finished_fire(js, op, stream_coded_error(js, "ERR_STREAM_PREMATURE_CLOSE", "Premature close"));
}

static ant_value_t stream_finished_on_error(ant_params_t) {
  return stream_finished_fire(js, stream_op_current(js, call_func), nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static ant_value_t stream_finished_register(
  ant_t *js, ant_value_t stream_obj, ant_value_t callback,
  bool readable, bool writable
) {
  if (!is_callable(callback)) callback = Ant_Function_Create(js_cfunc_noop);

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, finished, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t on_finish = js_heavy_mkfun(js, stream_finished_on_finish, state);
  ant_value_t on_close = js_heavy_mkfun(js, stream_finished_on_close, state);
  ant_value_t on_error = js_heavy_mkfun(js, stream_finished_on_error, state);

  op->finished_readable = readable;
  op->finished_writable = writable;
  op->finished.stream = stream_obj;
  op->finished.callback = callback;
  op->finished.on_finish = on_finish;
  op->finished.on_close = on_close;
  op->finished.on_error = on_error;
  stream_op_barrier(js, op);

  const char *const events[] = { "end", "finish", "close", "error" };
  const ant_value_t listeners[] = { on_finish, on_finish, on_close, on_error };
  
  for (size_t i = 0; i < countof(events); i++) {
    ant_value_t added = stream_add_listener(js, stream_obj, events[i], listeners[i], false);
    if (is_err(added)) return added;
  }

  return state;
}

static ant_value_t stream_finished_remove(ant_params_t) {
  stream_finished_cleanup(js, &stream_op_current(js, call_func)->finished);
  return Ant_Value_Undefined;
}

static ant_value_t js_stream_finished(ant_params_t) {
  if (nargs < 1 || !is_object_type(args[0])) return js_mkerr(js, "finished requires a stream");

  ant_value_t options = nargs > 2 && is_object_type(args[1]) && !is_callable(args[1]) ? args[1] : Ant_Value_Undefined;
  ant_value_t callback = is_undefined(options) ? (nargs > 1 ? args[1] : Ant_Value_Undefined) : args[2];

  ant_value_t state = stream_finished_register(
    js, args[0], callback,
    stream_get_option(js, options, "readable") != Ant_Value_False,
    stream_get_option(js, options, "writable") != Ant_Value_False
  );

  if (is_err(state)) return state;
  return js_heavy_mkfun(js, stream_finished_remove, state);
}

static ant_value_t stream_pipeline_done(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->called) return Ant_Value_Undefined;

  op->called = true;
  ant_value_t callback = op->pipeline.callback;

  if (nargs > 0 && !is_undefined(args[0])) stream_call_callback(js, callback, &args[0], 1);
  else stream_call_callback(js, callback, NULL, 0);

  return Ant_Value_Undefined;
}

static ant_value_t stream_pipeline_error(ant_params_t) {
  ant_value_t done = js_func_data(call_func);
  if (nargs > 0 && !is_undefined(args[0])) stream_call_callback(js, done, &args[0], 1);
  return Ant_Value_Undefined;
}

static ant_value_t stream_pipeline_schedule_done(ant_params_t) {
  stream_call_callback(js, nargs > 0 ? args[0] : Ant_Value_Undefined, NULL, 0);
  return Ant_Value_Undefined;
}

static ant_value_t js_stream_pipeline(ant_params_t) {
  int stream_count = nargs;
  ant_value_t callback = Ant_Value_Undefined;

  if (nargs > 0 && is_callable(args[nargs - 1])) {
    callback = args[nargs - 1];
    stream_count--;
  }
  
  if (!is_callable(callback)) callback = Ant_Function_Create(js_cfunc_noop);
  if (stream_count <= 0) return Ant_Value_Undefined;

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, pipeline, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->pipeline.callback = callback;
  stream_op_barrier(js, op);
  ant_value_t done = js_heavy_mkfun(js, stream_pipeline_done, state);

  if (stream_count < 2) {
    stream_next_tick(js, stream_pipeline_schedule_done, 1, done);
    return args[0];
  }

  for (int i = 0; i < stream_count - 1; i++) {
    ant_value_t registered = stream_finished_register(js, args[i], js_heavy_mkfun(js, stream_pipeline_error, done), true, i > 0);
    if (is_err(registered)) return registered;
    
    ant_value_t pipe_args[2] = { args[i + 1], Ant_Value_Undefined };
    ant_value_t piped = stream_call_prop(js, args[i], "pipe", pipe_args, 2);
    if (is_err(piped)) return piped;
  }

  ant_value_t registered = stream_finished_register(js, args[stream_count - 1], done, false, true);
  if (is_err(registered)) return registered;

  return args[stream_count - 1];
}

static ant_value_t stream_promise_callback(ant_params_t) {
  ant_value_t promise = js_func_data(call_func);
  if (nargs > 0 && !is_undefined(args[0])) js_reject_promise(js, promise, args[0]);
  else js_resolve_promise(js, promise, Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t js_stream_promises_finished(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);

  if (nargs < 1 || !is_object_type(args[0])) {
    js_reject_promise(js, promise, js_mkerr(js, "finished requires a stream"));
    return promise;
  }

  ant_value_t result = stream_finished_register(js, args[0], js_heavy_mkfun(js, stream_promise_callback, promise), true, true);
  if (is_err(result)) js_reject_promise(js, promise, result);

  return promise;
}

static ant_value_t stream_async_dispose_done(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t promise = op->dispose.promise;
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (is_undefined(error) || is_null(error) || error == op->dispose.error)
    js_resolve_promise(js, promise, Ant_Value_Undefined);
  else js_reject_promise(js, promise, error);

  return Ant_Value_Undefined;
}

static ant_value_t js_stream_async_dispose(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  ant_value_t stream_obj = stream_require_this(js, call_this, "stream");
  
  if (is_err(stream_obj)) {
    js_reject_promise(js, promise, stream_obj);
    return promise;
  }

  stream_private_state_t *priv = stream_private_state(stream_obj);
  bool ended = priv->has_readable ? priv->readable.end_emitted : priv->writable.finished;

  if (priv->destroyed) {
    ant_value_t errored = priv->has_readable ? priv->readable.errored : priv->writable.errored;
    if (!is_undefined(errored) && !is_null(errored)) js_reject_promise(js, promise, errored);
    else if (ended) js_resolve_promise(js, promise, Ant_Value_Undefined);
    else js_reject_promise(js, promise, stream_coded_error(js, "ERR_STREAM_PREMATURE_CLOSE", "Premature close"));
    
    return promise;
  }

  ant_value_t error = ended ? Ant_Value_Null : abort_signal_make_error(js, Ant_Value_Undefined);
  ant_value_t state;
  
  stream_op_t *op = stream_op_new(js, dispose, &state);
  if (!op) {
    js_reject_promise(js, promise, Ant_Error_ConsumeMarker(js, Ant_Error_CreateOutOfMemory(js)));
    return promise;
  }

  op->dispose.promise = promise;
  op->dispose.error = error;
  stream_op_barrier(js, op);
  
  ant_value_t done = js_heavy_mkfun(js, stream_async_dispose_done, state);
  ant_value_t registered = stream_finished_register(js, stream_obj, done, true, true);
  
  if (is_err(registered)) {
    js_reject_promise(js, promise, registered);
    return promise;
  }

  ant_value_t destroyed = stream_call_prop(js, stream_obj, "destroy", &error, 1);
  if (is_err(destroyed)) js_reject_promise(js, promise, destroyed);

  return promise;
}

static ant_value_t js_stream_promises_pipeline(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  ant_value_t *call_args = NULL;

  if (nargs <= 0) {
    js_resolve_promise(js, promise, Ant_Value_Undefined);
    return promise;
  }

  call_args = malloc((size_t)(nargs + 1) * sizeof(*call_args));
  if (!call_args) {
    js_reject_promise(js, promise, Ant_Error_ConsumeMarker(js, Ant_Error_CreateOutOfMemory(js)));
    return promise;
  }

  for (int i = 0; i < nargs; i++) call_args[i] = args[i];
  GC_ROOT_SAVE(root_mark, js);
  
  call_args[nargs] = js_heavy_mkfun(js, stream_promise_callback, promise);
  GC_ROOT_PIN(js, call_args[nargs]);
  
  ant_value_t result = js_stream_pipeline(js, call_args, nargs + 1, Ant_Value_Undefined, call_this, call_func);
  GC_ROOT_RESTORE(js, root_mark);

  free(call_args);
  if (is_err(result)) js_reject_promise(js, promise, result);

  return promise;
}

static void stream_release_reader(ant_t *js, stream_op_t *op) {
  ant_value_t reader = op->from.reader;
  if (!is_object_type(reader)) return;

  stream_op_store(js, op, &op->from.reader, Ant_Value_Undefined);
  stream_call_prop(js, reader, "releaseLock", NULL, 0);
}

static void stream_readable_from_fail(ant_t *js, stream_op_t *op, ant_value_t error) {
  GC_ROOT_SCOPE(root_mark, js);
  error = Ant_Error_ConsumeMarker(js, error);
  GC_ROOT_PIN(js, error);

  op->from_reading = false;
  stream_release_reader(js, op);
  if (stream_is_instance(op->from.readable)) stream_destroy(js, op->from.readable, error);

}

static bool stream_readable_from_push(ant_t *js, stream_op_t *op, bool done, ant_value_t value) {
  stream_private_state_t *priv = stream_readable_of(op->from.readable);

  if (!priv || priv->destroyed) {
    stream_release_reader(js, op);
    return false;
  }

  if (done) {
    op->from_reading = false;
    stream_release_reader(js, op);
    stream_rs_add(js, priv, Ant_Value_Null, Ant_Value_Undefined, false);
    return false;
  }

  if (is_null(value)) {
    ant_value_t err = js_mkerr_code(js, JS_ERR_TYPE, "ERR_STREAM_NULL_VALUES", "May not write null values to stream");
    stream_readable_from_fail(js, op, err);
    return false;
  }

  ant_value_t pushed = stream_rs_add(js, priv, value, Ant_Value_Undefined, false);
  if (is_err(pushed)) {
    stream_readable_from_fail(js, op, pushed);
    return false;
  }

  if (pushed == Ant_Value_True) return true;
  op->from_reading = false;
  return false;
}

static bool stream_readable_from_accept(ant_t *js, stream_op_t *op, ant_value_t result) {
  if (stream_is_destroyed(js, op->from.readable)) {
    stream_release_reader(js, op);
    return false;
  }

  if (!is_object_type(result)) {
    stream_readable_from_fail(js, op, Ant_Error_Create(js, JS_ERR_TYPE, "iterator result is not an object"));
    return false;
  }

  ant_value_t done = js_get(js, result, "done");
  if (is_err(done)) {
    stream_readable_from_fail(js, op, done);
    return false;
  }

  ant_value_t value = js_truthy(js, done) ? Ant_Value_Undefined : js_get(js, result, "value");
  if (is_err(value)) {
    stream_readable_from_fail(js, op, value);
    return false;
  }

  return stream_readable_from_push(js, op, js_truthy(js, done), value);
}

static void stream_readable_from_step(ant_t *js, ant_value_t state);

static ant_value_t stream_readable_from_on_result(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (stream_readable_from_accept(js, stream_op(state), nargs > 0 ? args[0] : Ant_Value_Undefined))
    stream_readable_from_step(js, state);
  return Ant_Value_Undefined;
}

static ant_value_t stream_readable_from_on_value(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (stream_readable_from_push(js, stream_op(state), false, nargs > 0 ? args[0] : Ant_Value_Undefined))
    stream_readable_from_step(js, state);
  return Ant_Value_Undefined;
}

static ant_value_t stream_readable_from_reject(ant_params_t) {
  ant_value_t error = nargs > 0 ? args[0] : Ant_Error_Create(js, JS_ERR_GENERIC, "stream iteration failed");
  stream_readable_from_fail(js, stream_op_current(js, call_func), error);
  return Ant_Value_Undefined;
}

static int stream_readable_from_await(ant_t *js, ant_value_t state, ant_value_t value, ant_cfunc_t on_value) {
  stream_op_t *op = stream_op(state);
  bool native_promise = vtype(value) == kTypePromise;

  ant_value_t then_fn = !native_promise && is_object_type(value) ? js_getprop_fallback(js, value, "then") : Ant_Value_Undefined;
  if (is_err(then_fn)) {
    stream_readable_from_fail(js, op, then_fn);
    return -1;
  }
  
  if (!native_promise && !is_callable(then_fn)) return 0;
  ant_value_t *resolved = on_value == stream_readable_from_on_result ? &op->from.on_result : &op->from.on_value;
  
  if (!is_callable(*resolved)) 
    stream_op_store(js, op, resolved, js_heavy_mkfun(js, on_value, state));
  
  if (!is_callable(op->from.on_reject)) 
    stream_op_store(js, op, &op->from.on_reject, js_heavy_mkfun(js, stream_readable_from_reject, state));

  ant_value_t callbacks[2] = { *resolved, op->from.on_reject };
  ant_value_t awaited = native_promise ? js_promise_assimilate_awaitable(js, value) : value;
  
  ant_value_t result = is_err(awaited) ? awaited
    : native_promise ? js_promise_react(js, awaited, callbacks[0], callbacks[1])
    : stream_call(js, then_fn, value, callbacks, 2);

  if (is_err(result)) {
    stream_readable_from_fail(js, op, result);
    return -1;
  }

  if (native_promise) promise_mark_handled(result);
  return 1;
}

static void stream_readable_from_step(ant_t *js, ant_value_t state) {
  stream_op_t *op = stream_op(state);

  for (;;) {
    stream_private_state_t *priv = stream_readable_of(op->from.readable);
    if (!priv || priv->destroyed) {
      stream_release_reader(js, op);
      return;
    }

    if (stream_op_extra(op, from)->mode == STREAM_FROM_VALUE) {
      op->from_reading = false;
      stream_rs_add(js, priv, op->from.source, Ant_Value_Undefined, false);
      stream_rs_add(js, priv, Ant_Value_Null, Ant_Value_Undefined, false);
      return;
    }

    if (stream_op_extra(op, from)->mode == STREAM_FROM_ARRAY) {
      if (!ant_protector_intact(js, ANT_PROTECTOR_ARRAY_ITERATION)) {
        ant_value_t iterator = js_array_iterator_at(js, op->from.source, stream_op_extra(op, from)->index);
        if (is_err(iterator)) {
          stream_readable_from_fail(js, op, iterator);
          return;
        }
        stream_op_store(js, op, &op->from.iterator, iterator);
        ant_value_t next_fn = js_get(js, iterator, "next");
        if (is_err(next_fn)) {
          stream_readable_from_fail(js, op, next_fn);
          return;
        }
        stream_op_store(js, op, &op->from.next, next_fn);
        stream_op_extra(op, from)->advance = js_iter_find_advance(js, iterator, next_fn);
        stream_op_extra(op, from)->mode = STREAM_FROM_SYNC;
        continue;
      }

      ant_value_t source = op->from.source;
      if (stream_op_extra(op, from)->index >= (uint32_t)js_arr_len(js, source)) {
        stream_readable_from_push(js, op, true, Ant_Value_Undefined);
        return;
      }

      ant_value_t value = js_arr_get(js, source, stream_op_extra(op, from)->index++);
      if (Ant_Exception_Pending(js)) {
        stream_readable_from_fail(js, op, Ant_Exception_Current(js));
        return;
      }

      int awaited = stream_readable_from_await(js, state, value, stream_readable_from_on_value);
      if (awaited != 0) return;
      if (!stream_readable_from_push(js, op, false, value)) return;
      continue;
    }

    if (stream_op_extra(op, from)->mode == STREAM_FROM_SYNC && stream_op_extra(op, from)->advance) {
      iterator_t it = { op->from.iterator, op->from.next, stream_op_extra(op, from)->advance };
      ant_value_t value = Ant_Value_Undefined;

      if (!js_iter_next(js, &it, &value)) {
        if (Ant_Exception_Pending(js)) stream_readable_from_fail(js, op, Ant_Exception_Current(js));
        else stream_readable_from_push(js, op, true, Ant_Value_Undefined);
        return;
      }

      int awaited = stream_readable_from_await(js, state, value, stream_readable_from_on_value);
      if (awaited != 0) return;
      if (!stream_readable_from_push(js, op, false, value)) return;
      continue;
    }

    const char *method = stream_op_extra(op, from)->mode == STREAM_FROM_READER ? "read" : "next";
    ant_value_t next_result = stream_call_prop(js, op->from.iterator, method, NULL, 0);
    if (is_err(next_result)) {
      stream_readable_from_fail(js, op, next_result);
      return;
    }

    if (stream_op_extra(op, from)->mode != STREAM_FROM_SYNC) {
      int awaited = stream_readable_from_await(js, state, next_result, stream_readable_from_on_result);
      if (awaited != 0) return;
      if (!stream_readable_from_accept(js, op, next_result)) return;
      continue;
    }

    if (!is_object_type(next_result)) {
      stream_readable_from_accept(js, op, next_result);
      return;
    }

    ant_value_t done = js_get(js, next_result, "done");
    if (is_err(done)) {
      stream_readable_from_fail(js, op, done);
      return;
    }

    ant_value_t value = js_truthy(js, done) ? Ant_Value_Undefined : js_get(js, next_result, "value");
    if (is_err(value)) {
      stream_readable_from_fail(js, op, value);
      return;
    }

    if (!js_truthy(js, done)) {
      int awaited = stream_readable_from_await(js, state, value, stream_readable_from_on_value);
      if (awaited != 0) return;
    }

    if (!stream_readable_from_push(js, op, js_truthy(js, done), value)) return;
  }
}

static ant_value_t stream_readable_from_read_state(ant_t *js, ant_value_t state) {
  stream_op_t *op = stream_op(state);
  if (!op || op->from_reading) return Ant_Value_Undefined;

  op->from_reading = true;
  stream_readable_from_step(js, state);

  return Ant_Value_Undefined;
}

static ant_value_t stream_readable_from_read(ant_params_t) {
  return stream_readable_from_read_state(js, js_func_data(call_func));
}

static ant_value_t stream_settle_callback(
  ant_t *js, ant_value_t result,
  ant_value_t callback, ant_value_t error, bool fixed
);

static ant_value_t stream_readable_from_destroy(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t iterator = op->from.iterator;
  ant_value_t reader = op->from.reader;

  if (is_object_type(reader)) {
    bool has_error = !is_null(error) && !is_undefined(error);
    ant_value_t cancelled = stream_call_prop(js, reader, "cancel", &error, has_error ? 1 : 0);
    stream_release_reader(js, op);
    return stream_settle_callback(js, cancelled, callback, error, true);
  }

  if (is_object_type(iterator) && stream_op_extra(op, from)->mode != STREAM_FROM_READER) {
    ant_value_t returned = stream_call_prop(js, iterator, "return", NULL, 0);
    if (is_err(returned)) Ant_Error_ConsumeMarker(js, returned);
    else if (vtype(returned) == kTypePromise) promise_mark_handled(returned);
  }

  stream_call_callback(js, callback, &error, 1);
  return Ant_Value_Undefined;
}

static void stream_readable_from_attach(ant_t *js, ant_value_t readable, ant_value_t state) {
  ant_value_t read_fn = js_heavy_mkfun(js, stream_readable_from_read, state);
  stream_private_state_t *priv = stream_private_state(readable);

  if (priv) {
    stream_store(js, priv, &priv->from_read, read_fn);
    stream_store(js, priv, &priv->from_state, state);
  }

  js_set(js, readable, "_read", read_fn);
}

static ant_value_t stream_readable_from_options(ant_t *js, ant_value_t opts) {
  ant_value_t options = Ant_Object_CreateBare(js);
  if (is_object_type(opts)) js_set_proto_init(options, opts);

  if (vtype(stream_get_option(js, opts, "objectMode")) == kTypeUndefined) js_set(js, options, "objectMode", Ant_Value_True);
  if (vtype(stream_get_option(js, opts, "highWaterMark")) == kTypeUndefined) js_set(js, options, "highWaterMark", Ant_Value_FromNumber(1));

  return options;
}

static ant_value_t stream_readable_from_source(ant_t *js, ant_value_t source, ant_value_t options) {
  stream_from_mode_t mode = STREAM_FROM_VALUE;
  
  ant_value_t iterator = Ant_Value_Undefined;
  ant_value_t reader = Ant_Value_Undefined;
  ant_value_t readable = Ant_Value_Undefined;
  ant_value_t state = Ant_Value_Undefined;
  ant_value_t next_fn = Ant_Value_Undefined;
  
  js_iter_advance_fn advance = NULL;
  stream_op_t *op = NULL;

  GC_ROOT_SCOPE(root_mark, js);
  
  GC_ROOT_PIN(js, source);
  GC_ROOT_PIN(js, options);
  GC_ROOT_PIN(js, iterator);
  GC_ROOT_PIN(js, next_fn);
  GC_ROOT_PIN(js, reader);
  GC_ROOT_PIN(js, readable);

  bool is_value = vtype(source) == kTypeString ||
    (is_object_type(source) && js_instance_of_proto(js, source, js->builtins.buffer_proto));

  if (!is_value) {
    bool iterable = is_object_type(source) && !rs_is_stream(source);
    ant_value_t async_fn = iterable ? js_get_sym(js, source, js->sym.asyncIterator_sym) : Ant_Value_Undefined;
    if (is_err(async_fn)) return async_fn;

    ant_value_t sync_fn = !is_callable(async_fn) && iterable
      ? js_get_sym(js, source, js->sym.iterator_sym)
      : Ant_Value_Undefined;
    if (is_err(sync_fn)) return sync_fn;

    ant_value_t reader_fn = !is_callable(async_fn) && !is_callable(sync_fn) && is_object_type(source)
      ? js_get(js, source, "getReader")
      : Ant_Value_Undefined;
    if (is_err(reader_fn)) return reader_fn;

    if (is_callable(async_fn) || is_callable(sync_fn)) {
      mode = is_callable(async_fn) ? STREAM_FROM_ASYNC : STREAM_FROM_SYNC;
      iterator = stream_call(js, is_callable(async_fn) ? async_fn : sync_fn, source, NULL, 0);
      if (is_err(iterator)) return iterator;
      if (mode == STREAM_FROM_SYNC && is_object_type(iterator)) {
        next_fn = js_get(js, iterator, "next");
        if (is_err(next_fn)) return next_fn;
        advance = js_iter_find_advance(js, iterator, next_fn);
      }
    } else if (is_callable(reader_fn)) {
      mode = STREAM_FROM_READER;
      reader = stream_call(js, reader_fn, source, NULL, 0);
      if (is_err(reader)) return reader;
      iterator = reader;
    } else {
      return Ant_Error_CreateInvalidArgType(js, "iterable", "an instance of Iterable", source);
    }
  }

  readable = stream_construct(js, js->builtins.readable_proto, options, stream_init_readable, Ant_Value_Undefined);
  if (is_err(readable)) return readable;

  op = stream_op_new(js, from, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  stream_op_extra(op, from)->mode = mode == STREAM_FROM_SYNC && vtype(source) == kTypeArray &&
    js_iter_is_array_values(iterator, next_fn, source) &&
    ant_protector_intact(js, ANT_PROTECTOR_ARRAY_ITERATION)
    ? STREAM_FROM_ARRAY : mode;
  
  op->from.readable = readable;
  op->from.source = source;
  op->from.iterator = iterator;
  op->from.reader = reader;
  op->from.next = next_fn;
  stream_op_extra(op, from)->advance = advance;
  stream_op_barrier(js, op);

  stream_readable_from_attach(js, readable, state);
  js_set(js, readable, "_destroy", js_heavy_mkfun(js, stream_readable_from_destroy, state));
  return readable;
}

static ant_value_t js_readable_from(ant_params_t) {
  ant_value_t options = stream_readable_from_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  return stream_readable_from_source(js, nargs > 0 ? args[0] : Ant_Value_Undefined, options);
}

static ant_value_t js_readable_from_web(ant_params_t) {
  return stream_readable_from_source(js, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined);
}

static bool stream_to_web_close(ant_t *js, stream_op_t *op) {
  if (op->web_closed) return false;
  op->web_closed = true;

  stream_web_op_t *web = &op->web;
  if (!is_object_type(web->source)) return true;

  stream_remove_listener(js, web->source, "data", web->on_data);
  stream_remove_listener(js, web->source, "end", web->on_end);
  stream_remove_listener(js, web->source, "error", web->on_error);

  return true;
}

static ant_value_t stream_to_web_chunk(ant_t *js, ant_value_t source, ant_value_t chunk) {
  stream_private_state_t *priv = stream_readable_of(source);
  if (priv && priv->readable.object_mode) return chunk;
  if (!stream_is_buffer_instance(js, chunk)) return chunk;

  TypedArrayData *ta = buffer_get_typedarray_data(chunk);
  return create_typed_array_with_buffer(
    js, TYPED_ARRAY_UINT8, ta->buffer, ta->byte_offset, ta->length,
    js->builtins.typedarray_protos[TYPED_ARRAY_UINT8], js_get_slot(chunk, SLOT_DATA), ta->length_tracking
  );
}

static ant_value_t stream_to_web_on_data(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->web_closed) return Ant_Value_Undefined;

  ant_value_t chunk = stream_to_web_chunk(js, op->web.source, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(chunk)) return chunk;
  
  return rs_controller_enqueue(js, op->web.controller, chunk);
}

static ant_value_t stream_to_web_on_end(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (stream_to_web_close(js, op)) rs_controller_close(js, op->web.controller);
  return Ant_Value_Undefined;
}

static ant_value_t stream_to_web_on_error(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Error_Create(js, JS_ERR_GENERIC, "stream error");
  if (stream_to_web_close(js, op)) readable_stream_error(js, op->web.stream, error);
  return Ant_Value_Undefined;
}

static ant_value_t stream_to_web_cancel(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t source = op->web.source;
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (!stream_to_web_close(js, op) || !is_object_type(source)) return Ant_Value_Undefined;

  ant_value_t destroy_fn = js_getprop_fallback(js, source, "destroy");
  if (!is_callable(destroy_fn)) return Ant_Value_Undefined;

  ant_value_t cancel_result = stream_call(js, destroy_fn, source, &reason, 1);
  return is_err(cancel_result) ? cancel_result : Ant_Value_Undefined;
}

static ant_value_t stream_readable_to_web(ant_t *js, ant_value_t source) {
  if (!is_object_type(source))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Readable.toWeb requires a stream");

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, web, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  stream_op_store(js, op, &op->web.source, source);
  ant_value_t web_stream = rs_create_stream(js, Ant_Value_Undefined, js_heavy_mkfun(js, stream_to_web_cancel, state), 1.0);
  if (is_err(web_stream)) return web_stream;

  ant_value_t controller = rs_stream_controller(js, web_stream);
  ant_value_t on_data = js_heavy_mkfun(js, stream_to_web_on_data, state);
  ant_value_t on_end = js_heavy_mkfun(js, stream_to_web_on_end, state);
  ant_value_t on_error = js_heavy_mkfun(js, stream_to_web_on_error, state);

  op->web.stream = web_stream;
  op->web.controller = controller;
  op->web.on_data = on_data;
  op->web.on_end = on_end;
  op->web.on_error = on_error;
  stream_op_barrier(js, op);

  stream_add_listener(js, source, "data", on_data, false);
  stream_add_listener(js, source, "end", on_end, true);
  stream_add_listener(js, source, "error", on_error, true);

  stream_call_prop(js, source, "resume", NULL, 0);
  return web_stream;
}

static ant_value_t js_readable_to_web(ant_params_t) {
  return stream_readable_to_web(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static ant_value_t stream_iter_resolved(ant_t *js, ant_value_t value) {
  ant_value_t promise = js_mkpromise(js);
  js_resolve_promise(js, promise, value);
  return promise;
}

static ant_value_t stream_iter_rejected(ant_t *js, ant_value_t error) {
  ant_value_t promise = js_mkpromise(js);
  js_reject_promise(js, promise, error);
  return promise;
}

typedef enum {
  STREAM_ITER_FINISH_RETURN,
  STREAM_ITER_FINISH_END,
  STREAM_ITER_FINISH_ERROR,
} stream_iter_finish_t;

typedef enum {
  STREAM_ITER_WAIT,
  STREAM_ITER_FULFILL,
  STREAM_ITER_REJECT,
} stream_iter_step_t;

static void stream_iter_unwait(stream_op_t *op) {
  stream_private_state_t *priv = stream_op_extra(op, iter)->priv;
  if (priv && priv->iter_waiter == op) priv->iter_waiter = NULL;
}

static void stream_iter_shift(ant_t *js, stream_op_t *op) {
  ant_value_t overflow = op->iter.overflow;
  stream_iter_extra_t *extra = stream_op_extra(op, iter);
  ant_offset_t len = vtype(overflow) == kTypeArray ? js_arr_len(js, overflow) : 0;

  if (extra->head >= len) {
    op->iter.pending = Ant_Value_Undefined;
    return;
  }

  stream_op_store(js, op, &op->iter.pending, js_arr_get(js, overflow, extra->head++));
  if (extra->head < len) return;

  js_arr_set_dense_length(js, overflow, 0);
  extra->head = 0;
}

static void stream_iter_detach(ant_t *js, stream_op_t *op) {
  if (op->iter_detached) return;
  op->iter_detached = true;
  stream_iter_unwait(op);

  stream_iter_op_t *iter = &op->iter;
  stream_remove_listener(js, iter->stream, "readable", iter->on_readable);
  stream_remove_listener(js, iter->stream, "end", iter->on_end);
  stream_remove_listener(js, iter->stream, "error", iter->on_error);
  stream_remove_listener(js, iter->stream, "close", iter->on_close);
}

static ant_value_t stream_iter_read(ant_t *js, stream_op_t *op) {
  ant_value_t stream_obj = op->iter.stream;
  if (stream_is_destroyed(js, stream_obj)) return Ant_Value_Null;

  ant_value_t read = js_get_cached(js, stream_obj, "read", 4, &stream_op_extra(op, iter)->read_cache);
  stream_private_state_t *priv = stream_readable_of(stream_obj);

  if (priv && vtype(read) == kTypeBuiltin && js_cfunc_same_entrypoint(read, js_readable_read))
    return stream_rs_read(js, priv, (double)NAN, true);
  return is_callable(read) ? stream_call(js, read, stream_obj, NULL, 0) : Ant_Value_Null;
}

static ant_value_t stream_iter_finish(ant_t *js, stream_op_t *op, stream_iter_finish_t how) {
  op->iter_finished = true;
  stream_iter_detach(js, op);

  ant_value_t stream_obj = op->iter.stream;
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  bool auto_destroy = !priv || priv->readable.auto_destroy;

  bool destroy =
    how == STREAM_ITER_FINISH_ERROR ? auto_destroy :
    how == STREAM_ITER_FINISH_END ? auto_destroy && !op->iter_keep_open :
    !op->iter_keep_open;

  if (!destroy || stream_is_destroyed(js, stream_obj)) return Ant_Value_Undefined;
  return stream_call_prop(js, stream_obj, "destroy", NULL, 0);
}

static stream_iter_step_t stream_iter_step(ant_t *js, stream_op_t *op, ant_value_t *out) {
  if (op->iter_finished) {
    *out = js_iter_result(js, false, Ant_Value_Undefined);
    return STREAM_ITER_FULFILL;
  }

  ant_value_t chunk = stream_iter_read(js, op);
  if (!is_err(chunk) && !is_null(chunk)) {
    *out = js_iter_result(js, true, chunk);
    return STREAM_ITER_FULFILL;
  }

  if (!is_err(chunk) && !op->iter_has_error && !op->iter_ended) return STREAM_ITER_WAIT;

  GC_ROOT_SCOPE(root_mark, js);
  bool errored = is_err(chunk) || op->iter_has_error;
  ant_value_t error = is_err(chunk) ? js_take_thrown(js, chunk) : op->iter.error;
  GC_ROOT_PIN(js, error);

  ant_value_t destroyed = stream_iter_finish(js, op, errored ? STREAM_ITER_FINISH_ERROR : STREAM_ITER_FINISH_END);
  if (!errored && is_err(destroyed)) {
    error = js_take_thrown(js, destroyed);
    errored = true;
  }

  *out = errored ? error : js_iter_result(js, false, Ant_Value_Undefined);
  return errored ? STREAM_ITER_REJECT : STREAM_ITER_FULFILL;
}

static void stream_iter_settle_return(ant_t *js, stream_op_t *op, ant_value_t request) {
  ant_value_t promise = js_arr_get(js, request, 0);
  ant_value_t value = js_arr_get(js, request, 1);
  ant_value_t destroyed = op->iter_finished ? Ant_Value_Undefined : stream_iter_finish(js, op, STREAM_ITER_FINISH_RETURN);

  if (is_err(destroyed)) js_reject_promise(js, promise, js_take_thrown(js, destroyed));
  else js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, true));
}

static void stream_iter_drain(ant_t *js, stream_op_t *op) {
  if (op->iter_draining) return;
  op->iter_draining = true;

  for (ant_value_t request; !is_undefined(request = op->iter.pending); stream_iter_shift(js, op)) {
    if (vtype(request) == kTypeArray) {
      stream_iter_settle_return(js, op, request);
      continue;
    }

    ant_value_t result = Ant_Value_Undefined;
    stream_iter_step_t step = stream_iter_step(js, op, &result);
    if (step == STREAM_ITER_WAIT) {
      stream_private_state_t *priv = stream_op_extra(op, iter)->priv;
      if (priv && !op->iter_detached) priv->iter_waiter = op;
      break;
    }

    GC_ROOT_SCOPE(step_mark, js);
    GC_ROOT_PIN(js, result);
    if (step == STREAM_ITER_REJECT) js_reject_promise(js, request, result);
    else js_resolve_promise(js, request, result);
  }

  if (is_undefined(op->iter.pending)) stream_iter_unwait(op);
  op->iter_draining = false;
}

static bool stream_iter_deliver(ant_t *js, stream_private_state_t *priv, ant_value_t chunk) {
  stream_op_t *op = priv->iter_waiter;
  ant_value_t request = op->iter.pending;
  if (op->iter_draining || op->iter_finished || vtype(request) != kTypePromise) return false;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, chunk);
  GC_ROOT_PIN(js, request);

  if (!priv->error_emitted && !priv->close_emitted) {
    priv->readable.data_emitted = true;
    stream_emit_data(js, priv, chunk);
  }

  stream_iter_shift(js, op);
  js_resolve_promise(js, request, js_iter_result(js, true, chunk));
  stream_iter_drain(js, op);

  return true;
}

static ant_value_t stream_iter_enqueue(ant_t *js, stream_op_t *op, ant_value_t promise, ant_value_t request) {
  if (is_err(promise)) return promise;
  if (is_err(request)) return request;

  if (is_undefined(op->iter.pending)) stream_op_store(js, op, &op->iter.pending, request);
  else {
    if (vtype(op->iter.overflow) != kTypeArray) stream_op_store(js, op, &op->iter.overflow, Ant_Array_Create(js));
    js_arr_push(js, op->iter.overflow, request);
  }

  stream_iter_drain(js, op);
  return promise;
}

static ant_value_t stream_iter_on_readable(ant_params_t) {
  stream_iter_drain(js, stream_op_current(js, call_func));
  return Ant_Value_Undefined;
}

static ant_value_t stream_iter_on_end(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  op->iter_ended = true;
  stream_iter_drain(js, op);
  return Ant_Value_Undefined;
}

static ant_value_t stream_iter_on_error(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_op_store(js, op, &op->iter.error, nargs > 0 ? args[0] : Ant_Value_Undefined);
  op->iter_has_error = true;
  stream_iter_drain(js, op);
  return Ant_Value_Undefined;
}

static ant_value_t stream_iter_on_close(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_private_state_t *priv = stream_readable_of(op->iter.stream);
  
  if (!op->iter_has_error && priv && !priv->readable.end_emitted) {
    ant_value_t error = stream_coded_error(js, "ERR_STREAM_PREMATURE_CLOSE", "Premature close");
    stream_op_store(js, op, &op->iter.error, error);
    op->iter_has_error = true;
  } else op->iter_ended = true;

  stream_iter_drain(js, op);
  return Ant_Value_Undefined;
}

static ant_value_t stream_iter_next(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t promise = js_mkpromise(js);
  return stream_iter_enqueue(js, op, promise, promise);
}

static ant_value_t stream_iter_return(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) return promise;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  const ant_value_t fields[] = { promise, nargs > 0 ? args[0] : Ant_Value_Undefined };
  ant_value_t result = stream_iter_enqueue(js, op, promise, js_mkarr_dense_literal(js, fields, 2));

  return result;
}

static ant_value_t stream_iter_create(ant_t *js, ant_value_t stream_obj, bool destroy_on_return) {
  bool ended = js_truthy(js, js_get(js, stream_obj, "readableEnded")) || stream_is_destroyed(js, stream_obj);

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, iter, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);
  
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, state);

  op->iter_detached = ended;
  op->iter_ended = ended;
  op->iter_keep_open = !destroy_on_return;
  op->iter.stream = stream_obj;
  op->iter.pending = Ant_Value_Undefined;
  op->iter.overflow = Ant_Value_Undefined;
  stream_op_extra(op, iter)->priv = stream_readable_of(stream_obj);
  op->iter.on_readable = js_heavy_mkfun(js, stream_iter_on_readable, state);
  op->iter.on_end = js_heavy_mkfun(js, stream_iter_on_end, state);
  op->iter.on_error = js_heavy_mkfun(js, stream_iter_on_error, state);
  op->iter.on_close = js_heavy_mkfun(js, stream_iter_on_close, state);
  stream_op_barrier(js, op);

  ant_value_t iterator = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, iterator);
  js_set_proto_init(iterator, js->sym.async_iterator_proto);

  js_set(js, iterator, "next", js_heavy_mkfun(js, stream_iter_next, state));
  js_set(js, iterator, "return", js_heavy_mkfun(js, stream_iter_return, state));

  if (!ended) {
    const char *const events[] = { "readable", "error", "end", "close" };
    const ant_value_t listeners[] = { op->iter.on_readable, op->iter.on_error, op->iter.on_end, op->iter.on_close };
    for (size_t i = 0; i < countof(events); i++) {
      ant_value_t added = stream_add_listener(js, stream_obj, events[i], listeners[i], false);
      if (is_err(added)) return added;
    }
  }

  return iterator;
}

static ant_value_t js_readable_async_iterator(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Readable[Symbol.asyncIterator] called on incompatible receiver");
  return stream_iter_create(js, call_this, true);
}

static ant_value_t js_readable_iterator(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Readable.prototype.iterator called on incompatible receiver");

  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  bool destroy_on_return = true;

  if (!is_undefined(options)) {
    if (vtype(options) != kTypeObject || js_is_array(options))
      return Ant_Error_CreateInvalidArgType(js, "options", "of type object", options);
    ant_value_t flag = js_get(js, options, "destroyOnReturn");
    if (is_err(flag)) return flag;
    destroy_on_return = flag != Ant_Value_False;
  }

  return stream_iter_create(js, call_this, destroy_on_return);
}

static ant_value_t js_stream_ctor(ant_params_t) {
  return stream_construct(js, js->builtins.stream_proto, nargs > 0 ? args[0] : Ant_Value_Undefined, stream_init_legacy, call_new_target);
}

static ant_value_t js_readable_ctor(ant_params_t) {
  return stream_construct(js, js->builtins.readable_proto, nargs > 0 ? args[0] : Ant_Value_Undefined, stream_init_readable, call_new_target);
}

static ant_value_t js_writable_ctor(ant_params_t) {
  return stream_construct(js, js->builtins.writable_proto, nargs > 0 ? args[0] : Ant_Value_Undefined, stream_init_writable, call_new_target);
}

static ant_value_t js_writable_has_instance(ant_params_t) {
  ant_value_t obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(obj)) return Ant_Value_False;

  ant_value_t proto = js_get(js, call_this, "prototype");
  if (is_err(proto)) return proto;
  if (is_object_type(proto) && js_instance_of_proto(js, obj, proto)) return Ant_Value_True;
  if (call_this != js->builtins.writable_ctor) return Ant_Value_False;
  
  return Ant_Value_FromBool(js_instance_of_proto(js, obj, js->builtins.duplex_proto));
}

static ant_value_t stream_construct_duplex_like(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target) {
  ant_value_t obj = stream_construct(js, base_proto, options, stream_init_duplex, new_target);
  js_set(js, obj, "allowHalfOpen", Ant_Value_FromBool(stream_get_option(js, options, "allowHalfOpen") != Ant_Value_False));

  stream_private_state_t *priv = stream_private_state(obj);
  if (!priv) return obj;

  if (stream_get_option(js, options, "readable") == Ant_Value_False) {
    priv->is_readable = false;
    priv->readable.ended = true;
    priv->readable.end_emitted = true;
  }

  if (stream_get_option(js, options, "writable") == Ant_Value_False) {
    priv->writable.ended = true;
    priv->writable.finished = true;
  }

  return obj;
}

static ant_value_t js_duplex_ctor(ant_params_t) {
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return stream_construct_duplex_like(js, js->builtins.duplex_proto, options, call_new_target);
}

static ant_value_t stream_construct_transform_like(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target) {
  ant_value_t obj = stream_construct_duplex_like(js, base_proto, options, new_target);
  stream_private_state_t *priv = stream_readable_of(obj);
  if (priv) priv->readable.sync = false;
  return obj;
}

static ant_value_t js_transform_ctor(ant_params_t) {
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t obj = stream_construct_transform_like(js, js->builtins.stream_transform_proto, options, call_new_target);
  ant_value_t transform_fn = stream_get_option(js, options, "transform");
  ant_value_t flush_fn = stream_get_option(js, options, "flush");
  
  if (is_callable(transform_fn)) js_set(js, obj, "_transform", transform_fn);
  if (is_callable(flush_fn)) js_set(js, obj, "_flush", flush_fn);
  
  return obj;
}

static ant_value_t js_passthrough_ctor(ant_params_t) {
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return stream_construct_transform_like(js, js->builtins.passthrough_proto, options, call_new_target);
}

static ant_value_t js_writable_cork(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(call_this);
  if (priv) priv->writable.corked++;
  return Ant_Value_Undefined;
}

static ant_value_t js_writable_uncork(ant_params_t) {
  stream_private_state_t *priv = stream_writable_of(call_this);
  if (!priv || priv->writable.corked <= 0) return Ant_Value_Undefined;

  priv->writable.corked--;
  if (priv->writable.writing) return Ant_Value_Undefined;
  ant_value_t result = stream_writable_drain(js, priv);
  return is_err(result) ? result : Ant_Value_Undefined;
}

static ant_value_t js_writable_set_default_encoding(ant_params_t) {
  ant_value_t encoding = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (vtype(encoding) == kTypeString) {
    encoding = stream_call_prop(js, encoding, "toLowerCase", NULL, 0);
    if (is_err(encoding)) return encoding;
  }
  if (!Ant_Buffer_IsEncoding(js, encoding)) return Ant_Buffer_UnknownEncodingError(js, encoding);

  stream_private_state_t *priv = stream_writable_of(call_this);
  if (priv) stream_store(js, priv, &priv->writable.default_encoding, encoding);
  return call_this;
}

static void stream_define_writable_methods(ant_t *js, ant_value_t proto) {
  js_set(js, proto, "_write", Ant_Function_CreateWithArity(js_writable__write, 3));
  js_set(js, proto, "_final", Ant_Function_Create(js_writable__final));
  js_set(js, proto, "write", Ant_Function_CreateWithArity(js_writable_write, 3));
  js_set(js, proto, "end", Ant_Function_CreateWithArity(js_writable_end, 3));
  js_set(js, proto, "setDefaultEncoding", Ant_Function_CreateWithArity(js_writable_set_default_encoding, 1));
  js_set(js, proto, "_writev", Ant_Value_Null);
  js_set(js, proto, "cork", Ant_Function_Create(js_writable_cork));
  js_set(js, proto, "uncork", Ant_Function_Create(js_writable_uncork));
  stream_define_writable_accessors(js, proto);
}

static void stream_sink_settle(ant_t *js, ant_value_t *field, ant_value_t error, bool reject) {
  ant_value_t promise = *field;
  if (vtype(promise) != kTypePromise) return;

  *field = Ant_Value_Undefined;
  if (reject) js_reject_promise(js, promise, error);
  else js_resolve_promise(js, promise, Ant_Value_Undefined);
}

static void stream_sink_finish(ant_t *js, stream_op_t *op, ant_value_t error, bool failed) {
  if (op->web_closed) return;
  op->web_closed = true;

  stream_sink_op_t *sink = &op->sink;
  stream_remove_listener(js, sink->source, "drain", sink->on_drain);
  stream_remove_listener(js, sink->source, "finish", sink->on_finish);
  stream_remove_listener(js, sink->source, "close", sink->on_close);

  bool closing = vtype(sink->closed) == kTypePromise;
  if (!failed && !closing) {
    error = abort_signal_make_error(js, Ant_Value_Undefined);
    failed = true;
  }

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, error);
  stream_sink_settle(js, &sink->pending, error, failed);
  if (closing) stream_sink_settle(js, &sink->closed, error, failed);
  else ws_default_controller_error(js, ws_stream_controller(sink->stream), error);
}

static ant_value_t stream_sink_on_drain(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_sink_settle(js, &op->sink.pending, Ant_Value_Undefined, false);
  return Ant_Value_Undefined;
}

static ant_value_t stream_sink_on_finish(ant_params_t) {
  stream_sink_finish(js, stream_op_current(js, call_func), Ant_Value_Undefined, false);
  return Ant_Value_Undefined;
}

static ant_value_t stream_sink_on_error(ant_params_t) {
  stream_sink_finish(js, stream_op_current(js, call_func), nargs > 0 ? args[0] : Ant_Value_Undefined, true);
  return Ant_Value_Undefined;
}

static ant_value_t stream_sink_on_close(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (op->web_closed) return Ant_Value_Undefined;
  stream_sink_finish(js, op, stream_coded_error(js, "ERR_STREAM_PREMATURE_CLOSE", "Premature close"), true);
  return Ant_Value_Undefined;
}

static ant_value_t stream_sink_write(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t chunk = nargs > 0 ? args[0] : Ant_Value_Undefined;

  ant_value_t accepted = stream_call_prop(js, op->sink.source, "write", &chunk, 1);
  if (is_err(accepted)) return accepted;
  if (js_truthy(js, accepted) || op->web_closed) return Ant_Value_Undefined;

  ant_value_t pending = js_mkpromise(js);
  stream_op_store(js, op, &op->sink.pending, pending);
  return pending;
}

static ant_value_t stream_sink_close(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t source = op->sink.source;

  if (op->web_closed || js_truthy(js, js_get(js, source, "writableEnded"))) return Ant_Value_Undefined;

  ant_value_t closed = js_mkpromise(js);
  stream_op_store(js, op, &op->sink.closed, closed);

  ant_value_t ended = stream_call_prop(js, source, "end", NULL, 0);
  return is_err(ended) ? ended : closed;
}

static ant_value_t stream_sink_abort(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t destroyed = stream_destroy(js, op->sink.source, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return is_err(destroyed) ? destroyed : Ant_Value_Undefined;
}

static ant_value_t stream_writable_to_web(ant_t *js, ant_value_t source) {
  ant_value_t write_fn = is_object_type(source) ? js_getprop_fallback(js, source, "write") : Ant_Value_Undefined;
  if (is_err(write_fn)) return write_fn;
  if (!is_callable(write_fn))
    return Ant_Error_CreateInvalidArgType(js, "streamWritable", "an instance of stream.Writable", source);

  if (stream_is_destroyed(js, source) || js_truthy(js, js_get(js, source, "writableEnded"))) {
    ant_value_t closed_stream = ws_create_stream(js, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined, 1.0);
    if (is_err(closed_stream)) return closed_stream;
    ant_value_t closed = writable_stream_close(js, closed_stream);
    return is_err(closed) ? closed : closed_stream;
  }

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, sink, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);
  stream_op_store(js, op, &op->sink.source, source);

  ant_value_t hwm = js_get(js, source, "writableHighWaterMark");
  ant_value_t web_stream = ws_create_stream(
    js,
    js_heavy_mkfun(js, stream_sink_write, state),
    js_heavy_mkfun(js, stream_sink_close, state),
    js_heavy_mkfun(js, stream_sink_abort, state),
    vtype(hwm) == kTypeNumber ? Ant_Value_AsNumberUnchecked(hwm) : 1.0
  );
  if (is_err(web_stream)) return web_stream;
  stream_op_store(js, op, &op->sink.stream, web_stream);

  ant_value_t on_drain = js_heavy_mkfun(js, stream_sink_on_drain, state);
  ant_value_t on_finish = js_heavy_mkfun(js, stream_sink_on_finish, state);
  ant_value_t on_error = js_heavy_mkfun(js, stream_sink_on_error, state);
  ant_value_t on_close = js_heavy_mkfun(js, stream_sink_on_close, state);

  op->sink.on_drain = on_drain;
  op->sink.on_finish = on_finish;
  op->sink.on_close = on_close;
  stream_op_barrier(js, op);

  stream_add_listener(js, source, "drain", on_drain, false);
  stream_add_listener(js, source, "finish", on_finish, false);
  stream_add_listener(js, source, "error", on_error, false);
  stream_add_listener(js, source, "close", on_close, false);

  return web_stream;
}

static ant_value_t js_writable_to_web(ant_params_t) {
  return stream_writable_to_web(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static ant_value_t stream_settle_fulfilled(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_call_callback(js, op->settle.callback, &op->settle.error, op->settle_fixed ? 1 : 0);
  return Ant_Value_Undefined;
}

static ant_value_t stream_settle_rejected(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = op->settle_fixed ? op->settle.error : nargs > 0 ? args[0] : Ant_Value_Undefined;
  stream_call_callback(js, op->settle.callback, &error, 1);
  return Ant_Value_Undefined;
}

static ant_value_t stream_settle_callback(
  ant_t *js, ant_value_t result,
  ant_value_t callback, ant_value_t error, bool fixed
) {
  if (is_err(result)) {
    ant_value_t thrown = Ant_Error_ConsumeMarker(js, result);
    stream_call_callback(js, callback, fixed ? &error : &thrown, 1);
    return Ant_Value_Undefined;
  }

  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) != kTypePromise) {
    stream_call_callback(js, callback, &error, fixed ? 1 : 0);
    return Ant_Value_Undefined;
  }

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, settle, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->settle.callback = callback;
  op->settle.error = error;
  op->settle_fixed = fixed;
  stream_op_barrier(js, op);

  Ant_Promise_Observe(
    js, result,
    js_heavy_mkfun(js, stream_settle_fulfilled, state),
    js_heavy_mkfun(js, stream_settle_rejected, state)
  );
  
  return Ant_Value_Undefined;
}

static ant_value_t stream_writer_write(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t written = ws_writer_write(js, op->writer.writer, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return stream_settle_callback(js, written, nargs > 2 ? args[2] : Ant_Value_Undefined, Ant_Value_Undefined, false);
}

static ant_value_t stream_writer_final(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t closed = stream_call_prop(js, op->writer.writer, "close", NULL, 0);
  return stream_settle_callback(js, closed, nargs > 0 ? args[0] : Ant_Value_Undefined, Ant_Value_Undefined, false);
}

static ant_value_t stream_writer_destroy(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  bool has_error = !is_null(error) && !is_undefined(error);

  if (is_object_type(op->writer.reader)) {
    ant_value_t cancelled = stream_call_prop(js, op->writer.reader, "cancel", &error, has_error ? 1 : 0);
    if (is_err(cancelled)) Ant_Error_ConsumeMarker(js, cancelled);
    else if (vtype(cancelled) == kTypePromise) promise_mark_handled(cancelled);
  }

  if (op->writer_closed) {
    stream_call_callback(js, callback, &error, 1);
    return Ant_Value_Undefined;
  }

  ant_value_t released = has_error
    ? stream_call_prop(js, op->writer.writer, "abort", &error, 1)
    : stream_call_prop(js, op->writer.writer, "close", NULL, 0);
    
  return stream_settle_callback(js, released, callback, error, true);
}

static ant_value_t stream_writer_on_closed(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  op->writer_closed = true;

  stream_private_state_t *priv = stream_writable_of(op->writer.writable);
  if (!priv || priv->writable.ended) return Ant_Value_Undefined;

  stream_destroy(js, op->writer.writable, stream_coded_error(js, "ERR_STREAM_PREMATURE_CLOSE", "Premature close"));
  return Ant_Value_Undefined;
}

static ant_value_t stream_writer_on_errored(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  op->writer_closed = true;
  stream_destroy(js, op->writer.writable, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t stream_writer_attach(ant_t *js, ant_value_t writable, ant_value_t writer, ant_value_t reader) {
  ant_value_t state;
  stream_op_t *op = stream_op_new(js, writer, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->writer.writable = writable;
  op->writer.writer = writer;
  op->writer.reader = reader;
  stream_op_barrier(js, op);

  js_set(js, writable, "_write", js_heavy_mkfun(js, stream_writer_write, state));
  js_set(js, writable, "_final", js_heavy_mkfun(js, stream_writer_final, state));
  js_set(js, writable, "_destroy", js_heavy_mkfun(js, stream_writer_destroy, state));

  ant_value_t closed = js_get(js, writer, "closed");
  if (is_err(closed)) return closed;
  
  if (vtype(closed) == kTypePromise) Ant_Promise_Observe(
    js, closed,
    js_heavy_mkfun(js, stream_writer_on_closed, state),
    js_heavy_mkfun(js, stream_writer_on_errored, state)
  );

  return writable;
}

static ant_value_t stream_writable_from_web(ant_t *js, ant_value_t source, ant_value_t options) {
  if (!ws_is_stream(source))
    return Ant_Error_CreateInvalidArgType(js, "writableStream", "an instance of WritableStream", source);

  ant_value_t writer = ws_writer_create(js, source, Ant_Value_Undefined);
  if (is_err(writer)) return writer;

  ant_value_t writable = stream_construct(js, js->builtins.writable_proto, options, stream_init_writable, Ant_Value_Undefined);
  if (is_err(writable)) return writable;

  return stream_writer_attach(js, writable, writer, Ant_Value_Undefined);
}

static ant_value_t js_writable_from_web(ant_params_t) {
  return stream_writable_from_web(js, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined);
}

static ant_value_t js_duplex_to_web(ant_params_t) {
  ant_value_t source = nargs > 0 ? args[0] : Ant_Value_Undefined;

  ant_value_t writable = stream_writable_to_web(js, source);
  if (is_err(writable)) return writable;

  ant_value_t readable = stream_readable_to_web(js, source);
  if (is_err(readable)) return readable;

  ant_value_t pair = Ant_Object_Create(js);
  js_set(js, pair, "readable", readable);
  js_set(js, pair, "writable", writable);
  
  return pair;
}

static ant_value_t stream_duplex_from_web(ant_t *js, ant_value_t pair, ant_value_t options) {
  if (!is_object_type(pair)) return Ant_Error_CreateInvalidArgType(js, "pair", "of type object", pair);

  ant_value_t readable = js_get(js, pair, "readable");
  if (is_err(readable)) return readable;
  if (!rs_is_stream(readable))
    return Ant_Error_CreateInvalidArgType(js, "pair.readable", "an instance of ReadableStream", readable);

  ant_value_t writable = js_get(js, pair, "writable");
  if (is_err(writable)) return writable;
  if (!ws_is_stream(writable))
    return Ant_Error_CreateInvalidArgType(js, "pair.writable", "an instance of WritableStream", writable);

  ant_value_t writer = ws_writer_create(js, writable, Ant_Value_Undefined);
  if (is_err(writer)) return writer;

  ant_value_t reader = rs_reader_create(js, readable, Ant_Value_Undefined);
  if (is_err(reader)) return reader;

  ant_value_t duplex = stream_construct_duplex_like(js, js->builtins.duplex_proto, options, Ant_Value_Undefined);
  if (is_err(duplex)) return duplex;
  js_set(js, duplex, "allowHalfOpen", Ant_Value_FromBool(js_truthy(js, stream_get_option(js, options, "allowHalfOpen"))));

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, from, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  stream_op_extra(op, from)->mode = STREAM_FROM_READER;
  op->from.readable = duplex;
  op->from.iterator = reader;
  op->from.reader = reader;
  stream_op_barrier(js, op);
  stream_readable_from_attach(js, duplex, state);

  return stream_writer_attach(js, duplex, writer, reader);
}

static ant_value_t js_duplex_from_web(ant_params_t) {
  return stream_duplex_from_web(js, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined);
}

static inline bool stream_is_nullish(ant_value_t value) {
  return is_null(value) || is_undefined(value);
}

static inline ant_value_t stream_take(ant_value_t *field) {
  ant_value_t value = *field;
  *field = Ant_Value_Undefined;
  return value;
}

static bool stream_has_side(ant_t *js, ant_value_t value, bool writable) {
  if (!is_object_type(value)) return false;

  stream_private_state_t *priv = stream_private_state(value);
  if (priv) return writable ? priv->has_writable : priv->has_readable;

  if (!is_callable(js_getprop_fallback(js, value, "on"))) return false;
  return is_callable(js_getprop_fallback(js, value, writable ? "write" : "pipe"));
}

static void stream_duplex_fail(ant_t *js, stream_op_t *op, ant_value_t error) {
  GC_ROOT_SCOPE(root_mark, js);
  error = Ant_Error_ConsumeMarker(js, error);
  GC_ROOT_PIN(js, error);
  stream_destroy(js, op->duplex.duplex, error);
}

static ant_value_t stream_duplex_write(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;
  bool encoded = nargs > 1 && vtype(args[0]) == kTypeString;

  ant_value_t accepted = stream_call_prop(js, op->duplex.writable, "write", args, encoded ? 2 : nargs > 0 ? 1 : 0);
  if (is_err(accepted)) return accepted;

  if (js_truthy(js, accepted)) stream_call_callback(js, callback, NULL, 0);
  else stream_op_store(js, op, &op->duplex.on_drain, callback);
  
  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_final(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_op_store(js, op, &op->duplex.on_finish, nargs > 0 ? args[0] : Ant_Value_Undefined);

  ant_value_t ended = stream_call_prop(js, op->duplex.writable, "end", NULL, 0);
  return is_err(ended) ? ended : Ant_Value_Undefined;
}

static ant_value_t stream_duplex_on_drain(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_call_callback(js, stream_take(&op->duplex.on_drain), NULL, 0);
  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_on_finish(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_call_callback(js, stream_take(&op->duplex.on_finish), NULL, 0);
  return Ant_Value_Undefined;
}

static void stream_duplex_pull(ant_t *js, stream_op_t *op) {
  for (;;) {
    ant_value_t chunk = stream_call_prop(js, op->duplex.readable, "read", NULL, 0);
    if (is_err(chunk)) {
      stream_duplex_fail(js, op, chunk);
      return;
    }

    if (stream_is_nullish(chunk)) {
      op->duplex_reading = true;
      return;
    }

    ant_value_t pushed = stream_call_prop(js, op->duplex.duplex, "push", &chunk, 1);
    if (is_err(pushed)) {
      stream_duplex_fail(js, op, pushed);
      return;
    }
    
    if (!js_truthy(js, pushed)) return;
  }
}

static ant_value_t stream_duplex_read(ant_params_t) {
  stream_duplex_pull(js, stream_op_current(js, call_func));
  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_on_readable(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  if (!op->duplex_reading) return Ant_Value_Undefined;

  op->duplex_reading = false;
  stream_duplex_pull(js, op);
  
  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_on_end(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t end = Ant_Value_Null;
  
  ant_value_t pushed = stream_call_prop(js, op->duplex.duplex, "push", &end, 1);
  if (is_err(pushed)) stream_duplex_fail(js, op, pushed);
  
  return Ant_Value_Undefined;
}

static void stream_duplex_destroy_sides(ant_t *js, stream_op_t *op, ant_value_t error) {
  if (is_object_type(op->duplex.writable)) stream_destroy(js, op->duplex.writable, error);
  if (is_object_type(op->duplex.readable)) stream_destroy(js, op->duplex.readable, error);
}

static ant_value_t stream_duplex_on_finished(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Undefined;
  bool failed = !stream_is_nullish(error);

  ant_value_t callback = stream_take(&op->duplex.on_close);
  op->duplex_closed = true;

  if (failed) stream_duplex_destroy_sides(js, op, error);
  if (is_callable(callback)) stream_call_callback(js, callback, &error, failed ? 1 : 0);
  else if (failed) stream_destroy(js, op->duplex.duplex, error);

  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_destroy(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;

  op->duplex_reading = false;
  op->duplex.on_drain = Ant_Value_Undefined;
  op->duplex.on_finish = Ant_Value_Undefined;

  if (op->duplex_closed) {
    stream_call_callback(js, callback, &error, 1);
    return Ant_Value_Undefined;
  }

  if (stream_is_nullish(error)) error = abort_signal_make_error(js, Ant_Value_Undefined);
  stream_op_store(js, op, &op->duplex.on_close, callback);
  stream_duplex_destroy_sides(js, op, error);

  return Ant_Value_Undefined;
}

static ant_value_t stream_duplexify(ant_t *js, ant_value_t readable, ant_value_t writable) {
  bool has_readable = is_object_type(readable);
  bool has_writable = is_object_type(writable);

  ant_value_t options = Ant_Object_Create(js);
  js_set(js, options, "readableObjectMode", Ant_Value_FromBool(has_readable && js_truthy(js, js_get(js, readable, "readableObjectMode"))));
  js_set(js, options, "writableObjectMode", Ant_Value_FromBool(has_writable && js_truthy(js, js_get(js, writable, "writableObjectMode"))));
  js_set(js, options, "readable", Ant_Value_FromBool(has_readable));
  js_set(js, options, "writable", Ant_Value_FromBool(has_writable));

  ant_value_t duplex = stream_construct_duplex_like(js, js->builtins.duplex_proto, options, Ant_Value_Undefined);
  if (is_err(duplex)) return duplex;

  ant_value_t state;
  stream_op_t *op = stream_op_new(js, duplex, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  op->duplex.duplex = duplex;
  op->duplex.readable = readable;
  op->duplex.writable = writable;
  stream_op_barrier(js, op);

  ant_value_t on_finished = js_heavy_mkfun(js, stream_duplex_on_finished, state);

  if (has_writable) {
    ant_value_t registered = stream_finished_register(js, writable, on_finished, true, true);
    if (is_err(registered)) return registered;

    js_set(js, duplex, "_write", js_heavy_mkfun(js, stream_duplex_write, state));
    js_set(js, duplex, "_final", js_heavy_mkfun(js, stream_duplex_final, state));
    stream_add_listener(js, writable, "drain", js_heavy_mkfun(js, stream_duplex_on_drain, state), false);
    stream_add_listener(js, writable, "finish", js_heavy_mkfun(js, stream_duplex_on_finish, state), false);
  }

  if (has_readable) {
    ant_value_t registered = stream_finished_register(js, readable, on_finished, true, true);
    if (is_err(registered)) return registered;

    js_set(js, duplex, "_read", js_heavy_mkfun(js, stream_duplex_read, state));
    stream_add_listener(js, readable, "readable", js_heavy_mkfun(js, stream_duplex_on_readable, state), false);
    stream_add_listener(js, readable, "end", js_heavy_mkfun(js, stream_duplex_on_end, state), false);
  }

  js_set(js, duplex, "_destroy", js_heavy_mkfun(js, stream_duplex_destroy, state));
  return duplex;
}

static void stream_gen_offer(ant_t *js, stream_op_t *op, ant_value_t chunk, ant_value_t callback, bool final) {
  ant_value_t pending = stream_take(&op->gen.pending);

  if (vtype(pending) != kTypePromise) {
    op->gen_buffered = true;
    op->gen_final = final;
    stream_op_store(js, op, &op->gen.chunk, chunk);
    stream_op_store(js, op, &op->gen.callback, callback);
    return;
  }

  op->gen_ended = final;
  js_resolve_promise(js, pending, js_iter_result(js, !final, chunk));
  stream_call_callback(js, callback, NULL, 0);
}

static ant_value_t stream_gen_next(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);

  if (op->gen_ended) return stream_iter_resolved(js, js_iter_result(js, false, Ant_Value_Undefined));
  if (op->gen_aborted) return stream_iter_rejected(js, abort_signal_make_error(js, op->gen.signal));

  if (!op->gen_buffered) {
    ant_value_t pending = js_mkpromise(js);
    stream_op_store(js, op, &op->gen.pending, pending);
    return pending;
  }

  ant_value_t chunk = stream_take(&op->gen.chunk);
  ant_value_t callback = stream_take(&op->gen.callback);
  op->gen_buffered = false;
  op->gen_ended = op->gen_final;

  ant_value_t result = stream_iter_resolved(js, js_iter_result(js, !op->gen_final, chunk));
  stream_call_callback(js, callback, NULL, 0);
  
  return result;
}

static ant_value_t stream_gen_return(ant_params_t) {
  stream_op_current(js, call_func)->gen_ended = true;
  return stream_iter_resolved(js, js_iter_result(js, false, Ant_Value_Undefined));
}

static ant_value_t stream_gen_write(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  stream_gen_offer(js, op, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 2 ? args[2] : Ant_Value_Undefined, false);
  return Ant_Value_Undefined;
}

static ant_value_t stream_gen_final(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (vtype(op->gen.result) != kTypePromise) {
    stream_gen_offer(js, op, Ant_Value_Undefined, callback, true);
    return Ant_Value_Undefined;
  }

  stream_gen_offer(js, op, Ant_Value_Undefined, Ant_Value_Undefined, true);
  return stream_settle_callback(js, op->gen.result, callback, Ant_Value_Undefined, false);
}

static ant_value_t stream_gen_destroy(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;

  op->gen_aborted = true;
  signal_do_abort(js, op->gen.signal, make_dom_exception(js, "This operation was aborted", "AbortError"));

  ant_value_t pending = stream_take(&op->gen.pending);
  if (vtype(pending) == kTypePromise) js_reject_promise(js, pending, abort_signal_make_error(js, op->gen.signal));

  stream_call_callback(js, nargs > 1 ? args[1] : Ant_Value_Undefined, &error, 1);
  return Ant_Value_Undefined;
}

static ant_value_t stream_object_mode_options(ant_t *js) {
  ant_value_t options = Ant_Object_Create(js);
  js_set(js, options, "objectMode", Ant_Value_True);
  return options;
}

static ant_value_t stream_duplex_from_function(ant_t *js, ant_value_t fn) {
  ant_value_t state;
  stream_op_t *op = stream_op_new(js, gen, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t signal = abort_signal_create_dependent(js, Ant_Value_Undefined);
  if (is_err(signal)) return signal;
  stream_op_store(js, op, &op->gen.signal, signal);

  ant_value_t source = Ant_Object_CreateBare(js);
  js_set_proto_init(source, js->sym.async_iterator_proto);
  js_set(js, source, "next", js_heavy_mkfun(js, stream_gen_next, state));
  js_set(js, source, "return", js_heavy_mkfun(js, stream_gen_return, state));

  ant_value_t context = Ant_Object_Create(js);
  js_set(js, context, "signal", signal);

  ant_value_t call_args[2] = { source, context };
  ant_value_t value = stream_call(js, fn, Ant_Value_Undefined, call_args, 2);
  if (is_err(value)) return value;

  ant_value_t writable = stream_construct(
    js, js->builtins.writable_proto, stream_object_mode_options(js),
    stream_init_writable, Ant_Value_Undefined
  );
  if (is_err(writable)) return writable;

  js_set(js, writable, "_write", js_heavy_mkfun(js, stream_gen_write, state));
  js_set(js, writable, "_final", js_heavy_mkfun(js, stream_gen_final, state));
  js_set(js, writable, "_destroy", js_heavy_mkfun(js, stream_gen_destroy, state));

  ant_value_t async_fn = is_object_type(value) ? js_get_sym(js, value, js->sym.asyncIterator_sym) : Ant_Value_Undefined;
  if (is_err(async_fn)) return async_fn;

  if (is_callable(async_fn)) {
    ant_value_t readable = stream_readable_from_source(js, value, stream_readable_from_options(js, Ant_Value_Undefined));
    return is_err(readable) ? readable : stream_duplexify(js, readable, writable);
  }

  ant_value_t then_fn = is_object_type(value) ? js_getprop_fallback(js, value, "then") : Ant_Value_Undefined;
  if (is_err(then_fn)) return then_fn;

  if (vtype(value) != kTypePromise && !is_callable(then_fn)) return js_mkerr_code(
    js, JS_ERR_TYPE, "ERR_INVALID_RETURN_VALUE",
    "Expected AsyncIterable or AsyncFunction to be returned from the \"body\" function"
  );

  ant_value_t result = value;
  if (vtype(result) != kTypePromise) {
    result = js_mkpromise(js);
    js_resolve_promise(js, result, value);
  }

  promise_mark_handled(result);
  stream_op_store(js, op, &op->gen.result, result);
  return stream_duplexify(js, Ant_Value_Undefined, writable);
}

static ant_value_t stream_thenable_fulfilled(ant_params_t) {
  ant_value_t readable = js_func_data(call_func);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t end = Ant_Value_Null;

  if (!stream_is_nullish(value)) stream_call_prop(js, readable, "push", &value, 1);
  stream_call_prop(js, readable, "push", &end, 1);
  
  return Ant_Value_Undefined;
}

static ant_value_t stream_thenable_rejected(ant_params_t) {
  stream_destroy(js, js_func_data(call_func), nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t stream_duplex_from_thenable(ant_t *js, ant_value_t thenable, ant_value_t then_fn) {
  ant_value_t options = stream_object_mode_options(js);
  js_set(js, options, "read", Ant_Function_Create(js_cfunc_noop));

  ant_value_t readable = stream_construct(js, js->builtins.readable_proto, options, stream_init_readable, Ant_Value_Undefined);
  if (is_err(readable)) return readable;

  ant_value_t callbacks[2] = {
    js_heavy_mkfun(js, stream_thenable_fulfilled, readable),
    js_heavy_mkfun(js, stream_thenable_rejected, readable),
  };

  if (vtype(thenable) == kTypePromise) Ant_Promise_Observe(js, thenable, callbacks[0], callbacks[1]);
  else {
    ant_value_t chained = stream_call(js, then_fn, thenable, callbacks, 2);
    if (is_err(chained)) return chained;
  }

  return stream_duplexify(js, readable, Ant_Value_Undefined);
}

static ant_value_t stream_duplex_from(ant_t *js, ant_value_t body);

static ant_value_t stream_duplex_from_side(ant_t *js, ant_value_t side, bool writable) {
  if (!js_truthy(js, side)) return Ant_Value_Undefined;
  return stream_has_side(js, side, writable) ? side : stream_duplex_from(js, side);
}

static bool stream_is_iterable(ant_t *js, ant_value_t value) {
  if (vtype(value) == kTypeString) return true;
  if (!is_object_type(value)) return false;
  
  return
    is_callable(js_get_sym(js, value, js->sym.asyncIterator_sym)) ||
    is_callable(js_get_sym(js, value, js->sym.iterator_sym));
}

static ant_value_t stream_duplex_from(ant_t *js, ant_value_t body) {
  bool readable_side = stream_has_side(js, body, false);
  bool writable_side = stream_has_side(js, body, true);

  if (readable_side && writable_side) return body;
  if (readable_side) return stream_duplexify(js, body, Ant_Value_Undefined);
  if (writable_side) return stream_duplexify(js, Ant_Value_Undefined, body);

  if (rs_is_stream(body)) {
    ant_value_t readable = stream_readable_from_source(js, body, Ant_Value_Undefined);
    return is_err(readable) ? readable : stream_duplexify(js, readable, Ant_Value_Undefined);
  }

  if (ws_is_stream(body)) {
    ant_value_t writable = stream_writable_from_web(js, body, Ant_Value_Undefined);
    return is_err(writable) ? writable : stream_duplexify(js, Ant_Value_Undefined, writable);
  }

  if (is_callable(body)) return stream_duplex_from_function(js, body);

  if (blob_is_blob(js, body)) {
    ant_value_t buffer = stream_call_prop(js, body, "arrayBuffer", NULL, 0);
    return is_err(buffer) ? buffer : stream_duplex_from(js, buffer);
  }

  if (vtype(body) == kTypePromise) return stream_duplex_from_thenable(js, body, Ant_Value_Undefined);

  if (stream_is_iterable(js, body)) {
    ant_value_t readable = stream_readable_from_source(js, body, stream_readable_from_options(js, Ant_Value_Undefined));
    return is_err(readable) ? readable : stream_duplexify(js, readable, Ant_Value_Undefined);
  }

  if (is_object_type(body)) {
    ant_value_t readable = js_get(js, body, "readable");
    if (is_err(readable)) return readable;

    ant_value_t writable = js_get(js, body, "writable");
    if (is_err(writable)) return writable;

    if (rs_is_stream(readable) && ws_is_stream(writable)) return stream_duplex_from_web(js, body, Ant_Value_Undefined);

    if (is_object_type(readable) || is_object_type(writable)) {
      readable = stream_duplex_from_side(js, readable, false);
      if (is_err(readable)) return readable;

      writable = stream_duplex_from_side(js, writable, true);
      if (is_err(writable)) return writable;

      return stream_duplexify(js, readable, writable);
    }

    ant_value_t then_fn = js_getprop_fallback(js, body, "then");
    if (is_err(then_fn)) return then_fn;
    if (is_callable(then_fn)) return stream_duplex_from_thenable(js, body, then_fn);
  }

  return Ant_Error_CreateInvalidArgType(
    js, "body",
    "a Stream, Iterable, AsyncIterable, Function, Promise, ReadableStream, WritableStream or { readable, writable } pair",
    body
  );
}

static ant_value_t js_duplex_from(ant_params_t) {
  return stream_duplex_from(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

void stream_init_constructors(ant_t *js) {
  if (js->builtins.stream_ctor) return;

  ant_value_t events = events_library(js);
  ant_value_t ee_ctor = js_get(js, events, "EventEmitter");
  ant_value_t ee_proto = js_get(js, ee_ctor, "prototype");

  js->builtins.readable_state_proto = Ant_Object_CreateBare(js);
  js->builtins.writable_state_proto = Ant_Object_CreateBare(js);
  stream_define_fields(js, js->builtins.readable_state_proto, STREAM_ON_READABLE_STATE);
  stream_define_fields(js, js->builtins.writable_state_proto, STREAM_ON_WRITABLE_STATE);
  js->builtins.stream_default_destroy = Ant_Function_CreateWithMeta(js_stream__destroy, "_destroy", 2, 0);

  js->builtins.stream_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.stream_proto, ee_proto);
  js_set(js, js->builtins.stream_proto, "pipe", Ant_Function_CreateWithArity(js_stream_pipe, 2));
  js_set(js, js->builtins.stream_proto, "unpipe", Ant_Function_Create(js_stream_unpipe));
  js_set(js, js->builtins.stream_proto, "pause", Ant_Function_Create(js_stream_pause));
  js_set(js, js->builtins.stream_proto, "resume", Ant_Function_Create(js_stream_resume));
  js_set(js, js->builtins.stream_proto, "isPaused", Ant_Function_Create(js_stream_is_paused));
  js_set(js, js->builtins.stream_proto, "destroy", Ant_Function_Create(js_stream_destroy));
  stream_define_stream_accessors(js, js->builtins.stream_proto);
  js_set_tostringtag(js, js->builtins.stream_proto, js_mkstr(js, "Stream", 6));
  js->builtins.stream_ctor = Ant_Function_CreateConstructor(js, js_stream_ctor, js->builtins.stream_proto, "Stream", 1);

  js->builtins.readable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.readable_proto, js->builtins.stream_proto);
  js_set(js, js->builtins.readable_proto, "_read", Ant_Function_CreateWithArity(js_readable__read, 1));
  js_set(js, js->builtins.readable_proto, "_destroy", js->builtins.stream_default_destroy);
  js_set(js, js->builtins.readable_proto, "push", Ant_Function_CreateWithArity(js_readable_push, 2));
  js_set(js, js->builtins.readable_proto, "read", Ant_Function_CreateWithArity(js_readable_read, 1));
  js_set(js, js->builtins.readable_proto, "unshift", Ant_Function_CreateWithArity(js_readable_unshift, 2));
  js_set(js, js->builtins.readable_proto, "setEncoding", Ant_Function_CreateWithArity(js_readable_set_encoding, 1));
  js_set(js, js->builtins.readable_proto, "on", Ant_Function_CreateWithArity(js_readable_on, 2));
  js_set_exact(js, js->builtins.readable_proto, "addListener", js_get(js, js->builtins.readable_proto, "on"));
  js_set(js, js->builtins.readable_proto, "once", Ant_Function_Create(js_readable_once));
  js_set(js, js->builtins.readable_proto, "resume", Ant_Function_Create(js_readable_resume));
  js_set(js, js->builtins.readable_proto, "pause", Ant_Function_Create(js_readable_pause));
  js_set(js, js->builtins.readable_proto, "isPaused", Ant_Function_Create(js_readable_is_paused));
  js_set(js, js->builtins.readable_proto, "removeListener", Ant_Function_CreateWithArity(js_readable_remove_listener, 2));
  js_set_exact(js, js->builtins.readable_proto, "off", js_get(js, js->builtins.readable_proto, "removeListener"));
  js_set(js, js->builtins.readable_proto, "removeAllListeners", Ant_Function_CreateWithArity(js_readable_remove_all_listeners, 1));
  stream_define_readable_accessors(js, js->builtins.readable_proto);
  stream_define_fields(js, js->builtins.readable_proto, STREAM_ON_ENDPOINT);
  js_set_sym(js, js->builtins.readable_proto, js->sym.asyncIterator_sym, Ant_Function_Create(js_readable_async_iterator));
  js_set(js, js->builtins.readable_proto, "iterator", Ant_Function_CreateWithArity(js_readable_iterator, 1));
  js_set_sym(js, js->builtins.readable_proto, js->sym.asyncDispose_sym, Ant_Function_Create(js_stream_async_dispose));
  js_set_tostringtag(js, js->builtins.readable_proto, js_mkstr(js, "Readable", 8));
  js->builtins.readable_ctor = Ant_Function_CreateConstructor(js, js_readable_ctor, js->builtins.readable_proto, "Readable", 1);
  js_set_proto_init(js->builtins.readable_ctor, js->builtins.stream_ctor);
  js_set(js, js->builtins.readable_ctor, "from", Ant_Function_Create(js_readable_from));
  js_set(js, js->builtins.readable_ctor, "fromWeb", Ant_Function_Create(js_readable_from_web));
  js_set(js, js->builtins.readable_ctor, "toWeb", Ant_Function_Create(js_readable_to_web));

  js->builtins.writable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.writable_proto, js->builtins.stream_proto);
  js_set(js, js->builtins.writable_proto, "_destroy", js->builtins.stream_default_destroy);
  stream_define_writable_methods(js, js->builtins.writable_proto);
  stream_define_fields(js, js->builtins.writable_proto, STREAM_ON_ENDPOINT);
  js_set_sym(js, js->builtins.writable_proto, js->sym.asyncDispose_sym, Ant_Function_Create(js_stream_async_dispose));
  js_set_tostringtag(js, js->builtins.writable_proto, js_mkstr(js, "Writable", 8));
  js->builtins.writable_ctor = Ant_Function_CreateConstructor(js, js_writable_ctor, js->builtins.writable_proto, "Writable", 1);
  js_set_proto_init(js->builtins.writable_ctor, js->builtins.stream_ctor);
  js_set_sym(js, js->builtins.writable_ctor, js->sym.hasInstance_sym, Ant_Function_CreateWithArity(js_writable_has_instance, 1));
  js_set(js, js->builtins.writable_ctor, "fromWeb", Ant_Function_Create(js_writable_from_web));
  js_set(js, js->builtins.writable_ctor, "toWeb", Ant_Function_Create(js_writable_to_web));

  js->builtins.duplex_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.duplex_proto, js->builtins.readable_proto);
  stream_define_writable_methods(js, js->builtins.duplex_proto);
  js_set_tostringtag(js, js->builtins.duplex_proto, js_mkstr(js, "Duplex", 6));
  js->builtins.duplex_ctor = Ant_Function_CreateConstructor(js, js_duplex_ctor, js->builtins.duplex_proto, "Duplex", 1);
  js_set_proto_init(js->builtins.duplex_ctor, js->builtins.readable_ctor);
  js_set(js, js->builtins.duplex_ctor, "from", Ant_Function_Create(js_duplex_from));
  js_set(js, js->builtins.duplex_ctor, "fromWeb", Ant_Function_Create(js_duplex_from_web));
  js_set(js, js->builtins.duplex_ctor, "toWeb", Ant_Function_Create(js_duplex_to_web));

  js->builtins.stream_transform_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.stream_transform_proto, js->builtins.duplex_proto);
  js_set(js, js->builtins.stream_transform_proto, "_transform", Ant_Function_CreateWithArity(js_transform__transform, 3));
  js_set(js, js->builtins.stream_transform_proto, "_write", Ant_Function_CreateWithArity(js_transform__write, 3));
  js_set(js, js->builtins.stream_transform_proto, "_read", Ant_Function_CreateWithArity(js_transform__read, 1));
  js_set(js, js->builtins.stream_transform_proto, "_final", Ant_Function_CreateWithArity(js_transform__final, 1));
  js_set_tostringtag(js, js->builtins.stream_transform_proto, js_mkstr(js, "Transform", 9));
  js->builtins.stream_transform_ctor = Ant_Function_CreateConstructor(js, js_transform_ctor, js->builtins.stream_transform_proto, "Transform", 1);
  js_set_proto_init(js->builtins.stream_transform_ctor, js->builtins.duplex_ctor);

  js->builtins.passthrough_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.passthrough_proto, js->builtins.stream_transform_proto);
  js_set(js, js->builtins.passthrough_proto, "_transform", Ant_Function_CreateWithArity(js_passthrough__transform, 3));
  js_set_tostringtag(js, js->builtins.passthrough_proto, js_mkstr(js, "PassThrough", 11));
  js->builtins.passthrough_ctor = Ant_Function_CreateConstructor(js, js_passthrough_ctor, js->builtins.passthrough_proto, "PassThrough", 1);
  js_set_proto_init(js->builtins.passthrough_ctor, js->builtins.stream_transform_ctor);
  js->builtins.stream_utf8 = js_mkstr(js, "utf8", 4);
  js->builtins.stream_buffer = js_mkstr(js, "buffer", 6);
}

ant_value_t stream_readable_constructor(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.readable_ctor;
}

ant_value_t stream_writable_constructor(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.writable_ctor;
}

ant_value_t stream_readable_prototype(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.readable_proto;
}

ant_value_t stream_writable_prototype(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.writable_proto;
}

ant_value_t stream_duplex_prototype(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.duplex_proto;
}

ant_value_t stream_transform_prototype(ant_t *js) {
  stream_init_constructors(js);
  return js->builtins.stream_transform_proto;
}

ant_value_t stream_construct_readable(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target) {
  stream_init_constructors(js);
  return stream_construct(js, base_proto, options, stream_init_readable, new_target);
}

ant_value_t stream_construct_writable(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target) {
  stream_init_constructors(js);
  return stream_construct(js, base_proto, options, stream_init_writable, new_target);
}

ant_value_t stream_construct_duplex(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target) {
  stream_init_constructors(js);
  return stream_construct(js, base_proto, options, stream_init_duplex, new_target);
}

static void stream_init_object(
  ant_t *js, ant_value_t obj, ant_value_t options,
  stream_init_fn init_fn
) {
  stream_init_constructors(js);
  if (!is_object_type(obj)) return;

  Ant_AsyncContext_Attach(js, obj);
  init_fn(js, obj, options);
  if (js_instance_of_proto(js, obj, js->builtins.stream_proto)) return;

  stream_private_state_t *priv = stream_private_state(obj);
  stream_define_stream_accessors(js, obj);
  stream_define_fields(js, obj, STREAM_ON_ENDPOINT);
  if (priv && priv->has_readable) stream_define_readable_accessors(js, obj);
  if (priv && priv->has_writable) stream_define_writable_accessors(js, obj);
}

void stream_init_readable_object(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_init_object(js, obj, options, stream_init_readable);
}

void stream_init_writable_object(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_init_object(js, obj, options, stream_init_writable);
}

void stream_init_duplex_object(ant_t *js, ant_value_t obj, ant_value_t options) {
  stream_init_object(js, obj, options, stream_init_duplex);
}

__attribute__((noinline))
static ant_value_t stream_readable_push_resource(
  ant_t *js, stream_private_state_t *priv, ant_value_t stream_obj, ant_value_t chunk, ant_value_t encoding
) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t result = Ant_Value_Undefined;
  GC_ROOT_PIN(js, result);

  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, Ant_AsyncContext_Recorded(stream_obj, Ant_Value_Undefined));
  result = stream_rs_add(js, priv, chunk, encoding, false);
  Ant_AsyncContext_LeaveHost(js, &scope);

  return result;
}

static ant_value_t stream_readable_finish(ant_t *js, stream_private_state_t *priv, ant_value_t stream_obj) {
  ant_value_t result = stream_rs_add(js, priv, Ant_Value_Null, Ant_Value_Undefined, false);
  if (is_err(result)) return result;

  priv = stream_readable_of(stream_obj);
  ant_value_t read = priv ? stream_rs_read(js, priv, 0, false) : Ant_Value_Null;
  return is_err(read) ? read : result;
}

__attribute__((noinline))
static ant_value_t stream_readable_finish_resource(ant_t *js, stream_private_state_t *priv, ant_value_t stream_obj) {
  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, Ant_AsyncContext_Recorded(stream_obj, Ant_Value_Undefined));
  ant_value_t result = stream_readable_finish(js, priv, stream_obj);
  Ant_AsyncContext_LeaveHost(js, &scope);

  return result;
}

static ant_value_t stream_call_raw_reader(
  ant_t *js, stream_private_state_t *priv, ant_value_t stream_obj, ant_value_t chunk
) {
  ant_async_scope_t scope;
  bool scoped = js->async_resources;
  if (scoped) Ant_AsyncContext_EnterHost(js, &scope, Ant_AsyncContext_Recorded(stream_obj, Ant_Value_Undefined));
  ant_value_t res = sv_call_value(js, priv->raw_reader, stream_obj, &chunk, 1);
  if (is_err(res)) {
    process_report_uncaught_exception_if_pending(js);
    res = priv->raw_paused ? Ant_Value_False : Ant_Value_True;
  } else {
    res = (res == Ant_Value_False || priv->raw_paused) ? Ant_Value_False : Ant_Value_True;
  }
  if (scoped) Ant_AsyncContext_LeaveHost(js, &scope);
  return res;
}

ant_value_t stream_readable_push(ant_t *js, ant_value_t stream_obj, ant_value_t chunk, ant_value_t encoding) {
  stream_init_constructors(js);
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_False;

  if (!is_null(chunk) && is_callable(priv->raw_reader))
    return stream_call_raw_reader(js, priv, stream_obj, chunk);

  if (!priv->readable.in_read) priv->readable.sync = false;
  if (__builtin_expect(js->async_resources, 0)) return stream_readable_push_resource(js, priv, stream_obj, chunk, encoding);
  return stream_rs_add(js, priv, chunk, encoding, false);
}

bool stream_set_raw_reader(ant_t *js, ant_value_t stream_obj, ant_value_t reader) {
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return false;
  stream_store(js, priv, &priv->raw_reader, reader);
  priv->raw_paused = false;
  priv->readable.reading = false;
  return true;
}

bool stream_set_raw_paused(ant_value_t stream_obj, bool paused) {
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return false;
  priv->raw_paused = paused;
  return true;
}

bool stream_is_raw_paused(ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  return priv && priv->raw_paused;
}

ant_value_t stream_detach_raw_reader(ant_t *js, ant_value_t stream_obj, ant_value_t extra) {
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_Undefined;
  stream_store(js, priv, &priv->raw_reader, Ant_Value_Undefined);
  priv->raw_paused = false;
  if (!is_undefined(extra) && !is_null(extra)) {
    return stream_readable_push(js, stream_obj, extra, Ant_Value_Undefined);
  }
  return Ant_Value_True;
}

ant_value_t stream_readable_end(ant_t *js, ant_value_t stream_obj) {
  stream_init_constructors(js);
  stream_private_state_t *priv = stream_readable_of(stream_obj);
  if (!priv) return Ant_Value_False;

  if (!priv->readable.in_read) priv->readable.sync = false;
  if (__builtin_expect(js->async_resources, 0)) return stream_readable_finish_resource(js, priv, stream_obj);
  return stream_readable_finish(js, priv, stream_obj);
}

static ant_value_t stream_construct_done(ant_params_t) {
  ant_value_t stream_obj = js_func_data(call_func);
  stream_private_state_t *priv = stream_private_state(stream_obj);
  ant_value_t err = nargs > 0 ? args[0] : Ant_Value_Undefined;
  bool failed = !is_undefined(err) && !is_null(err);

  if (!priv) return Ant_Value_Undefined;
  priv->constructing = false;

  if (priv->destroy_pending) {
    ant_value_t pending_err = priv->destroy_error;
    priv->destroy_pending = false;
    stream_store(js, priv, &priv->destroy_error, Ant_Value_Undefined);
    if (failed) stream_set_errored(js, priv, err);
    return stream_run_destroy(js, priv, failed ? err : pending_err);
  }

  if (failed) {
    sv_call_native_this(js, js_stream_destroy, stream_obj, &err, 1);
    return Ant_Value_Undefined;
  }

  if (priv->has_readable && priv->readable.need_readable) stream_rs_maybe_read_more(js, priv);
  if (priv->has_writable) return stream_writable_drain(js, priv);

  return Ant_Value_Undefined;
}

static ant_value_t stream_construct_tick(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t done = stream_make_once(js, js_heavy_mkfun(js, stream_construct_done, stream_obj), Ant_Value_Undefined);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, done);

  ant_value_t result = stream_call_prop(js, stream_obj, "_construct", &done, 1);
  if (is_err(result)) {
    ant_value_t err = js_take_thrown(js, result);
    stream_call_callback(js, done, &err, 1);
  }

  return Ant_Value_Undefined;
}

void stream_begin_construct(ant_t *js, ant_value_t stream_obj) {
  stream_private_state_t *priv = stream_private_state(stream_obj);
  if (!priv || priv->constructing) return;
  priv->constructing = true;
  stream_next_tick(js, stream_construct_tick, 1, stream_obj);
}

ant_value_t stream_construct(
  ant_t *js, ant_value_t base_proto, ant_value_t raw_options,
  stream_init_fn init_fn, ant_value_t new_target
) {
  ant_value_t proto = js_instance_proto_from_new_target(js, base_proto, new_target);
  bool subclassed = is_object_type(proto) && proto != base_proto;
  ant_value_t obj = Ant_Object_CreateBare(js);

  js_set_proto_init(obj, subclassed ? proto : base_proto);
  init_fn(js, obj, raw_options);
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  if (subclassed && is_callable(js_getprop_fallback(js, obj, "_construct"))) stream_begin_construct(js, obj);
  
  return obj;
}

ant_value_t stream_destroy(ant_t *js, ant_value_t stream_obj, ant_value_t error) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, error);
  ant_value_t result = stream_call_prop(js, stream_obj, "destroy", &error, 1);
  return result;
}

static ant_value_t js_stream_get_default_high_water_mark(ant_params_t) {
  bool object_mode = nargs > 0 && js_truthy(js, args[0]);
  return Ant_Value_FromNumber(stream_default_high_water_mark(js, object_mode));
}

static ant_value_t js_stream_set_default_high_water_mark(ant_params_t) {
  if (nargs < 2 || vtype(args[1]) != kTypeNumber || Ant_Value_AsNumberUnchecked(args[1]) < 0)
    return js_mkerr_typed(js, JS_ERR_RANGE, "setDefaultHighWaterMark requires a non-negative number");

  bool object_mode = js_truthy(js, args[0]);
  if (object_mode) js->defaults.stream_object_high_water_mark = Ant_Value_AsNumberUnchecked(args[1]);
  else js->defaults.stream_high_water_mark = Ant_Value_AsNumberUnchecked(args[1]);

  return Ant_Value_Undefined;
}

static bool stream_state_flag(ant_t *js, ant_value_t stream_obj, const char *state_key, const char *field) {
  ant_value_t state = js_get(js, stream_obj, state_key);
  return is_object_type(state) && js_truthy(js, js_get(js, state, field));
}

static ant_value_t js_stream_is_destroyed(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(stream_obj)) return Ant_Value_False;
  return Ant_Value_FromBool(stream_is_destroyed(js, stream_obj));
}

static ant_value_t js_stream_is_disturbed(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(stream_obj)) return Ant_Value_False;

  if (stream_state_flag(js, stream_obj, "_readableState", "dataEmitted")) return Ant_Value_True;
  if (stream_state_flag(js, stream_obj, "_readableState", "endEmitted")) return Ant_Value_False;
  
  return Ant_Value_FromBool(stream_is_destroyed(js, stream_obj));
}

static ant_value_t js_stream_is_errored(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(stream_obj)) return Ant_Value_False;

  return Ant_Value_FromBool(
    stream_state_flag(js, stream_obj, "_readableState", "errored") ||
    stream_state_flag(js, stream_obj, "_writableState", "errored")
  );
}

static ant_value_t js_stream_is_readable(ant_params_t) {
  ant_value_t stream_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (!is_object_type(stream_obj)) return Ant_Value_False;
  if (stream_is_destroyed(js, stream_obj)) return Ant_Value_False;
  if (js_truthy(js, js_get(js, stream_obj, "readableEnded"))) return Ant_Value_False;
  
  if (stream_state_flag(js, stream_obj, "_readableState", "ended")) return Ant_Value_False;
  if (stream_state_flag(js, stream_obj, "_readableState", "errored")) return Ant_Value_False;
  if (stream_state_flag(js, stream_obj, "_writableState", "errored")) return Ant_Value_False;
  
  return Ant_Value_FromBool(js_truthy(js, js_get(js, stream_obj, "readable")));
}

static void stream_web_copy_global(ant_t *js, ant_value_t obj, const char *name) {
  ant_value_t value = js_get(js, js->global, name);
  if (is_err(value)) return;
  js_set(js, obj, name, value);
}

// TODO: remove copy-on-start
static void stream_web_define_common(ant_t *js, ant_value_t obj) {
  stream_web_copy_global(js, obj, "ReadableStream");
  stream_web_copy_global(js, obj, "ReadableStreamDefaultReader");
  stream_web_copy_global(js, obj, "ReadableStreamDefaultController");
  stream_web_copy_global(js, obj, "WritableStream");
  stream_web_copy_global(js, obj, "WritableStreamDefaultWriter");
  stream_web_copy_global(js, obj, "WritableStreamDefaultController");
  stream_web_copy_global(js, obj, "TransformStream");
  stream_web_copy_global(js, obj, "TransformStreamDefaultController");
  stream_web_copy_global(js, obj, "ByteLengthQueuingStrategy");
  stream_web_copy_global(js, obj, "CountQueuingStrategy");
  stream_web_copy_global(js, obj, "TextEncoderStream");
  stream_web_copy_global(js, obj, "TextDecoderStream");
  stream_web_copy_global(js, obj, "CompressionStream");
  stream_web_copy_global(js, obj, "DecompressionStream");
}

ant_value_t stream_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  ant_value_t promises = Ant_Object_CreateBare(js);
  stream_init_constructors(js);

  js_set(js, promises, "pipeline", Ant_Function_Create(js_stream_promises_pipeline));
  js_set(js, promises, "finished", Ant_Function_Create(js_stream_promises_finished));

  js_set_module_default(js, lib, js->builtins.stream_ctor, "Stream");
  js_set(js, lib, "Readable", js->builtins.readable_ctor);
  js_set(js, lib, "Writable", js->builtins.writable_ctor);
  js_set(js, lib, "Duplex", js->builtins.duplex_ctor);
  js_set(js, lib, "Transform", js->builtins.stream_transform_ctor);
  js_set(js, lib, "PassThrough", js->builtins.passthrough_ctor);
  js_set(js, lib, "pipeline", Ant_Function_Create(js_stream_pipeline));
  js_set(js, lib, "finished", Ant_Function_CreateWithArity(js_stream_finished, 3));
  js_set(js, lib, "getDefaultHighWaterMark", Ant_Function_CreateWithArity(js_stream_get_default_high_water_mark, 1));
  js_set(js, lib, "setDefaultHighWaterMark", Ant_Function_CreateWithArity(js_stream_set_default_high_water_mark, 2));
  js_set(js, lib, "isDestroyed", Ant_Function_CreateWithArity(js_stream_is_destroyed, 1));
  js_set(js, lib, "isDisturbed", Ant_Function_CreateWithArity(js_stream_is_disturbed, 1));
  js_set(js, lib, "isErrored", Ant_Function_CreateWithArity(js_stream_is_errored, 1));
  js_set(js, lib, "isReadable", Ant_Function_CreateWithArity(js_stream_is_readable, 1));
  js_set(js, lib, "promises", promises);

  js_set(js, js->builtins.stream_ctor, "Readable", js->builtins.readable_ctor);
  js_set(js, js->builtins.stream_ctor, "Writable", js->builtins.writable_ctor);
  js_set(js, js->builtins.stream_ctor, "Duplex", js->builtins.duplex_ctor);
  js_set(js, js->builtins.stream_ctor, "Transform", js->builtins.stream_transform_ctor);
  js_set(js, js->builtins.stream_ctor, "PassThrough", js->builtins.passthrough_ctor);
  js_set(js, js->builtins.stream_ctor, "pipeline", js_get(js, lib, "pipeline"));
  js_set(js, js->builtins.stream_ctor, "finished", js_get(js, lib, "finished"));
  js_set(js, js->builtins.stream_ctor, "getDefaultHighWaterMark", js_get(js, lib, "getDefaultHighWaterMark"));
  js_set(js, js->builtins.stream_ctor, "setDefaultHighWaterMark", js_get(js, lib, "setDefaultHighWaterMark"));
  js_set(js, js->builtins.stream_ctor, "isDestroyed", js_get(js, lib, "isDestroyed"));
  js_set(js, js->builtins.stream_ctor, "isDisturbed", js_get(js, lib, "isDisturbed"));
  js_set(js, js->builtins.stream_ctor, "isErrored", js_get(js, lib, "isErrored"));
  js_set(js, js->builtins.stream_ctor, "isReadable", js_get(js, lib, "isReadable"));
  js_set(js, js->builtins.stream_ctor, "promises", promises);

  js_set(js, promises, "default", promises);
  js_set_slot_wb(js, promises, SLOT_DEFAULT, promises);
  js_set_tostringtag(js, lib, js_mkstr(js, "stream", 6));
  
  return lib;
}

ant_value_t stream_promises_library(ant_t *js) {
  ant_value_t stream_ns = js_esm_import_sync_cstr(js, "stream", 6);
  ant_value_t promises = 0;
  
  if (is_err(stream_ns)) return stream_ns;
  promises = js_get(js, stream_ns, "promises");
  
  if (!is_object_type(promises)) return js_mkerr(js, "stream.promises is not available");
  js_set(js, promises, "default", promises);
  js_set_slot_wb(js, promises, SLOT_DEFAULT, promises);
  
  return promises;
}

ant_value_t stream_web_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);

  stream_web_define_common(js, lib);
  js_set(js, lib, "default", lib);
  js_set_slot_wb(js, lib, SLOT_DEFAULT, lib);
  js_set_tostringtag(js, lib, js_mkstr(js, "stream/web", 10));

  return lib;
}
