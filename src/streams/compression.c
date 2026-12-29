#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "ant.h"
#include "cfunc.h"
#include "ptr.h"
#include "errors.h"
#include "internal.h"
#include "descriptors.h"

#include "modules/buffer.h"
#include "streams/brotli.h"
#include "streams/compression.h"
#include "streams/transform.h"

static constexpr uint32_t CS_Z_NATIVE_TAG = Ant_NativeTag("CSZS");
static constexpr uint32_t DS_Z_NATIVE_TAG = Ant_NativeTag("DSZS");

static constexpr uint32_t CS_BROTLI_NATIVE_TAG = Ant_NativeTag("CSBR");
static constexpr uint32_t DS_BROTLI_NATIVE_TAG = Ant_NativeTag("DSBR");

typedef struct {
  z_stream strm;
  zformat_t format;
  bool initialized;
} zstate_t;

static int zfmt_window_bits(zformat_t fmt, bool decompress) {
  switch (fmt) {
    case ZFMT_GZIP:        return decompress ? (15 + 32) : (15 + 16);
    case ZFMT_DEFLATE:     return 15;
    case ZFMT_DEFLATE_RAW: return -15;
    case ZFMT_BROTLI:      return 15;
  }
  return 15;
}

static int parse_format(ant_t *js, ant_value_t arg, zformat_t *out) {
  if (vtype(arg) != kTypeString) return -1;
  size_t len;
  const char *s = js_getstr(js, arg, &len);
  if (!s) return -1;
  if (len == 4 && !memcmp(s, "gzip", 4)) { *out = ZFMT_GZIP; return 0; }
  if (len == 7 && !memcmp(s, "deflate", 7)) { *out = ZFMT_DEFLATE; return 0; }
  if (len == 11 && !memcmp(s, "deflate-raw", 11)) { *out = ZFMT_DEFLATE_RAW; return 0; }
  if (len == 6 && !memcmp(s, "brotli", 6)) { *out = ZFMT_BROTLI; return 0; }
  return -1;
}

static ant_value_t get_ts(ant_value_t obj) {
  return js_get_slot(obj, SLOT_ENTRIES);
}

static void zstate_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  zstate_t *st = (zstate_t *)js_get_native(value, CS_Z_NATIVE_TAG);
  if (!st) return;
  if (st->initialized) deflateEnd(&st->strm);
  free(st);
  js_clear_native(value, CS_Z_NATIVE_TAG);
}

static void zstate_inflate_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  zstate_t *st = (zstate_t *)js_get_native(value, DS_Z_NATIVE_TAG);
  if (!st) return;
  if (st->initialized) inflateEnd(&st->strm);
  free(st);
  js_clear_native(value, DS_Z_NATIVE_TAG);
}

static void brotli_state_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  uint32_t tag = CS_BROTLI_NATIVE_TAG;
  brotli_stream_state_t *st = (brotli_stream_state_t *)js_get_native(value, tag);
  if (!st) {
    tag = DS_BROTLI_NATIVE_TAG;
    st = (brotli_stream_state_t *)js_get_native(value, tag);
  }
  if (!st) return;
  brotli_stream_state_destroy(st);
  js_clear_native(value, tag);
}

static ant_value_t enqueue_buffer(ant_t *js, ant_value_t ctrl_obj, const uint8_t *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  memcpy(ab->data, data, len);
  ant_value_t arr = create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.typedarray_protos[TYPED_ARRAY_UINT8]);
  if (!ts_is_controller(ctrl_obj))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid TransformStreamDefaultController");
  return ts_ctrl_enqueue(js, ctrl_obj, arr);
}

#define ZCHUNK_SIZE 16384

