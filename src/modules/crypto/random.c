#include <compat.h> // IWYU pragma: keep

#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <uv.h>

#include <openssl/mem.h>
#include <openssl/rand.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wimplicit-int-conversion"
#include <uuidv7.h>
#pragma GCC diagnostic pop

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "list.h"
#include "sync.h"

#include "gc/modules.h"
#include "gc/roots.h"
#include "gc/uv.h"
#include "silver/vm.h"
#include "crypto_internal.h"

#include "modules/buffer.h"
#include "modules/crypto.h"
#include "modules/microtasks.h"
#include "modules/process.h"
#include "modules/async_context.h"

static constexpr double MAX_SAFE_INTEGER = 9007199254740991.0;
static constexpr double RANDOM_FILL_MAX_LENGTH = 2147483647.0;
static constexpr double RANDOM_INT_MAX_RANGE = 281474976710655.0;
static constexpr uint64_t RANDOM_INT_MASK = 281474976710655ULL;
static constexpr size_t RANDOM_INT_CACHE_WORDS = 64;
static constexpr size_t RANDOM_VALUES_MAX_LENGTH = 65536;
static constexpr size_t UUID_CACHE_SIZE = 128;

struct crypto_random_job_s {
  crypto_random_job_t *next;
  crypto_random_job_t **pprev;
  uv_work_t work;
  ant_t *js;
  ant_value_t target;
  ant_value_t callback;
  ant_value_t context;
  ArrayBufferData *storage;
  uint8_t *bytes;
  size_t size;
  bool failed;
};

static _Thread_local struct {
  uint64_t words[RANDOM_INT_CACHE_WORDS];
  size_t remaining;
} random_int_cache;

static _Thread_local struct {
  uint8_t uuids[UUID_CACHE_SIZE][16];
  size_t remaining;
} uuid_cache;

static ant_mutex_t uuidv7_lock = ANT_MUTEX_INIT;
static uint8_t uuidv7_prev[16] = {0};
static uint8_t uuidv7_rand[256] = {0};
static size_t uuidv7_rand_consumed = sizeof(uuidv7_rand);

#define UUID_HEX_DIGIT(n) ((char)((n) < 10 ? '0' + (n) : 'a' - 10 + (n)))
#define UUID_HEX2(i) { UUID_HEX_DIGIT((i) >> 4), UUID_HEX_DIGIT((i) & 15) }
#define UUID_HEX16(h) \
  UUID_HEX2((h) * 16 + 0), UUID_HEX2((h) * 16 + 1), UUID_HEX2((h) * 16 + 2), UUID_HEX2((h) * 16 + 3),   \
  UUID_HEX2((h) * 16 + 4), UUID_HEX2((h) * 16 + 5), UUID_HEX2((h) * 16 + 6), UUID_HEX2((h) * 16 + 7),   \
  UUID_HEX2((h) * 16 + 8), UUID_HEX2((h) * 16 + 9), UUID_HEX2((h) * 16 + 10), UUID_HEX2((h) * 16 + 11), \
  UUID_HEX2((h) * 16 + 12), UUID_HEX2((h) * 16 + 13), UUID_HEX2((h) * 16 + 14), UUID_HEX2((h) * 16 + 15)

static const char uuid_hex_lut[256][2] = {
  UUID_HEX16(0), UUID_HEX16(1), UUID_HEX16(2), UUID_HEX16(3),
  UUID_HEX16(4), UUID_HEX16(5), UUID_HEX16(6), UUID_HEX16(7),
  UUID_HEX16(8), UUID_HEX16(9), UUID_HEX16(10), UUID_HEX16(11),
  UUID_HEX16(12), UUID_HEX16(13), UUID_HEX16(14), UUID_HEX16(15),
};

int Ant_Crypto_FillRandom(void *buf, size_t len) {
  if (len == 0) return 0;
  if (len > (size_t)INT_MAX) return -1;
  return RAND_bytes(buf, (int)len) == 1 ? 0 : -1;
}

ant_value_t crypto_random_error(ant_t *js) {
  return js_mkerr(js, "secure random generation failed");
}

static inline void uuid_format(const uint8_t uuid[16], char out[37]) {
  static const uint8_t offsets[16] = { 0, 2, 4, 6, 9, 11, 14, 16, 19, 21, 24, 26, 28, 30, 32, 34 };
  for (size_t i = 0; i < 16; i++) memcpy(out + offsets[i], uuid_hex_lut[uuid[i]], 2);

  out[8] = out[13] = out[18] = out[23] = '-';
  out[36] = '\0';
}

