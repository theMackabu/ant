#include "internal.h"
#include "errors.h"
#include "bootstrap.h"
#include "runtime.h"
#include "esm/library.h"
#include "esm/loader.h"
#include "esm/builtin_bundle.h"
#include "modules/microtasks.h"
#ifndef _WIN32
#include "silver/call.h"
#include "fixtures/foreign-frames/frame_pointer.h"
#endif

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

static const char *FixturePath(void) {
  static char path[1024];
  const char *slash = strrchr(__FILE__, '/');
  snprintf(path, sizeof(path), "%.*s/fixtures/module_loader_probe.mjs", (int)(slash - __FILE__), __FILE__);
  return path;
}

static const char *FixtureSource(const char *format) {
  static char source[2048];
  snprintf(source, sizeof(source), format, FixturePath());
  return source;
}

static bool HostFileRan(ant_t *js) {
  return js_get(js, js_glob(js), "hostFileRan") == Ant_Value_True;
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
  Fails(js, "user/static-file.mjs", FixtureSource("import x from '%s';"));
  Fails(js, "user/static-file-url.mjs", FixtureSource("import x from 'file://%s';"));
  Fails(js, "user/static-relative.mjs", "import x from './test_module_loader.c';");
  Fails(js, "user/static-json.mjs", "import x from '/etc/hosts.json' with { type: 'json' };");
  Fails(js, "user/static-data.mjs", "import x from 'data:text/javascript,export default 1';");
  Fails(js, "user/resolve.mjs", "import.meta.resolve('node:fs');");
  Fails(js, "user/resolve-file.mjs", FixtureSource("import.meta.resolve('%s');"));

  js_set(js, js_glob(js), "fixture", js_mkstr(js, FixturePath(), strlen(FixturePath())));
  Run(js, "user/dynamic.mjs",
    "globalThis.dyn = 'pending';"
    "import('node:fs').then(() => { globalThis.dyn = 'loaded'; }, e => { globalThis.dyn = String(e.code); });"
    "globalThis.dynFile = 'pending';"
    "import(globalThis.fixture).then(() => { globalThis.dynFile = 'loaded'; }, e => { globalThis.dynFile = String(e.code); });");
  process_microtasks(js);
  process_microtasks(js);
  assert(GlobalIs(js, "dyn", "ERR_UNKNOWN_BUILTIN_MODULE"));
  assert(GlobalIs(js, "dynFile", "ERR_MODULE_NOT_FOUND"));

  Fails(js, "user/require.cjs", "require('fs');");
  Fails(js, "user/require-file.cjs", FixtureSource("require('%s');"));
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

  assert(!HostFileRan(js));
  Ant_Destroy(js);
  puts("PASS a bare isolate resolves no builtins, files or URLs for untrusted code");
}

static int resolves;
static int loads;
static char last_referrer[256];

#ifndef _WIN32
static void CaptureStack(void *data) {
  ant_t *js = data;
  ant_value_t callback = js_get(js, js_glob(js), "captureStack");
  ant_value_t result = sv_call_value(js, callback, Ant_Value_Undefined, NULL, 0);
  assert(!is_err(result));
}

static ant_value_t CaptureModule(ant_t *js) {
  call_with_frame_pointer(CaptureStack, js, 0);
  return Ant_Object_Create(js);
}
#endif

static ant_value_t Resolve(ant_t *js, const char *specifier, const char *referrer, void *data) {
  assert(data == &loads);
  resolves++;
  snprintf(last_referrer, sizeof(last_referrer), "%s", referrer ? referrer : "");

#ifndef _WIN32
  if (strcmp(specifier, "app:frames") == 0) call_with_frame_pointer(CaptureStack, js, 0);
#endif

  if (strcmp(specifier, "missing") == 0) return Ant_Value_Undefined;
  if (strcmp(specifier, "broken") == 0) return js_mkerr(js, "resolve refused");
  if (strcmp(specifier, "node:fs") == 0) return js_mkstr(js, "app:fs-shim", 11);
  if (strcmp(specifier, "node:path") == 0) return js_mkstr(js, "app:path", 8);
  if (strcmp(specifier, "taken") == 0) return js_mkstr(js, "node:path", 9);
  if (strcmp(specifier, "squat") == 0) return js_mkstr(js, "node:querystring", 16);
  if (strcmp(specifier, "node:os") == 0) return js_mkstr(js, "app:refused", 11);
  if (strcmp(specifier, "./b") == 0) return js_mkstr(js, "app:b", 5);

  return js_mkstr(js, specifier, strlen(specifier));
}

