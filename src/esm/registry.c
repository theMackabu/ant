#include <compat.h> // IWYU pragma: keep

#include "ant.h"
#include "hash.h"
#include "utils.h"
#include "cli/pkg.h"
#include "reactor.h"
#include "runtime.h"
#include "internal.h"
#include "registry.h"
#include "bootstrap.h"
#include "esm/loader.h"
#include "loader_internal.h"
#include "modules/process.h"

#include <uv.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <yyjson.h>

#define REGISTRY_NPMRC_NPM                \
  "registry=https://registry.npmjs.org\n" \
  "@jsr:registry=https://npm.jsr.io\n"

#define REGISTRY_NPMRC_LAND                        \
  "registry=https://npm.ants.land\n"               \
  "fallback-registry=https://registry.npmjs.org\n" \
  "@jsr:registry=https://npm.jsr.io\n"

static constexpr int REGISTRY_SLOT_LIMIT = 8;
static constexpr size_t REGISTRY_NAME_MAX = 256;
static constexpr size_t REGISTRY_REQ_MAX = 128;

typedef struct {
  const char *scheme;
  size_t scheme_len;
  const char *slot;
  const char *npmrc;
  const char *mirror_scope;
} registry_source_t;

typedef struct {
  const registry_source_t *source;
  const char *subpath;
  bool versioned;
  char name[REGISTRY_NAME_MAX];
  char req[REGISTRY_REQ_MAX];
} registry_spec_t;

typedef enum {
  REGISTRY_SLOT_NONE,
  REGISTRY_SLOT_READY,
  REGISTRY_SLOT_STAGED,
} registry_slot_state_t;

typedef struct {
  char dir[PATH_MAX];
  yyjson_doc *original;
  bool added;
} registry_slot_t;

typedef struct {
  char root[PATH_MAX];
  yyjson_doc *project;
  bool owned;
} registry_scope_t;

static const registry_source_t registry_sources[] = {
  { "npm:", 4, "npm", REGISTRY_NPMRC_NPM, NULL },
  { "jsr:", 4, "npm", REGISTRY_NPMRC_NPM, "jsr" },
  { "ants.land:", 10, "land", REGISTRY_NPMRC_LAND, NULL },
  { "land:", 5, "land", REGISTRY_NPMRC_LAND, NULL },
};

static const registry_source_t *registry_source_of(const char *specifier) {
  if (!specifier) return NULL;
  for (size_t i = 0; i < sizeof(registry_sources) / sizeof(registry_sources[0]); i++) {
    const registry_source_t *source = &registry_sources[i];
    if (strncmp(specifier, source->scheme, source->scheme_len) == 0) return source;
  }
  return NULL;
}

bool esm_registry_specifier(const char *specifier) {
  return registry_source_of(specifier) != NULL;
}

