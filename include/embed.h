#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ant_isolate_t ant_t;
typedef uint64_t ant_value_t;
typedef uint32_t ant_embed_handle_t;

enum {
  ANT_EMBED_BARE = 1u << 0,
  ANT_EMBED_INTERRUPTIBLE = 1u << 1,
  ANT_EMBED_WEB = 1u << 2,
  // Failed operations return a retainable exception record instead of its value.
  ANT_EMBED_EXCEPTION_RECORDS = 1u << 3,
};

typedef struct ant_embed_options {
  uint32_t flags;
  int argc;
  char **argv;
  void *stack_base;
  size_t stack_limit;
  size_t heap_limit;
} ant_embed_options_t;

typedef enum ant_embed_type {
  ANT_EMBED_TYPE_UNDEFINED,
  ANT_EMBED_TYPE_NULL,
  ANT_EMBED_TYPE_BOOLEAN,
  ANT_EMBED_TYPE_NUMBER,
  ANT_EMBED_TYPE_BIGINT,
  ANT_EMBED_TYPE_STRING,
  ANT_EMBED_TYPE_SYMBOL,
  ANT_EMBED_TYPE_OBJECT,
  ANT_EMBED_TYPE_FUNCTION,
} ant_embed_type_t;

typedef enum ant_embed_error {
  ANT_EMBED_ERROR_GENERIC,
  ANT_EMBED_ERROR_TYPE,
  ANT_EMBED_ERROR_SYNTAX,
  ANT_EMBED_ERROR_REFERENCE,
  ANT_EMBED_ERROR_RANGE,
} ant_embed_error_t;

typedef struct ant_embed_stack_frame {
  const char *function_name;
  size_t function_name_len;
  const char *file_name;
  size_t file_name_len;
  // One-based lines and UTF-16 columns; zero means unavailable.
  uint32_t line;
  uint32_t column;
  bool is_constructor;
} ant_embed_stack_frame_t;

typedef struct ant_embed_diagnostics {
  const char *message;
  size_t message_len;
  ant_embed_stack_frame_t *frames;
  size_t frame_count;
  bool truncated;
} ant_embed_diagnostics_t;

typedef enum ant_embed_promise_state {
  ANT_EMBED_PROMISE_INVALID,
  ANT_EMBED_PROMISE_PENDING,
  ANT_EMBED_PROMISE_FULFILLED,
  ANT_EMBED_PROMISE_REJECTED,
} ant_embed_promise_state_t;

typedef struct ant_embed_call {
  ant_value_t this_value;
  ant_value_t new_target;
  const ant_value_t *args;
  size_t nargs;
  void *data;
} ant_embed_call_t;

typedef void (*ant_embed_finalize_fn)(void *data);
typedef bool (*ant_embed_function_fn)(ant_t *js, const ant_embed_call_t *call, ant_value_t *result);
typedef bool (*ant_embed_resolve_fn)(ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result);
typedef bool (*ant_embed_load_fn)(ant_t *js, const char *key, void *data, ant_value_t *result);
typedef void (*ant_embed_uncaught_fn)(ant_t *js, ant_value_t promise, ant_value_t reason, void *data);

const char *Ant_Embed_Version(void);

ant_t *Ant_Embed_Create(const ant_embed_options_t *options);
void Ant_Embed_Destroy(ant_t *js);
void Ant_Embed_SetStackBase(ant_t *js, void *stack_base);
void Ant_Embed_SetData(ant_t *js, void *data);
void *Ant_Embed_GetData(ant_t *js);
void Ant_Embed_CollectGarbage(ant_t *js);

void Ant_Embed_Interrupt(ant_t *js);
void Ant_Embed_ClearInterrupt(ant_t *js);
bool Ant_Embed_IsInterrupt(ant_value_t value);
bool Ant_Embed_IsHeapLimit(ant_t *js, ant_value_t value);
void Ant_Embed_SetUncaughtHandler(ant_t *js, ant_embed_uncaught_fn handler, void *data);

ant_value_t Ant_Embed_Undefined(void);
ant_value_t Ant_Embed_Null(void);
ant_value_t Ant_Embed_FromBoolean(bool value);
ant_value_t Ant_Embed_FromNumber(double value);
ant_value_t Ant_Embed_Global(ant_t *js);

ant_value_t Ant_Embed_CreateString(ant_t *js, const char *utf8, size_t len);
ant_value_t Ant_Embed_CreateObject(ant_t *js);
ant_value_t Ant_Embed_CreateArray(ant_t *js);
ant_value_t Ant_Embed_CreatePromise(ant_t *js);
ant_value_t Ant_Embed_CreateError(ant_t *js, ant_embed_error_t kind, const char *message, size_t len);
ant_value_t Ant_Embed_CreateExternal(ant_t *js, const void *tag, void *data, ant_embed_finalize_fn finalize);

