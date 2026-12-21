#include <wasi/api.h>
#include "types.h"
#include "wasm_embed.h"

ANT_WASM_IMPORT("ant", "wall_ms")
double ant_wall_ms(void);

ANT_WASM_IMPORT("ant", "output")
void ant_output(__wasi_fd_t fd, const uint8_t *buf, size_t length);

__wasi_errno_t __wrap___wasi_clock_time_get(__wasi_clockid_t id, __wasi_timestamp_t precision, __wasi_timestamp_t *time) {
  double ms = id == __WASI_CLOCKID_REALTIME ? ant_wall_ms() : ant_wasm_now_ms();
  *time = (__wasi_timestamp_t)(ms * 1000000.0 + 0.5);
  return 0;
}

__wasi_errno_t __wrap___wasi_environ_sizes_get(size_t *count, size_t *size) {
  *count = *size = 0;
  return 0;
}

__wasi_errno_t __wrap___wasi_environ_get(uint8_t **env, uint8_t *buf) { return 0; }
__wasi_errno_t __wrap___wasi_fd_close(__wasi_fd_t fd) { return __WASI_ERRNO_BADF; }
__wasi_errno_t __wrap___wasi_fd_prestat_get(__wasi_fd_t fd, __wasi_prestat_t *out) { return __WASI_ERRNO_BADF; }
__wasi_errno_t __wrap___wasi_fd_prestat_dir_name(__wasi_fd_t fd, uint8_t *path, size_t size) { return __WASI_ERRNO_BADF; }

__wasi_errno_t __wrap___wasi_fd_seek(__wasi_fd_t fd, __wasi_filedelta_t offset, __wasi_whence_t whence, __wasi_filesize_t *out) {
  return __WASI_ERRNO_SPIPE;
}

__wasi_errno_t __wrap___wasi_fd_fdstat_get(__wasi_fd_t fd, __wasi_fdstat_t *out) {
  if (fd != 1 && fd != 2) return __WASI_ERRNO_BADF;
  *out = (__wasi_fdstat_t){ .fs_rights_base = __WASI_RIGHTS_FD_WRITE };
  return 0;
}

__wasi_errno_t __wrap___wasi_fd_write(__wasi_fd_t fd, const __wasi_ciovec_t *vec, size_t n, size_t *written) {
  if (fd != 1 && fd != 2) return __WASI_ERRNO_BADF;
  *written = 0;
  for (size_t i = 0; i < n; i++) {
    ant_output(fd, vec[i].buf, vec[i].buf_len);
    *written += vec[i].buf_len;
  }
  return 0;
}
