/**
 * Ant JavaScript Engine - Embedding Example
 * This demonstrates how to embed the Ant JS engine in a C application.
 *
 * to build and run:
 * meson setup build-embed -Db_lto=false
 * meson compile -C build-embed embed
 * ./build-embed/embed-example
 */

#include <ant/embed.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEPARATOR "════════════════════════════════════════════════════════════"
#define SUBSEP    "────────────────────────────────────────────────────────────"

static void print_header(int num, const char *title) {
  printf("\n%s\n", SEPARATOR);
  printf("  Example %d: %s\n", num, title);
  printf("%s\n\n", SUBSEP);
}

static ant_t *create_isolate(void) {
  ant_t *js = Ant_Embed_Create(NULL);
  if (!js) fprintf(stderr, "Failed to create JS runtime\n");
  return js;
}

static ant_value_t string(ant_t *js, const char *text) {
  return Ant_Embed_CreateString(js, text, strlen(text));
}

static const char *text_of(ant_t *js, ant_value_t value) {
  ant_value_t text = Ant_Embed_Undefined();
  if (!Ant_Embed_Inspect(js, value, &text)) return "<exception>";
  return Ant_Embed_StringData(js, text, NULL);
}

static bool eval(ant_t *js, const char *code, ant_value_t *out) {
  return Ant_Embed_Eval(js, code, strlen(code), out);
}

static ant_value_t get(ant_t *js, ant_value_t object, const char *key) {
  ant_value_t out = Ant_Embed_Undefined();
  Ant_Embed_Get(js, object, key, strlen(key), &out);
  return out;
}

static void set(ant_t *js, ant_value_t object, const char *key, ant_value_t value) {
  Ant_Embed_Set(js, object, key, strlen(key), value, NULL);
}

static bool throw_type_error(ant_t *js, const char *message, ant_value_t *result) {
  *result = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_TYPE, message, strlen(message));
  return false;
}

static void example_basic_eval(void) {
  print_header(1, "Basic Evaluation");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t result;
  if (eval(js, "1 + 2 * 3", &result)) printf("  Result: %g\n", Ant_Embed_AsNumber(result));
  else printf("  Error: %s\n", text_of(js, result));

  Ant_Embed_Destroy(js);
}

static bool my_add(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  if (
    call->nargs < 2 ||
    Ant_Embed_TypeOf(call->args[0]) != ANT_EMBED_TYPE_NUMBER ||
    Ant_Embed_TypeOf(call->args[1]) != ANT_EMBED_TYPE_NUMBER
  ) return throw_type_error(js, "add() expects two numbers", result);

  *result = Ant_Embed_FromNumber(Ant_Embed_AsNumber(call->args[0]) + Ant_Embed_AsNumber(call->args[1]));
  return true;
}

static bool my_greet(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  if (call->nargs < 1 || Ant_Embed_TypeOf(call->args[0]) != ANT_EMBED_TYPE_STRING)
    return throw_type_error(js, "greet() expects a string", result);

  char buf[256];
  snprintf(buf, sizeof(buf), "Hello, %s!", Ant_Embed_StringData(js, call->args[0], NULL));
  *result = string(js, buf);

  return true;
}

static bool my_create_point(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  if (call->nargs < 2) return throw_type_error(js, "createPoint() expects two numbers", result);

  *result = Ant_Embed_CreateObject(js);
  set(js, *result, "x", call->args[0]);
  set(js, *result, "y", call->args[1]);

  return true;
}

static void example_c_functions(void) {
  print_header(2, "C Functions");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t global = Ant_Embed_Global(js);
  set(js, global, "add", Ant_Embed_CreateFunction(js, "add", 3, 2, my_add, NULL, NULL));
  set(js, global, "greet", Ant_Embed_CreateFunction(js, "greet", 5, 1, my_greet, NULL, NULL));
  set(js, global, "createPoint", Ant_Embed_CreateFunction(js, "createPoint", 11, 2, my_create_point, NULL, NULL));

  ant_value_t result;
  if (eval(js, "add(10, 32)", &result)) printf("  add(10, 32) = %g\n", Ant_Embed_AsNumber(result));
  if (eval(js, "greet('World')", &result)) printf("  greet('World') = %s\n", text_of(js, result));
  if (eval(js, "let p = createPoint(3, 4); p.x * p.x + p.y * p.y", &result))
    printf("  distance² = %g\n", Ant_Embed_AsNumber(result));

  Ant_Embed_Destroy(js);
}

