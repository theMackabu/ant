#pragma once

#include "types.h"

__attribute__((cold, minsize)) void init_fs_module(ant_t *js);
__attribute__((cold, minsize)) ant_value_t fs_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t fs_promises_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t fs_constants_library(ant_t *js);

int has_pending_fs_ops(ant_t *js);
void cleanup_fs_module(ant_t *js);

ant_value_t fs_make_constants(ant_t *js);
ant_value_t Ant_FS_CoercePath(ant_t *js, ant_value_t arg);

ant_value_t fs_mk_errno_error(
  ant_t *js, int err_num,
  const char *syscall, const char *path, const char *dest
);
