#pragma once

#include "value.h"

#define T_FLAG_FIND(t) (1u << (t))
#define T_MASK_HOLD ()
#define T_MASK_EXPAND(...) T_MASK_E1(T_MASK_E1(T_MASK_E1(T_MASK_E1(__VA_ARGS__))))
#define T_MASK_E1(...) T_MASK_E2(T_MASK_E2(T_MASK_E2(T_MASK_E2(__VA_ARGS__))))
#define T_MASK_E2(...) T_MASK_E3(T_MASK_E3(T_MASK_E3(T_MASK_E3(__VA_ARGS__))))
#define T_MASK_E3(...) __VA_ARGS__
#define T_MASK_STEP(a, ...) T_FLAG_FIND(a) __VA_OPT__(| T_MASK_AGAIN T_MASK_HOLD (__VA_ARGS__))
#define T_MASK_AGAIN() T_MASK_STEP
#define T_MASK(...) (T_MASK_EXPAND(T_MASK_STEP(__VA_ARGS__)))

static_assert(T_MASK(kTypeObject) == T_FLAG_FIND(kTypeObject));

#define is_non_numeric(v)    ((1u << vtype(v)) & T_NON_NUMERIC_MASK)
#define is_object_type(v)    ((1u << vtype(v)) & T_OBJECT_MASK)
#define is_special_object(v) ((1u << vtype(v)) & T_SPECIAL_OBJECT_MASK)
#define is_clone_identity(v) ((1u << vtype(v)) & T_CLONE_IDENTITY_MASK)

static constexpr uint32_t T_SPECIAL_OBJECT_MASK =
  T_MASK(kTypeObject, kTypeArray);

static constexpr uint32_t T_BOXABLE_PRIMITIVE_MASK =
  T_MASK(kTypeString, kTypeNumber, kTypeBool, kTypeBigInt, kTypeSymbol);

static constexpr uint32_t T_CLONE_IDENTITY_MASK =
  T_MASK(kTypeUndefined, kTypeNull, kTypeBool, kTypeNumber, kTypeBigInt, kTypeString);

static constexpr uint32_t T_NEEDS_PROTO_FALLBACK =
  T_MASK(kTypeFunction, kTypeArray, kTypePromise, kTypeGenerator);

static constexpr uint32_t T_OBJECT_MASK =
  T_MASK(kTypeObject, kTypeArray, kTypeFunction, kTypePromise, kTypeGenerator);

static constexpr uint32_t T_NON_NUMERIC_MASK =
  T_MASK(kTypeString, kTypeArray, kTypeFunction, kTypeBuiltin, kTypeObject, kTypeGenerator);
  
static constexpr uint32_t T_TYPEOF_OBJECT_MASK =
  T_MASK(kTypeNull, kTypeObject, kTypeArray, kTypePromise, kTypeGenerator);
  
static constexpr uint32_t T_LITERAL_PROTO_MASK =
  T_MASK(kTypeNull, kTypeObject, kTypeArray, kTypeFunction);

static_assert(
  T_NON_NUMERIC_MASK == (
    T_FLAG_FIND(kTypeString)   |
    T_FLAG_FIND(kTypeArray)    |
    T_FLAG_FIND(kTypeFunction) |
    T_FLAG_FIND(kTypeBuiltin)  |
    T_FLAG_FIND(kTypeObject)   |
    T_FLAG_FIND(kTypeGenerator)),
  "T_MASK variadic expansion"
);
