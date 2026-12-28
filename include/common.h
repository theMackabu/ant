#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef countof
#define countof(array) (sizeof(array) / sizeof((array)[0]))
#endif

#if defined(__has_builtin) && __has_builtin(__builtin_stack_address)
#define ant_stack_address() ((uintptr_t)__builtin_stack_address())
#else
#define ant_stack_address() ((uintptr_t)__builtin_frame_address(0))
#endif

#define ANT_INTERNAL_SLOT_LIST(X) \
  X(SLOT_NONE)                    \
  X(SLOT_ASYNC)                   \
  X(SLOT_CODE)                    \
  X(SLOT_CODE_LEN)                \
  X(SLOT_CFUNC)                   \
  X(SLOT_CORO)                    \
  X(SLOT_PROTO)                   \
  X(SLOT_FUNC_PROTO)              \
  X(SLOT_ASYNC_PROTO)             \
  X(SLOT_GENERATOR_PROTO)         \
  X(SLOT_ASYNC_GENERATOR_PROTO)   \
  X(SLOT_AUX)                     \
  X(SLOT_TARGET_FUNC)             \
  X(SLOT_MODULE_CTX)              \
  X(SLOT_IMPORT_META)             \
  X(SLOT_MODULE_LOADING)          \
  X(SLOT_MODULE_LINKS)            \
  X(SLOT_MODULE_STARS)            \
  X(SLOT_MODULE_ORIGINS)          \
  X(SLOT_MODULE_PENDING)          \
  X(SLOT_MODULE_EVALUATION)       \
  X(SLOT_MAP)                     \
  X(SLOT_SET)                     \
  X(SLOT_PRIMITIVE)               \
  X(SLOT_PROXY_REF)               \
  X(SLOT_BRAND)                   \
  X(SLOT_PRIVATE_ELEMENTS)        \
  X(SLOT_DATA)                    \
  X(SLOT_EVENT_MAX_LISTENERS)     \
  X(SLOT_CTOR)                    \
  X(SLOT_FS_FLAGS)                \
  X(SLOT_DEFAULT)                 \
  X(SLOT_CONSOLE_STDOUT)          \
  X(SLOT_CONSOLE_STDERR)          \
  X(SLOT_CONSOLE_COUNTS)          \
  X(SLOT_CONSOLE_TIMERS)          \
  X(SLOT_CONSOLE_GROUP_INDENT)    \
  X(SLOT_CONSOLE_GROUP_LEVEL)     \
  X(SLOT_ERROR_BRAND)             \
  X(SLOT_ERR_TYPE)                \
  X(SLOT_OBSERVABLE_SUBSCRIBER)   \
  X(SLOT_SUBSCRIPTION_OBSERVER)   \
  X(SLOT_SUBSCRIPTION_CLEANUP)    \
  X(SLOT_ARGUMENTS_OBJECT)        \
  X(SLOT_ITER_STATE)              \
  X(SLOT_ENTRIES)                 \
  X(SLOT_SETTLED)                 \
  X(SLOT_NAPI_EXTERNAL_ID)        \
  X(SLOT_NAPI_WRAP_ID)            \
  X(SLOT_RS_PULL)                 \
  X(SLOT_RS_CANCEL)               \
  X(SLOT_RS_SIZE)                 \
  X(SLOT_RS_CLOSED)               \
  X(SLOT_WS_WRITE)                \
  X(SLOT_WS_CLOSE)                \
  X(SLOT_WS_ABORT)                \
  X(SLOT_WS_READY)                \
  X(SLOT_WS_SIGNAL)               \
  X(SLOT_HEADERS_GUARD)           \
  X(SLOT_REQUEST_HEADERS)         \
  X(SLOT_REQUEST_METHOD)          \
  X(SLOT_REQUEST_URL)             \
  X(SLOT_REQUEST_SIGNAL)          \
  X(SLOT_REQUEST_ABORT_REASON)    \
  X(SLOT_REQUEST_BODY_STREAM)     \
  X(SLOT_RESPONSE_HEADERS)        \
  X(SLOT_RESPONSE_BODY_STREAM)    \
  X(SLOT_PIPE_ABORT_LISTENER)     \
  X(SLOT_REGEXP_FLAGS_MASK)       \
  X(SLOT_REGEXP_FLAGS_STRING)     \
  X(SLOT_MATCHALL_RX)             \
  X(SLOT_MATCHALL_STR)            \
  X(SLOT_MATCHALL_STATE)          \
  X(SLOT_EVAL_ENV)                \
  X(SLOT_ERROR_STACK)             \
  X(SLOT_ERROR_STACK_TEXT)        \
  X(SLOT_VM_SANDBOX)              \
  X(SLOT_VM_CONTEXT)              \
  X(SLOT_VM_IMPORT)               \
  X(SLOT_VM_TERMINATION)          \
  X(SLOT_UNCLONEABLE)             \
  X(SLOT_ASYNC_CONTEXT)           \
  X(SLOT_TIMEOUT_CONTEXT)

#define ANT_DECLARE_INTERNAL_SLOT(name) name,
typedef enum {
  ANT_INTERNAL_SLOT_LIST(ANT_DECLARE_INTERNAL_SLOT)
  SLOT_MAX = 255
} internal_slot_t;
#undef ANT_DECLARE_INTERNAL_SLOT

typedef enum {
  BRAND_NONE = 0,
  BRAND_BLOB,
  BRAND_FILE,
  BRAND_HEADERS,
  BRAND_FORMDATA,
  BRAND_URLSEARCHPARAMS,
  BRAND_DATAVIEW,
  BRAND_REQUEST,
  BRAND_RESPONSE,
  BRAND_READABLE_STREAM,
  BRAND_READABLE_STREAM_READER,
  BRAND_READABLE_STREAM_CONTROLLER,
  BRAND_WRITABLE_STREAM,
  BRAND_WRITABLE_STREAM_WRITER,
  BRAND_WRITABLE_STREAM_CONTROLLER,
  BRAND_TRANSFORM_STREAM,
  BRAND_TRANSFORM_STREAM_CONTROLLER,
  BRAND_WASM_MODULE,
  BRAND_WASM_INSTANCE,
  BRAND_WASM_GLOBAL,
  BRAND_WASM_MEMORY,
  BRAND_WASM_TABLE,
  BRAND_WASM_TAG,
  BRAND_WASM_EXCEPTION,
  BRAND_DATE,
  BRAND_MODULE_NAMESPACE,
  BRAND_EVENTEMITTER,
  BRAND_EVENTTARGET,
  BRAND_DISPOSABLE_STACK,
  BRAND_ASYNC_DISPOSABLE_STACK,
  BRAND_TEMPLATE_OBJECT,
  BRAND_INTL_LISTFORMAT,
  BRAND_INTL_LOCALE,
  BRAND_INTL_NUMBERFORMAT,
  BRAND_INTL_PLURALRULES,
  BRAND_INTL_RELATIVETIMEFORMAT,
  BRAND_INTL_DATETIMEFORMAT,
  BRAND_INTL_COLLATOR,
  BRAND_INTL_SEGMENTER,
  BRAND_INTL_SEGMENTS,
  BRAND_INTL_SEGMENT_ITERATOR,
  BRAND_INTL_DISPLAYNAMES,
  BRAND_INTL_DURATIONFORMAT,
  BRAND_ASYNC_CONTEXT_VARIABLE,
  BRAND_ASYNC_CONTEXT_SNAPSHOT,
  BRAND_ASYNC_LOCAL_STORAGE,
  BRAND_ASYNC_RESOURCE
} object_brand_id_t;