static void example_objects_arrays(void) {
  print_header(3, "Objects and Arrays");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t global = Ant_Embed_Global(js);
  ant_value_t config = Ant_Embed_CreateObject(js);

  set(js, config, "debug", Ant_Embed_FromBoolean(true));
  set(js, config, "version", Ant_Embed_FromNumber(1.0));
  set(js, config, "name", string(js, "MyApp"));
  set(js, global, "config", config);

  ant_value_t arr = Ant_Embed_CreateArray(js);
  Ant_Embed_ArrayPush(js, arr, Ant_Embed_FromNumber(10));
  Ant_Embed_ArrayPush(js, arr, Ant_Embed_FromNumber(20));
  Ant_Embed_ArrayPush(js, arr, Ant_Embed_FromNumber(30));
  set(js, global, "numbers", arr);

  ant_value_t result;
  if (eval(js, "config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a,b) => a+b, 0)", &result))
    printf("  Result: %s\n", text_of(js, result));

  printf("  config.name: %s\n", text_of(js, get(js, config, "name")));
  printf("  config.debug: %s\n", text_of(js, get(js, config, "debug")));

  Ant_Embed_Destroy(js);
}

static void example_error_handling(void) {
  print_header(4, "Error Handling");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t thrown;
  if (!eval(js, "let x = {", &thrown)) printf("  Syntax error:    %s\n", text_of(js, thrown));
  if (!eval(js, "undefinedVariable + 1", &thrown)) printf("  Reference error: %s\n", text_of(js, thrown));

  set(js, Ant_Embed_Global(js), "add", Ant_Embed_CreateFunction(js, "add", 3, 2, my_add, NULL, NULL));
  if (!eval(js, "add('not', 'numbers')", &thrown)) printf("  Type error:      %s\n", text_of(js, thrown));
  if (!eval(js, "throw { code: 42 }", &thrown)) printf("  Thrown object:   code %s\n", text_of(js, get(js, thrown, "code")));

  Ant_Embed_Destroy(js);
}

static void example_call_js_from_c(void) {
  print_header(5, "Calling JS from C");

  ant_t *js = create_isolate();
  if (!js) return;

  const char *code =
    "export function multiply(a, b) {"
    "    return a * b;"
    "}"
    "export function formatName(first, last) {"
    "    return last + ', ' + first;"
    "}";

  ant_value_t ns;
  if (!Ant_Embed_EvalModule(js, "embed_call_js_from_c.mjs", 24, code, strlen(code), &ns)) {
    printf("  Error: %s\n", text_of(js, ns));
    Ant_Embed_Destroy(js);
    return;
  }

  ant_value_t result;
  ant_value_t args1[] = { Ant_Embed_FromNumber(6), Ant_Embed_FromNumber(7) };
  if (Ant_Embed_Call(js, get(js, ns, "multiply"), Ant_Embed_Undefined(), args1, 2, &result))
    printf("  multiply(6, 7) = %g\n", Ant_Embed_AsNumber(result));

  ant_value_t args2[] = { string(js, "John"), string(js, "Doe") };
  if (Ant_Embed_Call(js, get(js, ns, "formatName"), Ant_Embed_Undefined(), args2, 2, &result))
    printf("  formatName('John', 'Doe') = %s\n", text_of(js, result));

  Ant_Embed_Destroy(js);
}

static void example_iterate_properties(void) {
  print_header(6, "Iterating Properties");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t obj, keys;
  if (!eval(js, "({ name: 'Alice', age: 30, city: 'NYC' })", &obj) || !Ant_Embed_Keys(js, obj, &keys)) {
    Ant_Embed_Destroy(js);
    return;
  }

  printf("  Object properties:\n");
  size_t count = Ant_Embed_ArrayLength(js, keys);

  for (size_t i = 0; i < count; i++) {
    ant_value_t key, value;
    if (!Ant_Embed_GetIndex(js, keys, (uint32_t)i, &key) || !Ant_Embed_GetValue(js, obj, key, &value)) continue;
    printf("    • %s = ", Ant_Embed_StringData(js, key, NULL));
    printf("%s\n", text_of(js, value));
  }

  Ant_Embed_Destroy(js);
}

static bool method_get_full_name(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  char buf[256];
  const char *first = Ant_Embed_StringData(js, get(js, call->this_value, "firstName"), NULL);
  const char *last = Ant_Embed_StringData(js, get(js, call->this_value, "lastName"), NULL);
  snprintf(buf, sizeof(buf), "%s %s", first ? first : "", last ? last : "");

  *result = string(js, buf);
  return true;
}

static void example_this_context(void) {
  print_header(7, "'this' Context");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t person = Ant_Embed_CreateObject(js);
  set(js, person, "firstName", string(js, "Jane"));
  set(js, person, "lastName", string(js, "Smith"));
  set(js, person, "getFullName", Ant_Embed_CreateFunction(js, "getFullName", 11, 0, method_get_full_name, NULL, NULL));
  set(js, Ant_Embed_Global(js), "person", person);

  ant_value_t result;
  if (eval(js, "person.getFullName()", &result)) printf("  person.getFullName() = %s\n", text_of(js, result));

  Ant_Embed_Destroy(js);
}

