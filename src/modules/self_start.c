#include <compat.h> // IWYU pragma: keep

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hash.h"
#include "modules/self_start.h"
#include "../esm/loader_internal.h"

#ifdef _WIN32
#define environ _environ
#else
extern char **environ;
#endif

#define SELF_START_ENV "ANT_INTERNAL_STARTS"

static constexpr int SELF_START_LEVELS = 2;
static constexpr int64_t SELF_START_SECONDS = 10;
static constexpr size_t SELF_START_NAME = sizeof(SELF_START_ENV);

static char self_start_entry[96] = SELF_START_ENV "=";
static char *const self_start_value = self_start_entry + SELF_START_NAME;

static void take_env(const char *name, char *out, size_t size) {
  const char *value = getenv(name);
  if (!value) return;
  snprintf(out, size, "%s", value);
#ifdef _WIN32
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}

void Ant_SelfStart_TakeEnv(char *run_key, size_t size) {
  take_env(ANT_INTERNAL_RUN_ENV, run_key, size);
  take_env(SELF_START_ENV, self_start_value, sizeof(self_start_entry) - SELF_START_NAME);
}

char **Ant_SelfStart_ChildEnv(char **env) {
  if (!self_start_value[0]) return NULL;
  if (!env) env = environ;

  size_t count = 0, kept = 0;
  while (env[count]) count++;
  char **out = malloc((count + 2) * sizeof(*out));
  if (!out) return NULL;

  for (size_t i = 0; i < count; i++)
    if (strncmp(env[i], self_start_entry, SELF_START_NAME)) out[kept++] = env[i];
  out[kept++] = self_start_entry;
  out[kept] = NULL;
  return out;
}

bool Ant_SelfStart_EnterMain(const char *exe_path) {
  uint64_t program = ant_hash_bytes((const uint8_t *)exe_path, strlen(exe_path), 0, ant_hash_secret), previous = 0;
  int64_t now = (int64_t)time(NULL), started = 0;
  int level = 0;

  sscanf(self_start_value, "%" SCNx64 ".%d.%" SCNd64, &previous, &level, &started);
  if (previous != program || now - started >= SELF_START_SECONDS) level = 0;

  if (level > SELF_START_LEVELS) {
    fprintf(stderr,
      "ant: %s was stopped because it keeps starting itself\n"
      "In a compiled program process.execPath is the program itself, so starting it runs the main program again.\n"
      "To run another embedded file, use child_process.fork() or pass its path as the first argument.\n", exe_path);
    return false;
  }

  snprintf(
    self_start_value, sizeof(self_start_entry) - SELF_START_NAME,
    "%" PRIx64 ".%d.%" PRId64, program, level + 1, now
  );
  return true;
}

static const ant_bundle_module_t *self_start_module(const ant_bundle_t *bundle, const char *arg) {
  static const char shell_expanded[] = "//";
  const ant_bundle_module_t *module = ant_bundle_get(bundle, arg);
  
  if (!module && !strncmp(arg, shell_expanded, sizeof(shell_expanded) - 1)) {
    char key[4096];
    snprintf(key, sizeof(key), ANT_BUNDLE_KEY_PREFIX "%s", arg + sizeof(shell_expanded) - 1);
    module = ant_bundle_get(bundle, key);
  }
  
  return module && module->kind == ESM_MODULE_KIND_CODE ? module : NULL;
}

static bool self_start_option_takes_value(const char *arg) {
  static const char *const options[] = {
    "-r", "--require", "--import", "--preload", "-C", "--conditions", "--loader", "--experimental-loader",
  };
  for (size_t i = 0; i < sizeof(options) / sizeof(*options); i++)
    if (!strcmp(arg, options[i])) return true;
  return false;
}

const ant_bundle_module_t *Ant_SelfStart_TakeEntry(const ant_bundle_t *bundle, int *argc, char ***argv) {
  int at = 1;
  while (at < *argc && (*argv)[at][0] == '-') at += self_start_option_takes_value((*argv)[at]) ? 2 : 1;
  if (at >= *argc) return NULL;

  const ant_bundle_module_t *module = self_start_module(bundle, (*argv)[at]);
  if (!module) return NULL;
  
  *argc -= at;
  *argv += at;
  return module;
}