static ant_value_t cs_transform(ant_params_t) {
  ant_value_t ctrl_obj = (nargs > 1) ? args[1] : Ant_Value_Undefined;
  ant_value_t chunk = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  
  const uint8_t *input = NULL;
  size_t input_len = 0;

  if (!is_object_type(chunk) || !buffer_source_get_bytes(js, chunk, &input, &input_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");

  if (!input || input_len == 0) return Ant_Value_Undefined;

  brotli_stream_state_t *brotli_st = (brotli_stream_state_t *)js_get_native(call_func, CS_BROTLI_NATIVE_TAG);
  if (brotli_st)
    return brotli_stream_transform(js, brotli_st, ctrl_obj, input, input_len);
  
  zstate_t *st = (zstate_t *)js_get_native(call_func, CS_Z_NATIVE_TAG);
  if (!st) 
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid CompressionStream");

  st->strm.next_in = (Bytef *)input;
  st->strm.avail_in = (uInt)input_len;

  uint8_t out_buf[ZCHUNK_SIZE];
  do {
    st->strm.next_out = out_buf;
    st->strm.avail_out = ZCHUNK_SIZE;
    int ret = deflate(&st->strm, Z_NO_FLUSH);
    if (ret == Z_STREAM_ERROR)
      return js_mkerr_typed(js, JS_ERR_TYPE, "Compression failed");
    size_t have = ZCHUNK_SIZE - st->strm.avail_out;
    if (have > 0) {
      ant_value_t r = enqueue_buffer(js, ctrl_obj, out_buf, have);
      if (is_err(r)) return r;
    }
  } while (st->strm.avail_out == 0);

  return Ant_Value_Undefined;
}

static ant_value_t cs_flush(ant_params_t) {
  ant_value_t ctrl_obj = (nargs > 0) ? args[0] : Ant_Value_Undefined;

  brotli_stream_state_t *brotli_st = (brotli_stream_state_t *)js_get_native(call_func, CS_BROTLI_NATIVE_TAG);
  if (brotli_st)
    return brotli_stream_flush(js, brotli_st, ctrl_obj);
  
  zstate_t *st = (zstate_t *)js_get_native(call_func, CS_Z_NATIVE_TAG);
  if (!st) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid CompressionStream");

  st->strm.next_in = NULL;
  st->strm.avail_in = 0;

  uint8_t out_buf[ZCHUNK_SIZE];
  int ret;
  do {
    st->strm.next_out = out_buf;
    st->strm.avail_out = ZCHUNK_SIZE;
    ret = deflate(&st->strm, Z_FINISH);
    size_t have = ZCHUNK_SIZE - st->strm.avail_out;
    if (have > 0) {
      ant_value_t r = enqueue_buffer(js, ctrl_obj, out_buf, have);
      if (is_err(r)) return r;
    }
  } while (ret != Z_STREAM_END);

  return Ant_Value_Undefined;
}

static ant_value_t js_cs_get_readable(ant_params_t) {
  ant_value_t ts_obj = get_ts(call_this);
  if (!ts_is_stream(ts_obj)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid CompressionStream");
  return ts_stream_readable(ts_obj);
}

static ant_value_t js_cs_get_writable(ant_params_t) {
  ant_value_t ts_obj = get_ts(call_this);
  if (!ts_is_stream(ts_obj)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid CompressionStream");
  return ts_stream_writable(ts_obj);
}

static ant_value_t js_cs_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "CompressionStream constructor requires 'new'");

  if (nargs < 1)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct 'CompressionStream': 1 argument required");

  zformat_t fmt;
  if (parse_format(js, args[0], &fmt) < 0)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct 'CompressionStream': Unsupported compression format");

  zstate_t *st = NULL;
  brotli_stream_state_t *brotli = NULL;
  if (fmt == ZFMT_BROTLI) {
    brotli = brotli_stream_state_new(false);
    if (!brotli) return js_mkerr(js, "Failed to initialize compression");
  } else {
    st = calloc(1, sizeof(zstate_t));
    if (!st) return Ant_Error_CreateOutOfMemory(js);
    st->format = fmt;
    int ret = deflateInit2(&st->strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
      zfmt_window_bits(fmt, false), 8, Z_DEFAULT_STRATEGY);
    if (ret != Z_OK) { free(st); return js_mkerr(js, "Failed to initialize compression"); }
    st->initialized = true;
  }

  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t proto = js_instance_proto_from_new_target(js, js->builtins.cs_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  js_set_native(obj, fmt == ZFMT_BROTLI ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI ? CS_BROTLI_NATIVE_TAG : CS_Z_NATIVE_TAG);
  js_set_finalizer(obj, fmt == ZFMT_BROTLI ? brotli_state_finalize : zstate_finalize);

  ant_value_t transformer = Ant_Object_CreateBare(js);
  
  ant_value_t transform_fn = js_heavy_mkfun_native(js, cs_transform, fmt == ZFMT_BROTLI 
    ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI
    ? CS_BROTLI_NATIVE_TAG : CS_Z_NATIVE_TAG
  );
  
  ant_value_t flush_fn = js_heavy_mkfun_native(js, cs_flush, fmt == ZFMT_BROTLI 
    ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI 
    ? CS_BROTLI_NATIVE_TAG : CS_Z_NATIVE_TAG
  );
  
  js_set(js, transformer, "transform", transform_fn);
  js_set(js, transformer, "flush", flush_fn);

  ant_value_t ts_obj = ts_create(js, transformer, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);

  if (is_err(ts_obj)) {
    if (fmt == ZFMT_BROTLI) brotli_stream_state_destroy(brotli);
    else { deflateEnd(&st->strm); free(st); }
    return ts_obj;
  }
  
  js_set_slot_wb(js, obj, SLOT_ENTRIES, ts_obj);
  js_set_slot_wb(js, transform_fn, SLOT_ENTRIES, obj);
  js_set_slot_wb(js, flush_fn, SLOT_ENTRIES, obj);

  return obj;
}

static ant_value_t ds_transform(ant_params_t) {
  ant_value_t ctrl_obj = (nargs > 1) ? args[1] : Ant_Value_Undefined;

  ant_value_t chunk = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  const uint8_t *input = NULL;
  size_t input_len = 0;

  if (!is_object_type(chunk) || !buffer_source_get_bytes(js, chunk, &input, &input_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");

  if (!input || input_len == 0) return Ant_Value_Undefined;
  brotli_stream_state_t *brotli_st = (brotli_stream_state_t *)js_get_native(call_func, DS_BROTLI_NATIVE_TAG);
  if (brotli_st)
    return brotli_stream_transform(js, brotli_st, ctrl_obj, input, input_len);
  
  zstate_t *st = (zstate_t *)js_get_native(call_func, DS_Z_NATIVE_TAG);
  if (!st)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid DecompressionStream");

  st->strm.next_in = (Bytef *)input;
  st->strm.avail_in = (uInt)input_len;

  uint8_t out_buf[ZCHUNK_SIZE];
  do {
    st->strm.next_out = out_buf;
    st->strm.avail_out = ZCHUNK_SIZE;
    int ret = inflate(&st->strm, Z_NO_FLUSH);
    if (ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR)
      return js_mkerr_typed(js, JS_ERR_TYPE, "Decompression failed");
    size_t have = ZCHUNK_SIZE - st->strm.avail_out;
    if (have > 0) {
      ant_value_t r = enqueue_buffer(js, ctrl_obj, out_buf, have);
      if (is_err(r)) return r;
    }
    if (ret == Z_STREAM_END) break;
  } while (st->strm.avail_out == 0);

  return Ant_Value_Undefined;
}

static ant_value_t ds_flush(ant_params_t) {
  ant_value_t ctrl_obj = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  brotli_stream_state_t *st = (brotli_stream_state_t *)js_get_native(call_func, DS_BROTLI_NATIVE_TAG);
  if (st)
    return brotli_stream_flush(js, st, ctrl_obj);
  return Ant_Value_Undefined;
}

static ant_value_t js_ds_get_readable(ant_params_t) {
  ant_value_t ts_obj = get_ts(call_this);
  if (!ts_is_stream(ts_obj)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid DecompressionStream");
  return ts_stream_readable(ts_obj);
}

static ant_value_t js_ds_get_writable(ant_params_t) {
  ant_value_t ts_obj = get_ts(call_this);
  if (!ts_is_stream(ts_obj)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid DecompressionStream");
  return ts_stream_writable(ts_obj);
}

static ant_value_t js_ds_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "DecompressionStream constructor requires 'new'");

  if (nargs < 1)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct 'DecompressionStream': 1 argument required");

  zformat_t fmt;
  if (parse_format(js, args[0], &fmt) < 0)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct 'DecompressionStream': Unsupported compression format");

  zstate_t *st = NULL;
  brotli_stream_state_t *brotli = NULL;
  if (fmt == ZFMT_BROTLI) {
    brotli = brotli_stream_state_new(true);
    if (!brotli) return js_mkerr(js, "Failed to initialize decompression");
  } else {
    st = calloc(1, sizeof(zstate_t));
    if (!st) return Ant_Error_CreateOutOfMemory(js);
    st->format = fmt;
    int ret = inflateInit2(&st->strm, zfmt_window_bits(fmt, true));
    if (ret != Z_OK) { free(st); return js_mkerr(js, "Failed to initialize decompression"); }
    st->initialized = true;
  }

  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t proto = js_instance_proto_from_new_target(js, js->builtins.ds_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  js_set_native(obj, fmt == ZFMT_BROTLI ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI ? DS_BROTLI_NATIVE_TAG : DS_Z_NATIVE_TAG);
  js_set_finalizer(obj, fmt == ZFMT_BROTLI ? brotli_state_finalize : zstate_inflate_finalize);

  ant_value_t transformer = Ant_Object_CreateBare(js);
  
  ant_value_t transform_fn = js_heavy_mkfun_native(js, ds_transform, fmt == ZFMT_BROTLI 
    ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI 
    ? DS_BROTLI_NATIVE_TAG : DS_Z_NATIVE_TAG
  );
  
  ant_value_t flush_fn = js_heavy_mkfun_native(js, ds_flush, fmt == ZFMT_BROTLI 
    ? (void *)brotli : (void *)st, fmt == ZFMT_BROTLI 
    ? DS_BROTLI_NATIVE_TAG : DS_Z_NATIVE_TAG
  );
  
  js_set(js, transformer, "transform", transform_fn);
  js_set(js, transformer, "flush", flush_fn);

  ant_value_t ts_obj = ts_create(js, transformer, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);

  if (is_err(ts_obj)) {
    if (fmt == ZFMT_BROTLI) brotli_stream_state_destroy(brotli);
    else { inflateEnd(&st->strm); free(st); }
    return ts_obj;
  }

  js_set_slot_wb(js, obj, SLOT_ENTRIES, ts_obj);
  js_set_slot_wb(js, transform_fn, SLOT_ENTRIES, obj);
  js_set_slot_wb(js, flush_fn, SLOT_ENTRIES, obj);
  
  return obj;
}

void init_compression_stream_module(ant_t *js) {
  ant_value_t g = js_glob(js);

  js->builtins.cs_proto = Ant_Object_CreateBare(js);
  js_set_getter_desc(js, js->builtins.cs_proto, "readable", 8, Ant_Function_Create(js_cs_get_readable), JS_DESC_C);
  js_set_getter_desc(js, js->builtins.cs_proto, "writable", 8, Ant_Function_Create(js_cs_get_writable), JS_DESC_C);
  js_set_tostringtag(js, js->builtins.cs_proto, js_mkstr(js, "CompressionStream", 17));

  ant_value_t cs_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_cs_ctor, js->builtins.cs_proto, "CompressionStream", 1);
  js_set(js, g, "CompressionStream", cs_ctor);
  js_set_descriptor(js, g, "CompressionStream", 17, JS_DESC_W | JS_DESC_C);

  js->builtins.ds_proto = Ant_Object_CreateBare(js);
  js_set_getter_desc(js, js->builtins.ds_proto, "readable", 8, Ant_Function_Create(js_ds_get_readable), JS_DESC_C);
  js_set_getter_desc(js, js->builtins.ds_proto, "writable", 8, Ant_Function_Create(js_ds_get_writable), JS_DESC_C);
  js_set_tostringtag(js, js->builtins.ds_proto, js_mkstr(js, "DecompressionStream", 19));

  ant_value_t ds_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_ds_ctor, js->builtins.ds_proto, "DecompressionStream", 1);
  js_set(js, g, "DecompressionStream", ds_ctor);
  js_set_descriptor(js, g, "DecompressionStream", 19, JS_DESC_W | JS_DESC_C);
}
