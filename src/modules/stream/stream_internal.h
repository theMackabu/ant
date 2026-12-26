#pragma once

#include "gc.h"
#include "silver/engine.h"
#include "modules/iterator.h"
#include "modules/textcodec.h"

static constexpr uint32_t STREAM_OP_TAG = Ant_NativeTag("STRO");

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

typedef enum {
  CONSUME_ARRAY_BUFFER,
  CONSUME_BLOB,
  CONSUME_BUFFER,
  CONSUME_BYTES,
  CONSUME_TEXT,
  CONSUME_JSON
} stream_consumer_t;

typedef struct {
  stream_consumer_t kind;
  td_state_t decoder;
} stream_consume_extra_t;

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

void stream_op_barrier(ant_t *js, stream_op_t *op);
stream_op_t *stream_op_alloc(ant_t *js, stream_op_kind_t kind, ant_value_t *holder_out);
ant_value_t stream_call(ant_t *js, ant_value_t fn, ant_value_t this_val, ant_args_t);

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

static inline void stream_op_store(ant_t *js, stream_op_t *op, ant_value_t *field, ant_value_t value) {
  *field = value;
  gc_write_barrier(js, op->holder, value);
}
