#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef ANT_WASM_EMBED

#if !defined(__wasm__)
#error "ANT_WASM_EMBED requires a WebAssembly target"
#endif

#define ANT_WASM_IMPORT(module_literal, name_literal) \
  __attribute__((import_module(module_literal), import_name(name_literal)))

ANT_WASM_IMPORT("ant", "now_ms")
double ant_wasm_now_ms(void);
bool ant_wasm_should_interrupt(ant_t *js);

#endif
