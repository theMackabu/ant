#include <compat.h> // IWYU pragma: keep

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <uv.h>
#include <crprintf.h>

#include "ant.h"
#include "crash.h"
#include "errors.h"
#include "bootstrap.h"
#include "internal.h"
#include "reactor.h"
#include "runtime.h"
#include "utils.h"
#include "vfs_bundle.h"

#include "silver/vm.h"
#include "cli/preload.h"
#include "cli/version.h"
#include "esm/loader.h"

#include "modules/server.h"
#include "modules/ipc.h"
#include "modules/process.h"
#include "modules/self_start.h"

static int run_bundle_entry(ant_t *js, const ant_bundle_module_t *entry) {
  const char *key = entry->key;
  const char *slash = strrchr(key, '/');
  
  if (slash && slash != key) {
    js_set_global_builtin(js, "__dirname", js_mkstr(js, key, (size_t)(slash - key)));
  } else js_set_global_builtin(js, "__dirname", Ant_Value_Undefined);
  js_set_global_builtin(js, "__filename", js_mkstr(js, key, strlen(key)));

  const char *stable_key = intern_string(js, key, strlen(key));
  if (!stable_key) stable_key = key;

  js_set_filename(js, stable_key);
  js_setup_import_meta(js, stable_key);

  ant_value_t ns = js_esm_import_sync_cstr(js, key, strlen(key));
  if (print_uncaught_throw(js)) return EXIT_FAILURE;

  if (vtype(ns) == kTypeError) {
    fprintf(stderr, "%s\n", js_str(js, ns));
    return EXIT_FAILURE;
  }

  ant_value_t default_export = js_get(js, ns, "default");
  return Ant_Server_MaybeStartFromExport(js, default_export);
}

static int run_env_preloads(ant_t *js) {
  int count = 0;
  char **opts = ant_options_split(getenv(ANT_OPTIONS_ENV), &count);
  if (!opts) return EXIT_SUCCESS;

  const char **files = try_oom(sizeof(char *) * (size_t)count);
  int n = 0;

  for (int i = 0; i < count; i++) {
    const char *arg = opts[i];
    if (strncmp(arg, "--preload=", 10) == 0) files[n++] = arg + 10;
    else if ((strcmp(arg, "--preload") == 0 || strcmp(arg, "-r") == 0) && i + 1 < count) files[n++] = opts[++i];
  }

  int code = ant_preload_run(js, files, n);
  free(files);
  free(opts);
  
  return code;
}

