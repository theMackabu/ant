#include "internal.h"
#include "errors.h"
#include "bootstrap.h"
#include "runtime.h"
#include "esm/library.h"
#include "esm/loader.h"
#include "modules/microtasks.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *argv0[] = { "test-module-loader", NULL };

static ant_t *CreateBare(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  assert(ant_bootstrap_bare(js));
  return js;
}

static ant_t *CreateFull(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  ant_runtime_init(js, 1, argv0, NULL);
  ant_bootstrap_modules(js);
  assert(!Ant_Exception_Pending(js));
  return js;
}

static ant_value_t Eval(ant_t *js, const char *name, const char *source) {
  ant_value_t ns = Ant_Object_CreateBare(js);
  ant_value_t result = js_esm_eval_module_source(js, name, source, strlen(source), ns);
  process_microtasks(js);
  return is_err(result) ? result : ns;
}

static void Run(ant_t *js, const char *name, const char *source) {
  ant_value_t result = Eval(js, name, source);
  if (is_err(result)) fprintf(stderr, "%s: %s\n", name, js_str(js, result));
  assert(!is_err(result));
}

static void Fails(ant_t *js, const char *name, const char *source) {
  ant_value_t result = Eval(js, name, source);
  assert(is_err(result));
  Ant_Exception_Clear(js);
}

static bool GlobalIs(ant_t *js, const char *name, const char *expected) {
  ant_value_t value = js_get(js, js_glob(js), name);
  if (vtype(value) != kTypeString) return false;
  return strcmp(js_getstr(js, value, NULL), expected) == 0;
}

static double GlobalNumber(ant_t *js, const char *name) {
  ant_value_t value = js_get(js, js_glob(js), name);
  assert(vtype(value) == kTypeNumber);
  return Ant_Value_AsNumberUnchecked(value);
}

static ant_value_t HostLibrary(ant_t *js) {
  ant_value_t lib = Ant_Object_Create(js);
  js_set(js, lib, "answer", Ant_Value_FromNumber(42));
  return lib;
}

static void BareHasNoLoader(void) {
  ant_t *js = CreateBare();

  Fails(js, "user/static-builtin.mjs", "import fs from 'node:fs';");
  Fails(js, "user/static-bare-builtin.mjs", "import fs from 'fs';");
  Fails(js, "user/static-file.mjs", "import x from '" __FILE__ "';");
  Fails(js, "user/static-relative.mjs", "import x from './test_module_loader.c';");
  Fails(js, "user/static-json.mjs", "import x from '/etc/hosts.json' with { type: 'json' };");
  Fails(js, "user/static-data.mjs", "import x from 'data:text/javascript,export default 1';");
  Fails(js, "user/resolve.mjs", "import.meta.resolve('node:fs');");
  Fails(js, "user/resolve-file.mjs", "import.meta.resolve('" __FILE__ "');");

  Run(js, "user/dynamic.mjs",
    "globalThis.dyn = 'pending';"
    "import('node:fs').then(() => { globalThis.dyn = 'loaded'; }, e => { globalThis.dyn = String(e.code); });"
    "globalThis.dynFile = 'pending';"
    "import('" __FILE__ "').then(() => { globalThis.dynFile = 'loaded'; }, e => { globalThis.dynFile = String(e.code); });");
  process_microtasks(js);
  process_microtasks(js);
  assert(GlobalIs(js, "dyn", "ERR_UNKNOWN_BUILTIN_MODULE"));
  assert(GlobalIs(js, "dynFile", "ERR_MODULE_NOT_FOUND"));

  Fails(js, "user/require.cjs", "require('fs');");
  Fails(js, "user/require-file.cjs", "require('" __FILE__ "');");
  Fails(js, "user/require-resolve.cjs", "require.resolve('fs');");
  Run(js, "user/module-object.cjs",
    "globalThis.plain = Object.getPrototypeOf(module) === Object.prototype ? 'plain' : 'module';");
  assert(GlobalIs(js, "plain", "plain"));

  assert(Ant_Module_Register(js, "host:native", HostLibrary));
  Run(js, "user/host.mjs", "import native from 'host:native'; globalThis.answer = native.answer;");
  assert(GlobalNumber(js, "answer") == 42);

  ant_value_t decoder = js_esm_import_sync_cstr(js, "node:string_decoder", 19);
  assert(!is_err(decoder) && is_object_type(decoder));
  assert(vtype(js_get(js, decoder, "StringDecoder")) == kTypeFunction);

  Fails(js, "user/after-builtin.mjs", "import { StringDecoder } from 'node:string_decoder';");
  Fails(js, "user/after-builtin.cjs", "require('node:string_decoder');");

  Ant_Destroy(js);
  puts("PASS a bare isolate resolves no builtins, files or URLs for untrusted code");
}

static int resolves;
static int loads;
static char last_referrer[256];

static ant_value_t Resolve(ant_t *js, const char *specifier, const char *referrer, void *data) {
  assert(data == &loads);
  resolves++;
  snprintf(last_referrer, sizeof(last_referrer), "%s", referrer ? referrer : "");

  if (strcmp(specifier, "missing") == 0) return Ant_Value_Undefined;
  if (strcmp(specifier, "broken") == 0) return js_mkerr(js, "resolve refused");
  if (strcmp(specifier, "node:fs") == 0) return js_mkstr(js, "app:fs-shim", 11);
  if (strcmp(specifier, "node:path") == 0) return js_mkstr(js, "app:path", 8);
  if (strcmp(specifier, "taken") == 0) return js_mkstr(js, "node:path", 9);
  if (strcmp(specifier, "node:os") == 0) return js_mkstr(js, "app:refused", 11);
  if (strcmp(specifier, "./b") == 0) return js_mkstr(js, "app:b", 5);

  return js_mkstr(js, specifier, strlen(specifier));
}