static bool registry_name_part_valid(const char *part, size_t len) {
  if (len == 0 || part[0] == '.' || part[0] == '_') return false;
  for (size_t i = 0; i < len; i++) {
    char ch = part[i];
    bool ok =
      (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
      ch == '-' || ch == '_' || ch == '.' || ch == '~';
    if (!ok) return false;
  }
  return true;
}

static bool registry_req_valid(const char *req, size_t len) {
  if (len == 0 || len >= REGISTRY_REQ_MAX) return false;
  for (size_t i = 0; i < len; i++) {
    unsigned char ch = (unsigned char)req[i];
    if (ch < 0x20 || ch == ':' || ch == '\\' || ch == '"') return false;
  }
  return true;
}

static bool registry_parse(const char *specifier, registry_spec_t *out) {
  const registry_source_t *source = registry_source_of(specifier);
  if (!source) return false;

  const char *rest = specifier + source->scheme_len;
  if (rest[0] == '/') rest++;

  const char *scope = NULL;
  size_t scope_len = 0;
  const char *name = rest;

  if (rest[0] == '@') {
    const char *slash = strchr(rest, '/');
    if (!slash) return false;
    scope = rest + 1;
    scope_len = (size_t)(slash - scope);
    name = slash + 1;
  } else if (source->mirror_scope) return false;

  size_t name_len = strcspn(name, "@/");
  if (scope && !registry_name_part_valid(scope, scope_len)) return false;
  if (!registry_name_part_valid(name, name_len)) return false;

  int written = 0;
  if (source->mirror_scope) written = snprintf(
    out->name, sizeof(out->name), "@%s/%.*s__%.*s",
    source->mirror_scope, (int)scope_len, scope, (int)name_len, name
  );
  else if (scope) written = snprintf(
    out->name, sizeof(out->name), "@%.*s/%.*s",
    (int)scope_len, scope, (int)name_len, name
  );
  else written = snprintf(out->name, sizeof(out->name), "%.*s", (int)name_len, name);
  if (written < 0 || (size_t)written >= sizeof(out->name)) return false;

  const char *tail = name + name_len;
  out->versioned = tail[0] == '@';

  if (out->versioned) {
    const char *req = tail + 1;
    size_t req_len = strcspn(req, "/");
    if (!registry_req_valid(req, req_len)) return false;
    memcpy(out->req, req, req_len);
    out->req[req_len] = '\0';
    tail = req + req_len;
  } else strcpy(out->req, "latest");

  out->source = source;
  out->subpath = tail[0] == '/' && tail[1] != '\0' ? tail + 1 : NULL;
  return true;
}

static const char *registry_manifest_requirement(yyjson_doc *doc, const char *field, const char *name) {
  if (!doc) return NULL;
  yyjson_val *deps = yyjson_obj_get(yyjson_doc_get_root(doc), field);
  return yyjson_get_str(yyjson_obj_get(deps, name));
}

static bool registry_project_declares(yyjson_doc *doc, const char *name) {
  static const char *const fields[] = {
    "dependencies", "devDependencies", "optionalDependencies", "peerDependencies",
  };
  for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
    if (registry_manifest_requirement(doc, fields[i], name)) return true;
  return false;
}

static bool registry_manifest_write(const char *path, yyjson_doc *current, const char *name, const char *req) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  if (!doc) return false;

  yyjson_mut_val *root = current ? yyjson_val_mut_copy(doc, yyjson_doc_get_root(current)) : NULL;
  if (!yyjson_mut_is_obj(root)) root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);

  if (name) {
    yyjson_mut_val *deps = yyjson_mut_obj_get(root, "dependencies");
    if (!yyjson_mut_is_obj(deps)) {
      yyjson_mut_obj_remove_key(root, "dependencies");
      deps = yyjson_mut_obj_add_obj(doc, root, "dependencies");
    }
    yyjson_mut_obj_add_str(doc, deps, name, req);
  }

  char tmp[PATH_MAX];
  int written = snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)uv_os_getpid());
  bool ok = written > 0 && (size_t)written < sizeof(tmp) && yyjson_mut_write_file(tmp, doc, YYJSON_WRITE_PRETTY, NULL, NULL);
  yyjson_mut_doc_free(doc);

  if (!ok) return false;
  if (rename(tmp, path) == 0) return true;
  remove(tmp);
  return false;
}

static bool registry_file_write(const char *path, const char *text) {
  FILE *fp = fopen(path, "wb");
  if (!fp) return false;
  size_t len = strlen(text);
  bool ok = fwrite(text, 1, len, fp) == len;
  return fclose(fp) == 0 && ok;
}