static bool uuid_take_cached(uint8_t out[16]) {
  if (uuid_cache.remaining == 0) {
    if (Ant_Crypto_FillRandom(uuid_cache.uuids, sizeof(uuid_cache.uuids)) < 0) return false;
    uuid_cache.remaining = UUID_CACHE_SIZE;
  }

  uint8_t *entry = uuid_cache.uuids[--uuid_cache.remaining];
  memcpy(out, entry, 16);
  OPENSSL_cleanse(entry, 16);
  return true;
}

static void uuid_format_v4(uint8_t uuid[16], char out[37]) {
  uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x40);
  uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
  uuid_format(uuid, out);
}

int Ant_Crypto_RandomUUID(char out[37]) {
  uint8_t uuid[16];
  if (!out || Ant_Crypto_FillRandom(uuid, sizeof(uuid)) < 0) return -1;
  uuid_format_v4(uuid, out);
  return 0;
}

int uuidv7_new(uint8_t *uuid_out) {
  struct timespec tp;
  clock_gettime(CLOCK_REALTIME, &tp);
  uint64_t unix_ts_ms = (uint64_t)tp.tv_sec * 1000 + tp.tv_nsec / 1000000;

  ant_mutex_lock(&uuidv7_lock);
  if (uuidv7_rand_consumed > sizeof(uuidv7_rand) - 10) {
    if (Ant_Crypto_FillRandom(uuidv7_rand, sizeof(uuidv7_rand)) < 0) {
      ant_mutex_unlock(&uuidv7_lock);
      return -1;
    }
    uuidv7_rand_consumed = 0;
  }

  int8_t status = uuidv7_generate(uuidv7_prev, unix_ts_ms, &uuidv7_rand[uuidv7_rand_consumed], uuidv7_prev);
  uuidv7_rand_consumed += uuidv7_status_n_rand_consumed(status);

  memcpy(uuid_out, uuidv7_prev, 16);
  ant_mutex_unlock(&uuidv7_lock);

  return status;
}

ant_value_t crypto_random(ant_params_t) {
  unsigned int value = 0;
  if (Ant_Crypto_FillRandom(&value, sizeof(value)) < 0) return crypto_random_error(js);
  return Ant_Value_FromNumber((double)value);
}

static ant_value_t crypto_make_uuid_v4(ant_t *js, bool cached) {
  uint8_t uuid[16];
  bool filled = cached ? uuid_take_cached(uuid) : Ant_Crypto_FillRandom(uuid, sizeof(uuid)) == 0;
  if (!filled) return crypto_random_error(js);

  char text[37];
  uuid_format_v4(uuid, text);
  return js_mkstr(js, text, 36);
}

ant_value_t crypto_web_random_uuid(ant_params_t) {
  return crypto_make_uuid_v4(js, true);
}

ant_value_t crypto_node_random_uuid(ant_params_t) {
  if (nargs == 0 || !is_object_type(args[0])) return crypto_make_uuid_v4(js, true);

  bool uncached = js_truthy(js, js_get(js, args[0], "disableEntropyCache"));
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  return crypto_make_uuid_v4(js, !uncached);
}

ant_value_t crypto_random_uuid_v7(ant_params_t) {
  uint8_t uuid[16];
  char text[37];

  if (uuidv7_new(uuid) < 0) return js_mkerr(js, "UUIDv7 generation failed");
  uuidv7_to_string(uuid, text);

  return js_mkstr(js, text, 36);
}

ant_value_t crypto_get_random_values(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "getRandomValues requires a TypedArray argument");

  TypedArrayData *ta = buffer_get_typedarray_data(args[0]);
  if (!ta) return js_mkerr_typed(js, JS_ERR_TYPE, "getRandomValues requires a TypedArray argument");

  uint8_t *bytes = NULL;
  size_t len = 0;
  Ant_Buffer_GetViewBytes(ta, &bytes, &len);

  if (len > RANDOM_VALUES_MAX_LENGTH) return js_mkerr(js, "TypedArray byte length exceeds 65536");
  if (Ant_Crypto_FillRandom(bytes, len) < 0) return crypto_random_error(js);

  return args[0];
}

