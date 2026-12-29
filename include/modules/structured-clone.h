#pragma once

#include "types.h"

typedef enum: uint8_t {
  CLONE_NONE,
  CLONE_OBJECT,
  CLONE_HOST_OBJECT,
  CLONE_ARRAY,
  CLONE_TYPED_ARRAY,
  CLONE_DATAVIEW,
  CLONE_BUFFER,
  CLONE_BOXED,
  CLONE_DATE,
  CLONE_REGEXP,
  CLONE_ERROR,
  CLONE_DOM_EXCEPTION,
  CLONE_MAP,
  CLONE_SET,
  CLONE_WASM_MODULE,
  CLONE_UNSUPPORTED,
  CLONE_STREAM,
  CLONE_PORT,
} clone_kind_t;

__attribute__((cold, minsize)) 
void init_structured_clone_module(ant_t *js);
ant_value_t js_structured_clone(ant_params_t);

clone_kind_t Ant_Clone_KindOf(ant_value_t value);
clone_kind_t Ant_Clone_CheckedKindOf(ant_t *js, ant_value_t value);

ant_value_t Ant_Clone_DescribeFailure(ant_t *js, ant_value_t value);
ant_value_t Ant_Clone_ThrowFailure(ant_t *js, ant_value_t value, clone_kind_t kind);