ant_value_t Ant_Embed_CreateFunction(
  ant_t *js, const char *name, size_t name_len, uint32_t arity,
  ant_embed_function_fn fn, void *data, ant_embed_finalize_fn finalize
);

ant_embed_type_t Ant_Embed_TypeOf(ant_value_t value);
bool Ant_Embed_IsArray(ant_value_t value);
bool Ant_Embed_IsPromise(ant_value_t value);
bool Ant_Embed_IsError(ant_value_t value);
bool Ant_Embed_IsProxy(ant_value_t value);
bool Ant_Embed_StrictEquals(ant_t *js, ant_value_t left, ant_value_t right);

// Accept an exception record or an ordinary value. No JavaScript is executed.
ant_value_t Ant_Embed_ExceptionValue(ant_t *js, ant_value_t exception);
// Owned snapshot, independent of the isolate. At most 128 frames and 64 KiB of
// text. Returns NULL on allocation failure. Free with Ant_Embed_FreeDiagnostics.
ant_embed_diagnostics_t *Ant_Embed_CaptureDiagnostics(ant_t *js, ant_value_t exception);
void Ant_Embed_FreeDiagnostics(ant_embed_diagnostics_t *diagnostics);

bool Ant_Embed_ToBoolean(ant_t *js, ant_value_t value);
double Ant_Embed_AsNumber(ant_value_t value);
void *Ant_Embed_ExternalData(ant_value_t value, const void *tag);
const char *Ant_Embed_StringData(ant_t *js, ant_value_t value, size_t *len);

bool Ant_Embed_ToNumber(ant_t *js, ant_value_t value, double *number, ant_value_t *out);
bool Ant_Embed_ToString(ant_t *js, ant_value_t value, ant_value_t *out);
bool Ant_Embed_Inspect(ant_t *js, ant_value_t value, ant_value_t *out);

bool Ant_Embed_Get(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);
bool Ant_Embed_Set(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t value, ant_value_t *out);
bool Ant_Embed_Has(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);
bool Ant_Embed_Delete(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out);

bool Ant_Embed_GetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
bool Ant_Embed_SetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t value, ant_value_t *out);
bool Ant_Embed_HasValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
bool Ant_Embed_DeleteValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out);
bool Ant_Embed_GetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t *out);
bool Ant_Embed_SetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t value, ant_value_t *out);
bool Ant_Embed_Keys(ant_t *js, ant_value_t object, ant_value_t *out);

size_t Ant_Embed_ArrayLength(ant_t *js, ant_value_t array);
void Ant_Embed_ArrayPush(ant_t *js, ant_value_t array, ant_value_t value);

bool Ant_Embed_Eval(ant_t *js, const char *source, size_t len, ant_value_t *out);
bool Ant_Embed_EvalModule(ant_t *js, const char *name, size_t name_len, const char *source, size_t len, ant_value_t *out);
bool Ant_Embed_Import(ant_t *js, const char *specifier, size_t len, ant_value_t *out);
bool Ant_Embed_Construct(ant_t *js, ant_value_t constructor, const ant_value_t *args, size_t nargs, ant_value_t *out);

bool Ant_Embed_Call(
  ant_t *js, ant_value_t function, ant_value_t this_value,
  const ant_value_t *args, size_t nargs, ant_value_t *out
);

bool Ant_Embed_RegisterModule(ant_t *js, const char *specifier, size_t specifier_len, const char *source, size_t len);
void Ant_Embed_SetModuleLoader(ant_t *js, ant_embed_resolve_fn resolve, ant_embed_load_fn load, void *data);

void Ant_Embed_ResolvePromise(ant_t *js, ant_value_t promise, ant_value_t value);
void Ant_Embed_RejectPromise(ant_t *js, ant_value_t promise, ant_value_t value);
ant_embed_promise_state_t Ant_Embed_PromiseState(ant_t *js, ant_value_t promise, ant_value_t *out);
// A rejected promise's saved exception record, or its reason if none was saved.
// Pending, fulfilled and non-promise values return undefined.
ant_value_t Ant_Embed_PromiseException(ant_t *js, ant_value_t promise);
bool Ant_Embed_Await(ant_t *js, ant_value_t value, ant_value_t *out);

void Ant_Embed_RunMicrotasks(ant_t *js);
void Ant_Embed_RunLoop(ant_t *js);
bool Ant_Embed_Poll(ant_t *js);

ant_embed_handle_t Ant_Embed_Retain(ant_t *js, ant_value_t value);
ant_value_t Ant_Embed_HandleValue(ant_t *js, ant_embed_handle_t handle);
void Ant_Embed_Release(ant_t *js, ant_embed_handle_t handle);