static inline ant_value_t invalid_target(ant_t *js, ant_value_t value) {
  return Ant_Error_CreateInvalidArgType(js, "buf", "an instance of ArrayBuffer or ArrayBufferView", value);
}

static inline ant_value_t invalid_callback(ant_t *js, ant_value_t value) {
  return Ant_Error_CreateInvalidArgType(js, "callback", "of type function", value);
}

static bool mutable_bytes(
  ant_value_t value, uint8_t **out, size_t *len,
  size_t *element_size, ArrayBufferData **storage
) {
  *element_size = 1;

  TypedArrayData *ta = buffer_get_typedarray_data(value);
  if (ta) {
    *element_size = get_element_size(ta->type);
    *storage = ta->buffer;
    Ant_Buffer_GetViewBytes(ta, out, len);
    return true;
  }

  DataViewData *dv = buffer_get_dataview_data(value);
  if (dv) {
    *storage = dv->buffer;
    Ant_Buffer_GetViewBytes(dv, out, len);
    return true;
  }

  ArrayBufferData *ab = buffer_get_arraybuffer_data(value);
  if (!ab) return false;

  bool live = Ant_Buffer_IsLive(ab);
  *storage = ab;
  *out = live ? ab->data : NULL;
  *len = live ? ab->length : 0;

  return true;
}

static ant_value_t parse_size(ant_t *js, ant_value_t value, size_t element_size, double *out) {
  if (vtype(value) != kTypeNumber) return Ant_Error_CreateInvalidArgType(js, "size", "of type number", value);
  double size = Ant_Value_AsNumberUnchecked(value) * (double)element_size;

  if (isnan(size) || size < 0 || size > RANDOM_FILL_MAX_LENGTH) {
    char range[64];
    snprintf(range, sizeof(range), ">= 0 && <= %.0f", RANDOM_FILL_MAX_LENGTH);
    return Ant_Error_CreateOutOfRange(js, "size", range, Ant_Value_FromNumber(size));
  }

  *out = size;
  return Ant_Value_Undefined;
}

static ant_value_t parse_fill_range(
  ant_t *js, ant_value_t offset_val, ant_value_t size_val,
  size_t length, size_t element_size, size_t *out_offset, size_t *out_size
) {
  char range[64];

  if (vtype(offset_val) != kTypeNumber)
    return Ant_Error_CreateInvalidArgType(js, "offset", "of type number", offset_val);

  double offset = Ant_Value_AsNumberUnchecked(offset_val) * (double)element_size;
  double max_offset = fmin((double)length, RANDOM_FILL_MAX_LENGTH);

  if (isnan(offset) || offset < 0 || offset > max_offset) {
    snprintf(range, sizeof(range), ">= 0 && <= %.0f", max_offset);
    return Ant_Error_CreateOutOfRange(js, "offset", range, Ant_Value_FromNumber(offset));
  }

  *out_offset = (size_t)offset;
  *out_size = length - *out_offset;
  if (is_undefined(size_val)) return Ant_Value_Undefined;

  double size = 0;
  ant_value_t parsed = parse_size(js, size_val, element_size, &size);
  if (is_err(parsed)) return parsed;

  double end = size + (double)*out_offset;
  if (end > (double)length) {
    snprintf(range, sizeof(range), "<= %zu", length);
    return Ant_Error_CreateOutOfRange(js, "size + offset", range, Ant_Value_FromNumber(end));
  }

  *out_size = (size_t)size;
  return Ant_Value_Undefined;
}

static void job_free(crypto_random_job_t *job) {
  Ant_List_Remove(job);
  free_array_buffer_data(job->js, job->storage);
  free(job);
}

static void job_work(uv_work_t *work) {
  crypto_random_job_t *job = work->data;
  job->failed = Ant_Crypto_FillRandom(job->bytes, job->size) < 0;
}

static void job_done(uv_work_t *work, int status) {
  GC_UV_CALLBACK(work);
  crypto_random_job_t *job = work->data;

  ant_t *js = job->js;
  ant_value_t target = job->target;
  ant_value_t callback = job->callback;
  ant_value_t context = job->context;
  bool failed = job->failed || status < 0;

  job_free(job);
  if (js->destroying) return;

  ANT_HOST_CONTEXT(js, context);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, target);
  GC_ROOT_PIN(js, callback);

  ant_value_t error = failed ? js_take_thrown(js, crypto_random_error(js)) : Ant_Value_Null;
  GC_ROOT_PIN(js, error);

  ant_value_t cb_args[2] = { error, failed ? Ant_Value_Undefined : target };
  sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, cb_args, 2, NULL, Ant_Value_Undefined);
  process_report_uncaught_exception_if_pending(js);
  process_microtasks(js);

}

