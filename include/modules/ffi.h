#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
ant_value_t ffi_library(ant_t *js);
ant_value_t internal_ffi_library(ant_t *js);

ant_value_t ffi_library_close(ant_params_t);
ant_value_t ffi_library_define(ant_params_t);
ant_value_t ffi_library_call(ant_params_t);
ant_value_t ffi_pointer_address(ant_params_t);
ant_value_t ffi_pointer_is_null(ant_params_t);
ant_value_t ffi_pointer_read(ant_params_t);
ant_value_t ffi_pointer_write(ant_params_t);
ant_value_t ffi_pointer_offset(ant_params_t);
ant_value_t ffi_pointer_free(ant_params_t);
ant_value_t ffi_callback_address(ant_params_t);
ant_value_t ffi_callback_close(ant_params_t);
ant_value_t ffi_function_address(ant_params_t);
ant_value_t ffi_function_call(ant_params_t);

void ffi_library_finalize(ant_t *js, ant_object_t *obj);
void ffi_function_finalize(ant_t *js, ant_object_t *obj);
void ffi_pointer_finalize(ant_t *js, ant_object_t *obj);
void ffi_callback_finalize(ant_t *js, ant_object_t *obj);
