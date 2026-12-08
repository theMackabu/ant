#include "ant.h"
#include "bootstrap.h"
#include "internal.h"
#include "../src/esm/loader_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
  volatile char anchor;
  ant_t *js = Ant_Create(NULL);
  assert(js);
  js_setstackbase(js, (void *)&anchor);
  js_setstacklimit(js, 1024 * 1024);
  assert(ant_bootstrap_bare(js));

  char path[] = "ant-reader-XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0);
  const char source[] = "export default 37;";
  assert(write(fd, source, sizeof(source) - 1) == sizeof(source) - 1);
  assert(close(fd) == 0);
  esm_file_data_t data = {0};
  assert(!is_err(esm_read_file(js, path, "module", &data)));
  assert(data.size == sizeof(source) - 1);
  assert(memcmp(data.data, source, sizeof(source)) == 0);
  free(data.data);
  assert(unlink(path) == 0);

  int descriptors[2];
  assert(pipe(descriptors) == 0);
  assert(write(descriptors[1], source, sizeof(source) - 1) == sizeof(source) - 1);
  assert(close(descriptors[1]) == 0);
  char pipe_path[64];
  snprintf(pipe_path, sizeof(pipe_path), "/dev/fd/%d", descriptors[0]);
  data = (esm_file_data_t){0};
  assert(is_err(esm_read_file(js, pipe_path, "module", &data)));
  assert(!data.data && data.size == 0);
  assert(close(descriptors[0]) == 0);
  Ant_Destroy(js);
  return 0;
}
