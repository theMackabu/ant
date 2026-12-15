#pragma once

#include "types.h"
#include <stdint.h>

typedef struct ant_cfunc_record {
  ant_cfunc_meta_t meta;
  ant_realm_t *realm;
} ant_cfunc_record_t;

extern _Thread_local ant_realm_t *ant_cfunc_intern_realm;

static inline ant_realm_t *ant_cfunc_meta_realm(const ant_cfunc_meta_t *meta) {
  return ((const ant_cfunc_record_t *)meta)->realm;
}

void ant_cfunc_release_realm(ant_realm_t *realm);
void ant_cfunc_records_destroy(ant_t *js);

const ant_cfunc_meta_t *ant_cfunc_meta_intern(const ant_cfunc_meta_t *meta);
const ant_cfunc_meta_t *ant_cfunc_meta_source(const ant_cfunc_meta_t *stored);
const ant_cfunc_meta_t *ant_cfunc_meta_derive(ant_t *js, const ant_cfunc_meta_t *base, const ant_cfunc_meta_t *meta);
const ant_cfunc_meta_t *ant_cfunc_meta_for_entrypoint(ant_cfunc_t fn);

uint64_t ant_external_handle_intern(void *ptr);
void *ant_external_handle_get(uint64_t handle);