static ant_value_t Load(ant_t *js, const char *key, void *data) {
  assert(data == &loads);
  loads++;

#ifndef _WIN32
  if (strcmp(key, "app:frames") == 0) return CaptureModule(js);
#endif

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

  if (strcmp(key, "app:reach") == 0) {
    static const char source[] = "import cp from 'node:child_process'; export default typeof cp;";
    return js_mkstr(js, source, sizeof(source) - 1);
  }

  if (strcmp(key, "app:number") == 0) return Ant_Value_FromNumber(1);
  return js_mkerr(js, "load refused");
}

static const ant_module_loader_t loader = { .resolve = Resolve, .load = Load, .data = &loads };

static void HostLoader(ant_t *js) {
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

  {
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

  const ant_library_entry_t *child_process = ant_library_find("node:child_process", 18, NULL);
  bool preloaded = vtype(ant_library_loaded_namespace(js, child_process)) != kTypeUndefined;
  Fails(js, "user/reach-static.mjs", "import x from 'app:reach';");
  assert(preloaded || vtype(ant_library_loaded_namespace(js, child_process)) == kTypeUndefined);

  Fails(js, "user/broken.mjs", "import x from 'broken';");
  Fails(js, "user/refused.mjs", "import x from 'app:refused';");
  Fails(js, "user/number.mjs", "import x from 'app:number';");
  Fails(js, "user/taken.mjs", "import x from 'taken';");

  Fails(js, "user/squat.mjs", "import { squatted } from 'squat';");
  Fails(js, "ant:internal/user", "export default 1;");
  Fails(js, "user/file.mjs", FixtureSource("import x from '%s';"));
  assert(!HostFileRan(js));

#ifndef _WIN32
  assert(Ant_Module_Register(js, "host:frames", CaptureModule));
  Run(js, "user/frames.cjs",
    "const stacks = [];"
    "globalThis.captureStack = () => { stacks.push(new Error().stack); };"
    "function inner(key) { require(key); return 1; }"
    "function outer(key) { return inner(key) + 1; }"
    "for (let i = 0; i < 6000; i++) outer('app:b');"
    "outer('app:frames'); outer('host:frames');"
    "globalThis.framesOK = stacks.length === 3 && stacks.every(s => s.includes('at inner (') && s.includes('at outer ('));");
  assert(js_get(js, js_glob(js), "framesOK") == Ant_Value_True);
#endif

  Ant_Module_SetLoader(js, NULL);
  Fails(js, "user/cleared.mjs", "import { a } from 'app:a';");
}

static ant_t *probe;

static void LoadsInBare(const char *name, void *data) {
  char specifier[128];
  snprintf(specifier, sizeof(specifier), esm_has_builtin_scheme(name) ? "%s" : "node:%s", name);

  ant_value_t ns = Ant_Module_ImportBuiltin(probe, specifier);
  if (strcmp(name, "process") == 0) {
    assert(is_err(ns));
    Ant_Exception_Clear(probe);
    return;
  }

  if (is_err(ns)) fprintf(stderr, "%s: %s\n", specifier, js_str(probe, ns));
  assert(!is_err(ns) && is_object_type(ns));
  (*(int *)data)++;
}

static ant_value_t BuiltinResolve(ant_t *js, const char *specifier, const char *referrer, void *data) {
  if (strncmp(specifier, "node:", 5) == 0) return Ant_Module_ImportBuiltin(js, specifier);
  return Ant_Value_Undefined;
}

static ant_value_t BuiltinLoad(ant_t *js, const char *key, void *data) {
  return js_mkerr(js, "nothing to load");
}

static void BareBuiltinsLoad(void) {
  int loaded = 0;
  probe = CreateBare();
  ant_library_foreach(LoadsInBare, &loaded);
  esm_builtin_bundle_foreach(LoadsInBare, &loaded);
  assert(loaded > 40);
  Ant_Destroy(probe);

  static const ant_module_loader_t builtins = { .resolve = BuiltinResolve, .load = BuiltinLoad };
  ant_t *js = CreateBare();
  Ant_Module_SetLoader(js, &builtins);

  Run(js, "user/pure.mjs",
    "import path from 'node:path';"
    "import { Buffer } from 'node:buffer';"
    "import { parse } from 'node:querystring';"
    "import { format } from 'node:util';"
    "globalThis.joined = path.posix.join('/a', '../b', 'c.js');"
    "globalThis.ext = path.extname('x/y.tar.gz');"
    "globalThis.hex = Buffer.from('ant').toString('hex');"
    "globalThis.query = parse('a=1&b=2').b;"
    "globalThis.text = format('%s-%d', 'x', 7);");
    
  assert(GlobalIs(js, "joined", "/b/c.js"));
  assert(GlobalIs(js, "ext", ".gz"));
  assert(GlobalIs(js, "hex", "616e74"));
  assert(GlobalIs(js, "query", "2"));
  assert(GlobalIs(js, "text", "x-7"));

  Run(js, "user/no-globals.mjs",
    "globalThis.leaked = [typeof process, typeof Buffer, typeof require].join();"
    "globalThis.antKeys = Object.keys(Ant).join();");
  assert(GlobalIs(js, "leaked", "undefined,undefined,undefined"));
  assert(GlobalIs(js, "antKeys", "queueNextTick"));

  Ant_Destroy(js);
  puts("PASS every builtin loads in a bare isolate without adding globals");
}

static void BareAsyncContext(void) {
  ant_t *js = CreateBare();

  Run(js, "user/async-context.mjs",
    "const variable = new AsyncContext.Variable({ defaultValue: 'none' });"
    "const seen = [];"
    "async function task(id) {"
    "  await 0;"
    "  await Promise.resolve();"
    "  seen.push(id + ':' + variable.get());"
    "}"
    "variable.run('a', () => task(1));"
    "variable.run('b', () => task(2));"
    "task(3);"
    "variable.run('c', () => Promise.resolve().then(() => task(4)));"
    "variable.run('d', () => Ant.queueNextTick((id) => seen.push(id + ':' + variable.get()), 5));"
    "globalThis.finish = () => { globalThis.asyncContext = seen.sort().join(','); };");
  Run(js, "user/async-context-check.mjs", "finish();");
  assert(GlobalIs(js, "asyncContext", "1:a,2:b,3:none,4:c,5:d"));

  Ant_Destroy(js);
  puts("PASS a bare isolate propagates AsyncContext through promises, await and next ticks");
}

int main(void) {
  BareHasNoLoader();
  BareAsyncContext();

  ant_t *bare = CreateBare();
  HostLoader(bare);
  Ant_Destroy(bare);
  puts("PASS a host loader is the only resolver in a bare isolate");

  ant_t *control = CreateFull();
  Run(control, "user/control.mjs", FixtureSource("import x from '%s';"));
  assert(HostFileRan(control));
  Ant_Destroy(control);

  ant_t *full = CreateFull();

  Run(full, "user/hooks.mjs",
    "import { registerHooks } from 'node:module';"
    "globalThis.hooked = 0;"
    "registerHooks({ resolve(specifier, context, next) { globalThis.hooked++; return next(specifier, context); } });");
  HostLoader(full);
  assert(GlobalNumber(full, "hooked") == 0);
  Ant_Destroy(full);
  puts("PASS a host loader replaces the default loader in a full isolate");

  BareBuiltinsLoad();

  return 0;
}