static void example_stateful_session(void) {
  print_header(8, "Stateful Session");

  ant_t *js = create_isolate();
  if (!js) return;

  const char *code =
    "let counter = 0;"
    "export function increment() { return ++counter; }"
    "export function getCount() { return counter; }";

  ant_value_t ns;
  if (!Ant_Embed_EvalModule(js, "embed_stateful_session.mjs", 26, code, strlen(code), &ns)) {
    printf("  Error: %s\n", text_of(js, ns));
    Ant_Embed_Destroy(js);
    return;
  }

  ant_embed_handle_t session = Ant_Embed_Retain(js, ns);
  ant_value_t result;

  for (int i = 0; i < 3; i++) {
    ant_value_t increment = get(js, Ant_Embed_HandleValue(js, session), "increment");
    if (Ant_Embed_Call(js, increment, Ant_Embed_Undefined(), NULL, 0, &result)) continue;
    printf("  Error in increment %d: %s\n", i + 1, text_of(js, result));
  }

  Ant_Embed_CollectGarbage(js);

  ant_value_t get_count = get(js, Ant_Embed_HandleValue(js, session), "getCount");
  if (Ant_Embed_Call(js, get_count, Ant_Embed_Undefined(), NULL, 0, &result))
    printf("  Final count: %g\n", Ant_Embed_AsNumber(result));

  Ant_Embed_Release(js, session);
  Ant_Embed_Destroy(js);
}

static void example_async_event_loop(void) {
  print_header(9, "Async & Event Loop");

  ant_t *js = create_isolate();
  if (!js) return;

  const char *code =
    "export let results = [];"
    ""
    "setTimeout(() => {"
    "  results.push('timer 1 (50ms)');"
    "}, 50);"
    ""
    "setTimeout(() => {"
    "  results.push('timer 2 (10ms)');"
    "}, 10);"
    ""
    "Promise.resolve('promise 1').then(v => {"
    "  results.push(v);"
    "});"
    ""
    "queueMicrotask(() => {"
    "  results.push('microtask');"
    "});"
    ""
    "results.push('sync');"
    "export const later = new Promise(resolve => setTimeout(() => resolve('awaited from C'), 5));";

  ant_value_t ns;
  if (!Ant_Embed_EvalModule(js, "embed_async_event_loop.mjs", 26, code, strlen(code), &ns)) {
    printf("  Error: %s\n", text_of(js, ns));
    Ant_Embed_Destroy(js);
    return;
  }

  ant_value_t awaited;
  if (Ant_Embed_Await(js, get(js, ns, "later"), &awaited)) printf("  Await: %s\n", text_of(js, awaited));

  Ant_Embed_RunLoop(js);
  ant_value_t results = get(js, ns, "results");

  printf("  Execution order:\n");
  size_t len = Ant_Embed_ArrayLength(js, results);

  for (size_t i = 0; i < len; i++) {
    ant_value_t item;
    if (Ant_Embed_GetIndex(js, results, (uint32_t)i, &item)) printf("    %zu. %s\n", i + 1, text_of(js, item));
  }

  Ant_Embed_Destroy(js);
}

static void example_console_logging(void) {
  print_header(10, "Console Logging");

  ant_t *js = create_isolate();
  if (!js) return;

  const char *code =
    "console.log('Hello from JavaScript!');"
    "console.log('Number:', 42, 'Boolean:', true);"
    "console.log('Object:', { name: 'test', value: 123 });"
    "console.log('Array:', [1, 2, 3]);"
    "console.warn('This is a warning');"
    "console.error('This is an error');"
    "'done'";

  ant_value_t result;
  if (!eval(js, code, &result)) printf("  Error: %s\n", text_of(js, result));

  Ant_Embed_Destroy(js);
}

static void example_global_this(void) {
  print_header(11, "GlobalThis");

  ant_t *js = create_isolate();
  if (!js) return;

  ant_value_t global = Ant_Embed_Global(js);
  set(js, global, "myNumber", Ant_Embed_FromNumber(42));
  set(js, global, "myString", string(js, "hello from C"));
  set(js, global, "myBool", Ant_Embed_FromBoolean(true));

  ant_value_t myObj = Ant_Embed_CreateObject(js);
  set(js, myObj, "a", Ant_Embed_FromNumber(1));
  set(js, myObj, "b", Ant_Embed_FromNumber(2));
  set(js, global, "myObject", myObj);

  const char *code =
    "console.log('globalThis.myNumber:', globalThis.myNumber);"
    "console.log('globalThis.myString:', globalThis.myString);"
    "console.log('globalThis.myBool:', globalThis.myBool);"
    "console.log('globalThis.myObject:', globalThis.myObject);"
    ""
    "globalThis.addedFromJS = 'I was added from JavaScript';"
    "console.log('globalThis.addedFromJS:', globalThis.addedFromJS);"
    ""
    "console.log('\\nAll custom globals:');"
    "console.log('  myNumber:', myNumber);"
    "console.log('  myString:', myString);"
    "console.log('  myBool:', myBool);"
    "console.log('  myObject:', myObject);"
    "console.log('  addedFromJS:', addedFromJS);";

  ant_value_t result;
  if (!eval(js, code, &result)) printf("  Error: %s\n", text_of(js, result));

  printf("\n  Read from C: addedFromJS = %s\n", text_of(js, get(js, global, "addedFromJS")));

  Ant_Embed_Destroy(js);
}

