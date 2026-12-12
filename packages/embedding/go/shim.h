#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ant/embed.h>

uintptr_t ant_go_thread(void);
uintptr_t ant_go_external_data(ant_value_t value);
ant_value_t ant_go_create_external(ant_t *js, uintptr_t data);
void ant_go_set_module_loader(ant_t *js, uintptr_t data);
void ant_go_set_uncaught_handler(ant_t *js, uintptr_t data);

ant_value_t ant_go_create_function(
  ant_t *js, const char *name, size_t name_len, uint32_t arity, uintptr_t data
);