static ant_value_t fill_async(
  ant_t *js, ant_value_t target, ArrayBufferData *storage,
  uint8_t *bytes, size_t size, ant_value_t callback
) {
  if (size == 0) {
    ant_value_t cb_args[2] = { Ant_Value_Null, target };
    ant_value_t result = Ant_Error_CallCallback(js, callback, Ant_Value_Undefined, cb_args, 2);
    return is_err(result) ? result : Ant_Value_Undefined;
  }

  crypto_random_job_t *job = calloc(1, sizeof(*job));
  if (!job) return Ant_Error_CreateOutOfMemory(js);

  ArrayBufferData *root = storage->owner ? storage->owner : storage;
  root->ref_count++;

  job->js = js;
  job->target = target;
  job->callback = callback;
  job->context = js->async_context;
  job->storage = root;
  job->bytes = bytes;
  job->size = size;
  job->work.data = job;
  Ant_List_Insert(&js->crypto_random_jobs, job);

  int rc = uv_queue_work(js->loop, &job->work, job_work, job_done);
  if (rc == 0) return Ant_Value_Undefined;

  job_free(job);
  return js_mkerr(js, "%s", uv_strerror(rc));
}

void gc_mark_crypto(ant_t *js, gc_mark_fn mark) {
  for (crypto_random_job_t *job = js->crypto_random_jobs; job; job = job->next) {
    mark(js, job->target);
    mark(js, job->callback);
    if (!is_undefined(job->context)) mark(js, job->context);
  }
}

ant_value_t crypto_random_bytes(ant_params_t) {
  ant_value_t size_val = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;

  double requested = 0;
  ant_value_t parsed = parse_size(js, size_val, 1, &requested);
  if (is_err(parsed)) return parsed;

  bool is_sync = is_undefined(callback);
  if (!is_sync && !crypto_is_callback(callback)) return invalid_callback(js, callback);

  size_t size = (size_t)requested;
  ArrayBufferData *buffer = create_array_buffer_data(js, size);
  if (!buffer) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t result = create_typed_array(js, TYPED_ARRAY_UINT8, buffer, 0, size, js->builtins.buffer_proto);
  if (is_err(result)) return result;

  if (!is_sync) return fill_async(js, result, buffer, buffer->data, size, callback);
  if (Ant_Crypto_FillRandom(buffer->data, size) < 0) return crypto_random_error(js);

  return result;
}

ant_value_t crypto_deprecated_random_bytes(ant_params_t) {
  static atomic_bool warned;
  if (atomic_exchange(&warned, true)) return crypto_random_bytes(js, args, nargs, call_new_target, call_this, call_func);

  ant_value_t process = js_get(js, js_glob(js), "process");
  ant_value_t emit = is_object_type(process) ? js_get(js, process, "emitWarning") : Ant_Value_Undefined;

  if (crypto_is_callback(emit)) {
    ant_value_t name = js_get(js, call_func, "name");
    char message[64];
    int len = snprintf(
      message, sizeof(message), "crypto.%s is deprecated.",
      vtype(name) == kTypeString ? js_getstr(js, name, NULL) : "randomBytes"
    );

    ant_value_t warning_args[3] = {
      js_mkstr(js, message, (size_t)len),
      Ant_String_FromLiteral(js, "DeprecationWarning"),
      Ant_String_FromLiteral(js, "DEP0115"),
    };

    ant_value_t warned_result = sv_vm_call(js->vm, js, emit, process, warning_args, 3, NULL, Ant_Value_Undefined);
    if (is_err(warned_result)) return warned_result;
  }

  return crypto_random_bytes(js, args, nargs, call_new_target, call_this, call_func);
}