static bool sandbox_resolve(ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result) {
  printf("  resolve: '%s' from %s\n", specifier, referrer);

  if (strcmp(specifier, "node:path") == 0) return Ant_Embed_Import(js, specifier, strlen(specifier), result);
  if (strcmp(specifier, "./math") == 0) *result = string(js, "app:math");
  if (strcmp(specifier, "node:fs") == 0) *result = string(js, "app:fs");
  if (strcmp(specifier, "host:config") == 0) *result = string(js, "app:config");

  return true;
}

static bool sandbox_load(ant_t *js, const char *key, void *data, ant_value_t *result) {
  printf("  load:    %s\n", key);

  if (strcmp(key, "app:math") == 0) {
    *result = string(js, "export const square = x => x * x;");
    return true;
  }

  if (strcmp(key, "app:fs") == 0) {
    *result = string(js, "export function readFileSync() { throw new Error('no filesystem in the sandbox'); }");
    return true;
  }

  if (strcmp(key, "app:config") == 0) {
    *result = Ant_Embed_CreateObject(js);
    set(js, *result, "tenant", string(js, "acme"));
    set(js, *result, "limit", Ant_Embed_FromNumber(3));
    return true;
  }

  char message[256];
  int length = snprintf(message, sizeof(message), "Cannot load '%s'", key);
  *result = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_GENERIC, message, (size_t)length);

  return false;
}

static void example_sandboxed_modules(void) {
  print_header(12, "Sandboxed Modules");

  ant_embed_options_t options = { .flags = ANT_EMBED_BARE };
  ant_t *js = Ant_Embed_Create(&options);

  if (!js) {
    printf("  Error: bare bootstrap failed\n");
    return;
  }

  const char *untrusted =
    "import fs from 'node:fs';"
    "export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";

  ant_value_t denied;
  if (!Ant_Embed_EvalModule(js, "sandbox/untrusted.mjs", 21, untrusted, strlen(untrusted), &denied))
    printf("  No loader:   %s\n\n", text_of(js, denied));

  Ant_Embed_SetModuleLoader(js, sandbox_resolve, sandbox_load, NULL);

  const char *code =
    "import { square } from './math';"
    "import config from 'host:config';"
    "import { readFileSync } from 'node:fs';"
    "import path from 'node:path';"
    "export const area = square(config.limit);"
    "export const joined = path.posix.join('/srv', config.tenant, '../shared');"
    "export const tenant = config.tenant;"
    "export let fsError;"
    "try { readFileSync('/etc/passwd'); } catch (e) { fsError = e.message; }"
    "export let missing = 'pending';"
    "import('node:child_process').then(() => { missing = 'loaded'; }, e => { missing = e.code; });";

  ant_value_t ns;
  if (!Ant_Embed_EvalModule(js, "sandbox/main.mjs", 16, code, strlen(code), &ns)) {
    printf("  Error: %s\n", text_of(js, ns));
    Ant_Embed_Destroy(js);
    return;
  }

  Ant_Embed_RunMicrotasks(js);

  printf("\n  area:        %g\n", Ant_Embed_AsNumber(get(js, ns, "area")));
  printf("  tenant:      %s\n", text_of(js, get(js, ns, "tenant")));
  printf("  node:path:   %s\n", text_of(js, get(js, ns, "joined")));
  printf("  node:fs:     %s\n", text_of(js, get(js, ns, "fsError")));
  printf("  unresolved:  %s\n", text_of(js, get(js, ns, "missing")));

  Ant_Embed_Destroy(js);
}

int main(void) {
  printf("\n%s\n", SEPARATOR);
  printf("     Ant JavaScript Engine - Embedding Examples\n");
  printf("     libant %s\n", Ant_Embed_Version());
  printf("%s\n", SEPARATOR);

  example_basic_eval();
  example_c_functions();
  example_objects_arrays();
  example_error_handling();
  example_call_js_from_c();
  example_iterate_properties();
  example_this_context();
  example_stateful_session();
  example_async_event_loop();
  example_console_logging();
  example_global_this();
  example_sandboxed_modules();

  return EXIT_SUCCESS;
}