static bool registry_installed(const char *dir, const char *name) {
  char path[PATH_MAX];
  int written = snprintf(path, sizeof(path), "%s/node_modules/%s/package.json", dir, name);
  if (written < 0 || (size_t)written >= sizeof(path)) return false;
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool registry_install(ant_t *js, const char *dir, const char *what) {
  ant_t *child = Ant_Create(&(ant_isolate_options_t){0});
  if (!child) return false;

  bool notify = uv_guess_handle(2) == UV_TTY;
  if (notify) {
    fprintf(stderr, "ant: installing %s", what);
    fflush(stderr);
  }

  Ant_Isolate_NestStack(js, child, __builtin_frame_address(0));
  ant_realm_t *outer = Ant_Isolate_Enter(child);

  const char *argv0 = js->runtime.argc > 0 && js->runtime.argv[0] ? js->runtime.argv[0] : "ant";
  char *args[] = { "--silent", "--dir", (char *)dir };

  pkg_argv_t pkg = pkg_command_argv(argv0, "install", 3, args, 0, NULL);
  char **env = process_env_snapshot(js);

  child->uncaught_nonfatal = true;
  ant_runtime_init(child, pkg.argc, pkg.argv, NULL);
  process_set_private_env(child, env);
  ant_bootstrap_modules(child);

  bool ok = !Ant_Exception_Pending(child) && pkg_run(child) == EXIT_SUCCESS;
  if (ok) js_run_event_loop(child);
  ok = process_run_exit_handlers(child, ok ? EXIT_SUCCESS : EXIT_FAILURE) == EXIT_SUCCESS;

  Ant_Destroy(child);
  Ant_Isolate_Exit(outer);

  for (char **it = env; it && *it; it++) free(*it);
  free(env);
  pkg_argv_free(&pkg);

  if (notify) {
    fputs("\r\x1b[2K", stderr);
    fflush(stderr);
  }

  return ok;
}

static bool registry_slot_manifest(const registry_slot_t *slot, char *path, size_t size) {
  int written = snprintf(path, size, "%s/package.json", slot->dir);
  return written > 0 && (size_t)written < size;
}

static bool registry_slot_add(registry_slot_t *slot, yyjson_doc *manifest, const registry_spec_t *spec) {
  if (ant_mkdir_p(slot->dir) != 0) return false;

  char path[PATH_MAX];
  int written = snprintf(path, sizeof(path), "%s/.npmrc", slot->dir);
  if (written < 0 || (size_t)written >= sizeof(path)) return false;
  if (!registry_file_write(path, spec->source->npmrc)) return false;

  return registry_slot_manifest(slot, path, sizeof(path)) && registry_manifest_write(path, manifest, spec->name, spec->req);
}

static registry_slot_state_t registry_slot_stage(const char *root, const registry_spec_t *spec, registry_slot_t *slot) {
  uint64_t scope = Ant_Hash_Stable(root, strlen(root));
  *slot = (registry_slot_t){0};

  for (int index = 0; index < REGISTRY_SLOT_LIMIT; index++) {
    char suffix[96];
    snprintf(suffix, sizeof(suffix), "imports/%016llx/%s%d", (unsigned long long)scope, spec->source->slot, index);
    if (ant_xdg_cache_path(slot->dir, sizeof(slot->dir) - sizeof("/package.json"), suffix) != 0) return REGISTRY_SLOT_NONE;

    char path[PATH_MAX];
    if (!registry_slot_manifest(slot, path, sizeof(path))) return REGISTRY_SLOT_NONE;

    yyjson_doc *manifest = yyjson_read_file(path, 0, NULL, NULL);
    const char *have = registry_manifest_requirement(manifest, "dependencies", spec->name);

    if (have && strcmp(have, spec->req) != 0) {
      yyjson_doc_free(manifest);
      continue;
    }

    if (have) {
      yyjson_doc_free(manifest);
      return registry_installed(slot->dir, spec->name) ? REGISTRY_SLOT_READY : REGISTRY_SLOT_STAGED;
    }

    if (!registry_slot_add(slot, manifest, spec)) {
      yyjson_doc_free(manifest);
      return REGISTRY_SLOT_NONE;
    }

    slot->original = manifest;
    slot->added = true;
    return REGISTRY_SLOT_STAGED;
  }

  return REGISTRY_SLOT_NONE;
}

static void registry_slot_settle(registry_slot_t *slot, bool installed) {
  char path[PATH_MAX];
  if (!installed && slot->added && registry_slot_manifest(slot, path, sizeof(path)))
    registry_manifest_write(path, slot->original, NULL, NULL);

  yyjson_doc_free(slot->original);
  slot->original = NULL;
}

static bool registry_slot_prepare(ant_t *js, const char *root, const registry_spec_t *spec, const char *specifier, registry_slot_t *slot) {
  registry_slot_state_t state = registry_slot_stage(root, spec, slot);
  if (state != REGISTRY_SLOT_STAGED) return state == REGISTRY_SLOT_READY;

  bool ok = registry_install(js, slot->dir, specifier) && registry_installed(slot->dir, spec->name);
  registry_slot_settle(slot, ok);
  return ok;
}

static bool registry_scope_open(ant_t *js, const char *base_path, registry_scope_t *scope) {
  char *start_dir = esm_get_base_dir(js, base_path);
  if (!start_dir) return false;

  scope->owned = false;
  scope->project = esm_find_nearest_package_json(js, start_dir, scope->root, sizeof(scope->root), false, &scope->owned);
  if (!scope->project) snprintf(scope->root, sizeof(scope->root), "%s", start_dir);

  free(start_dir);
  return true;
}

static void registry_scope_close(registry_scope_t *scope) {
  if (scope->owned) yyjson_doc_free(scope->project);
}

static bool registry_scope_local(const registry_scope_t *scope, const registry_spec_t *spec) {
  return !spec->versioned && scope->project && registry_project_declares(scope->project, spec->name);
}

void esm_registry_prepare(ant_t *js, const char *const *specifiers, size_t count, const char *base_path) {
  if (js_esm_bundle_active(js)) return;

  registry_scope_t scope;
  if (!registry_scope_open(js, base_path, &scope)) return;

  registry_slot_t *staged = NULL;
  size_t staged_count = 0, packages = 0;

  for (size_t i = 0; i < count; i++) {
    registry_spec_t spec;
    registry_slot_t slot;

    if (!registry_parse(specifiers[i], &spec) || registry_scope_local(&scope, &spec)) continue;
    if (registry_slot_stage(scope.root, &spec, &slot) != REGISTRY_SLOT_STAGED) continue;
    packages++;

    registry_slot_t *seen = NULL;
    for (size_t at = 0; at < staged_count && !seen; at++)
      if (strcmp(staged[at].dir, slot.dir) == 0) seen = &staged[at];

    if (seen && !seen->added && slot.added) *seen = slot;
    else if (seen) yyjson_doc_free(slot.original);
    else {
      registry_slot_t *grown = realloc(staged, (staged_count + 1) * sizeof(*staged));
      if (!grown) {
        registry_slot_settle(&slot, false);
        continue;
      }
      staged = grown;
      staged[staged_count++] = slot;
    }
  }

  char what[64];
  snprintf(what, sizeof(what), "%zu packages", packages);

  for (size_t i = 0; i < staged_count; i++)
    registry_slot_settle(&staged[i], registry_install(js, staged[i].dir, what));

  free(staged);
  registry_scope_close(&scope);
}

char *esm_registry_resolve(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  registry_spec_t spec;
  if (!registry_parse(specifier, &spec)) return NULL;

  char request[PATH_MAX];
  int written = spec.subpath
    ? snprintf(request, sizeof(request), "%s/%s", spec.name, spec.subpath)
    : snprintf(request, sizeof(request), "%s", spec.name);
  if (written < 0 || (size_t)written >= sizeof(request)) return NULL;

  registry_scope_t scope;
  if (!registry_scope_open(js, base_path, &scope)) return NULL;

  bool local = registry_scope_local(&scope, &spec);
  registry_scope_close(&scope);

  if (local) {
    char *resolved = esm_resolve_node_module_cond(js, request, base_path, prefer_require);
    if (resolved) return resolved;
  }

  registry_slot_t slot;
  if (js_esm_bundle_active(js) || !registry_slot_prepare(js, scope.root, &spec, specifier, &slot)) return NULL;

  strcat(slot.dir, "/package.json");
  return esm_resolve_node_module_cond(js, request, slot.dir, prefer_require);
}