ant_value_t crypto_random_fill_sync(ant_params_t) {
  ant_value_t target = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t offset_val = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t size_val = nargs > 2 ? args[2] : Ant_Value_Undefined;

  uint8_t *bytes = NULL;
  ArrayBufferData *storage = NULL;
  size_t len = 0, element_size = 1, offset = 0, size = 0;

  if (!mutable_bytes(target, &bytes, &len, &element_size, &storage)) return invalid_target(js, target);
  if (is_undefined(offset_val)) offset_val = Ant_Value_FromNumber(0);

  ant_value_t range = parse_fill_range(js, offset_val, size_val, len, element_size, &offset, &size);
  if (is_err(range)) return range;

  if (Ant_Crypto_FillRandom(bytes + offset, size) < 0) return crypto_random_error(js);
  return target;
}

ant_value_t crypto_random_fill(ant_params_t) {
  ant_value_t target = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t offset_val = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t size_val = nargs > 2 ? args[2] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 3 ? args[3] : Ant_Value_Undefined;

  uint8_t *bytes = NULL;
  ArrayBufferData *storage = NULL;
  size_t len = 0, element_size = 1, offset = 0, size = 0;

  if (!mutable_bytes(target, &bytes, &len, &element_size, &storage)) return invalid_target(js, target);

  if (crypto_is_callback(offset_val)) {
    callback = offset_val;
    offset_val = Ant_Value_FromNumber(0);
    size_val = Ant_Value_Undefined;
  } else if (crypto_is_callback(size_val)) {
    callback = size_val;
    size_val = Ant_Value_Undefined;
  } else if (!crypto_is_callback(callback)) return invalid_callback(js, callback);

  ant_value_t range = parse_fill_range(js, offset_val, size_val, len, element_size, &offset, &size);
  if (is_err(range)) return range;

  return fill_async(js, target, storage, bytes + offset, size, callback);
}

static inline bool is_safe_integer(ant_value_t value) {
  if (vtype(value) != kTypeNumber) return false;
  double number = Ant_Value_AsNumberUnchecked(value);
  return isfinite(number) && number == trunc(number) && fabs(number) <= MAX_SAFE_INTEGER;
}

static inline bool random_int_sample(uint64_t *out) {
  if (random_int_cache.remaining == 0) {
    if (Ant_Crypto_FillRandom(random_int_cache.words, sizeof(random_int_cache.words)) < 0) return false;
    random_int_cache.remaining = RANDOM_INT_CACHE_WORDS;
  }

  *out = random_int_cache.words[--random_int_cache.remaining] & RANDOM_INT_MASK;
  return true;
}

ant_value_t crypto_random_int(ant_params_t) {
  ant_value_t min_val = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t max_val = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;

  bool min_omitted = is_undefined(max_val) || crypto_is_callback(max_val);
  if (min_omitted) {
    callback = max_val;
    max_val = min_val;
    min_val = Ant_Value_FromNumber(0);
  }

  bool is_sync = is_undefined(callback);
  if (!is_sync && !crypto_is_callback(callback)) return invalid_callback(js, callback);

  if (!is_safe_integer(min_val)) return Ant_Error_CreateInvalidArgType(js, "min", "a safe integer", min_val);
  if (!is_safe_integer(max_val)) return Ant_Error_CreateInvalidArgType(js, "max", "a safe integer", max_val);

  double min = Ant_Value_AsNumberUnchecked(min_val);
  double max = Ant_Value_AsNumberUnchecked(max_val);
  char range_text[64];

  if (max <= min) {
    snprintf(range_text, sizeof(range_text), "greater than the value of \"min\" (%.0f)", min == 0 ? 0.0 : min);
    return Ant_Error_CreateOutOfRange(js, "max", range_text, max_val);
  }

  double range_size = max - min;
  if (range_size > RANDOM_INT_MAX_RANGE) {
    snprintf(range_text, sizeof(range_text), "<= %.0f", RANDOM_INT_MAX_RANGE);
    return Ant_Error_CreateOutOfRange(js, min_omitted ? "max" : "max - min", range_text, Ant_Value_FromNumber(range_size));
  }

  uint64_t range = (uint64_t)range_size;
  uint64_t limit = RANDOM_INT_MASK - (RANDOM_INT_MASK % range);
  uint64_t sample = 0;

  do {
    if (!random_int_sample(&sample)) return crypto_random_error(js);
  } while (sample >= limit);

  ant_value_t result = Ant_Value_FromNumber((double)(sample % range) + min);
  if (is_sync) return result;

  ant_value_t cb_args[2] = { Ant_Value_Undefined, result };
  queue_next_tick_with_args(js, callback, cb_args, 2);
  return Ant_Value_Undefined;
}