static int ant_runtime_main(int argc, char *argv[]) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  bool internal_crash_report_mode = ant_crash_is_internal_report(argc, argv);

  if (internal_crash_report_mode) argc = 1;
  if (!internal_crash_report_mode && !getenv("ANT_NO_CRASH_HANDLER")) ant_crash_init(argc, argv);

  char run_key[4096] = {0};
  Ant_SelfStart_TakeEnv(run_key, sizeof(run_key));

  #ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);
  #endif

  crprintf_var("version", ANT_VERSION);
  crprintf_var("fatal", "<bold+red>FATAL</bold>");
  crprintf_var("error", "<red>Error</red>");
  crprintf_var("warn", "<yellow>Warning</yellow>");

  if (!run_key[0] && argc > 1) {
    if (strcmp(argv[1], "--ant-version-raw") == 0) {
      fputs(ANT_VERSION "\n", stdout);
      return EXIT_SUCCESS;
    }
    if (strcmp(argv[1], "--ant-version-channel") == 0) {
      puts(ant_version_channel());
      return EXIT_SUCCESS;
    }
    if (strcmp(argv[1], "--ant-version") == 0) return ant_version_print();
  }

  static char exe_path[4096];
  if (ant_get_exe_path(exe_path, sizeof(exe_path), argc, argv) != 0) {
    fprintf(stderr, "ant-runtime: unable to determine executable path\n");
    return EXIT_FAILURE;
  }

  const char *debug_env = getenv("ANT_DEBUG");
  bool bypass_abi = debug_env && strstr(debug_env, "compile:bypass-abi");
  if (bypass_abi) fprintf(stderr, "ant-runtime: compile:bypass-abi active; skipping revision check\n");

  ant_bundle_t bundle;
  ant_bundle_status_t status = ant_bundle_open(exe_path, bypass_abi ? NULL : ANT_GIT_LONGHASH, &bundle);

  if (status == ANT_BUNDLE_ERR_NO_TRAILER) {
    fprintf(stderr,
      "ant-runtime: no embedded program found.\n"
      "This binary is a runtime stub; standalone executables are produced with `ant compile <entry>`.\n");
    return EXIT_FAILURE;
  }
  
  if (status == ANT_BUNDLE_ERR_ABI) {
    fprintf(stderr,
      "ant-runtime: %s\n  runtime revision: %s\n  program revision: %s\nRecompile with a matching ant (`ant compile <entry>`).\n",
      ant_bundle_status_str(status), ANT_GIT_LONGHASH, bundle.abi_hash);
    return EXIT_FAILURE;
  }
  
  if (status != ANT_BUNDLE_OK) {
    fprintf(stderr, "ant-runtime: %s (%s)\n", ant_bundle_status_str(status), exe_path);
    return EXIT_FAILURE;
  }

  char materialize_error[512];
  if (ant_bundle_materialize(&bundle, materialize_error, sizeof(materialize_error)) != 0) {
    fprintf(stderr, "ant-runtime: %s\n", materialize_error);
    ant_bundle_close(&bundle);
    return EXIT_FAILURE;
  }

  const ant_bundle_module_t *entry_mod;
  if (run_key[0]) {
    entry_mod = ant_bundle_get(&bundle, run_key);
    if (!entry_mod) {
      fprintf(stderr, "ant-runtime: module %s is not embedded in this executable\n", run_key);
      ant_bundle_close(&bundle);
      return EXIT_FAILURE;
    }
  } else if (!(entry_mod = Ant_SelfStart_TakeEntry(&bundle, &argc, &argv))) {
    if (!internal_crash_report_mode && !Ant_SelfStart_EnterMain(exe_path)) {
      ant_bundle_close(&bundle);
      return EXIT_FAILURE;
    }
    entry_mod = ant_bundle_entry(&bundle);
  }

  int user_argc = argc > 1 ? argc - 1 : 0;
  int proc_argc = 2 + user_argc;
  
  char **proc_argv = try_oom(sizeof(char *) * (size_t)(proc_argc + 1));
  proc_argv[0] = exe_path;
  proc_argv[1] = (char *)entry_mod->key;
  
  for (int i = 0; i < user_argc; i++) proc_argv[2 + i] = argv[1 + i];
  proc_argv[proc_argc] = NULL;

  ant_t *js;
  volatile char stack_base;

  ant_isolate_options_t options = {
    .loop = uv_default_loop(),
    .stack_base = (void *)&stack_base,
    .stack_limit = os_thread_stack_size() * 3 / 4,
  };

  if (!(js = Ant_Create(&options))) {
    fprintf(stderr, "ant-runtime: failed to allocate runtime\n");
    free(proc_argv);
    ant_bundle_close(&bundle);
    return EXIT_FAILURE;
  }

  ant_runtime_init(js, proc_argc, proc_argv, NULL);
  ant_bootstrap_modules(js);

  if (!js_esm_bundle_activate(js, &bundle)) {
    fprintf(stderr, "ant-runtime: failed to load embedded program\n");
    Ant_Destroy(js);
    ant_bundle_close(&bundle);
    free(proc_argv);
    return EXIT_FAILURE;
  }

  Ant_IPC_AdoptParentChannel(js);

  int js_result;
  if (internal_crash_report_mode) js_result = ant_crash_run_internal_report(js);
  else {
    js_result = run_env_preloads(js);
    
    if (js_result == EXIT_SUCCESS) {
      js_result = run_bundle_entry(js, entry_mod);
      js_run_event_loop(js);
    }
    
    js_result = process_run_exit_handlers(js, js_result);
  }

  js->process_exiting = true;
  Ant_Destroy(js);
  
  ant_bundle_close(&bundle);
  free(proc_argv);

  return js_result;
}

int main(int argc, char *argv[]) {
  return os_run_main(ant_runtime_main, argc, argv);
}