static ant_value_t Load(ant_t *js, const char *key, void *data) {
  assert(data == &loads);
  loads++;

  if (strcmp(key, "app:a") == 0) {
    static const char source[] = "import { b } from './b'; export const a = b + 1; export default 'a';";
    return js_mkstr(js, source, sizeof(source) - 1);
  }

  if (strcmp(key, "app:b") == 0) {
    static const char source[] = "export const b = 10;";
    return js_mkstr(js, source, sizeof(source) - 1);
  }

  if (strcmp(key, "app:fs-shim") == 0) {
    ant_value_t exports = Ant_Object_Create(js);
    js_set(js, exports, "shim", Ant_Value_True);
    return exports;
  }

  if (strcmp(key, "app:path") == 0) return Ant_Module_ImportBuiltin(js, "node:path");

  if (strcmp(key, "app:cjs") == 0) {
    static const char source[] = "module.exports = { viaRequire: require('app:a').a };";
    return js_mkstr(js, source, sizeof(source) - 1);
  }

  if (strcmp(key, "app:number") == 0) return Ant_Value_FromNumber(1);
  return js_mkerr(js, "load refused");
}

static const ant_module_loader_t loader = { .resolve = Resolve, .load = Load, .data = &loads };

static void HostLoader(ant_t *js, bool builtins) {
  resolves = loads = 0;
  Ant_Module_SetLoader(js, &loader);

  Run(js, "user/main.mjs",
    "import def, { a } from 'app:a';"
    "import { b } from 'app:b';"
    "import fs from 'node:fs';"
    "globalThis.sum = a + b;"
    "globalThis.def = def;"
    "globalThis.shim = fs.shim === true ? 'shim' : 'real';");

  assert(GlobalNumber(js, "sum") == 21);
  assert(GlobalIs(js, "def", "a"));
  assert(GlobalIs(js, "shim", "shim"));
  assert(loads == 3);

  if (builtins) {
    Run(js, "user/builtin.mjs", "import path from 'node:path'; globalThis.joined = path.posix.join('x', 'y');");
    assert(GlobalIs(js, "joined", "x/y"));
    Fails(js, "user/spoof.cjs", "module.filename = 'node:path'; module.id = 'node:path'; require('node:os');");
    Fails(js, "user/spoof-paths.cjs", "require.resolve('node:os', { paths: ['node:path'] }); require('node:os');");
    Fails(js, "user/reach.mjs", "import os from 'node:os';");
    Fails(js, "node:path", "import os from 'node:os';");
    Run(js, "user/builtin-dynamic.mjs",
      "globalThis.dynOs = 'pending';"
      "import('node:os').then(() => { globalThis.dynOs = 'loaded'; }, () => { globalThis.dynOs = 'refused'; });");
    process_microtasks(js);
    process_microtasks(js);
    assert(GlobalIs(js, "dynOs", "refused"));
    loads = 3;
  }

  Run(js, "user/again.mjs", "import { a } from 'app:a'; globalThis.again = a;");
  assert(GlobalNumber(js, "again") == 11);
  assert(loads == 3);
  assert(strcmp(last_referrer, "user/again.mjs") == 0);

  Run(js, "user/dynamic.mjs",
    "globalThis.dynA = 0;"
    "import('app:a').then(ns => { globalThis.dynA = ns.a; });"
    "globalThis.dynMissing = 'pending';"
    "import('missing').then(() => { globalThis.dynMissing = 'loaded'; }, e => { globalThis.dynMissing = String(e.code); });"
    "globalThis.resolved = import.meta.resolve('./b');");

  process_microtasks(js);
  process_microtasks(js);
  assert(GlobalNumber(js, "dynA") == 11);
  assert(GlobalIs(js, "dynMissing", "ERR_MODULE_NOT_FOUND"));
  assert(GlobalIs(js, "resolved", "app:b"));
  assert(loads == 3);

  Run(js, "user/require.cjs", "globalThis.required = require('app:cjs').viaRequire;");
  assert(GlobalNumber(js, "required") == 11);

  Fails(js, "user/missing.mjs", "import x from 'missing';");
  Fails(js, "user/broken.mjs", "import x from 'broken';");
  Fails(js, "user/refused.mjs", "import x from 'app:refused';");
  Fails(js, "user/number.mjs", "import x from 'app:number';");
  if (builtins) Fails(js, "user/taken.mjs", "import x from 'taken';");
  Fails(js, "user/file.mjs", "import x from '" __FILE__ "';");

  Ant_Module_SetLoader(js, NULL);
  Fails(js, "user/cleared.mjs", "import { a } from 'app:a';");
}

int main(void) {
  BareHasNoLoader();

  ant_t *bare = CreateBare();
  HostLoader(bare, false);
  Ant_Destroy(bare);
  puts("PASS a host loader is the only resolver in a bare isolate");

  ant_t *full = CreateFull();
  ant_value_t name = js_mkstr(full, __FILE__, strlen(__FILE__));
  assert(vtype(js_esm_resolve_specifier(full, name, NULL)) == kTypeString);
  HostLoader(full, true);
  Ant_Destroy(full);
  puts("PASS a host loader replaces the default loader in a full isolate");

  return 0;
}
