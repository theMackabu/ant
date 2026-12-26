#include "embed.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#endif

static int finalized = 0;
static const char external_tag = 0;

static ant_value_t Eval(ant_t *js, const char *source) {
  ant_value_t out = Ant_Embed_Undefined();
  bool ok = Ant_Embed_Eval(js, source, strlen(source), &out);
  if (!ok) {
    ant_value_t text = Ant_Embed_Undefined();
    Ant_Embed_ToString(js, out, &text);
    fprintf(stderr, "eval failed: %s\n  %s\n", Ant_Embed_StringData(js, text, NULL), source);
  }
  assert(ok);
  return out;
}

static ant_value_t Get(ant_t *js, ant_value_t object, const char *key) {
  ant_value_t out = Ant_Embed_Undefined();
  assert(Ant_Embed_Get(js, object, key, strlen(key), &out));
  return out;
}

static void Set(ant_t *js, ant_value_t object, const char *key, ant_value_t value) {
  assert(Ant_Embed_Set(js, object, key, strlen(key), value, NULL));
}

static ant_value_t String(ant_t *js, const char *text) {
  return Ant_Embed_CreateString(js, text, strlen(text));
}

static bool StringIs(ant_t *js, ant_value_t value, const char *expected) {
  size_t len = 0;
  const char *data = Ant_Embed_StringData(js, value, &len);
  return data && len == strlen(expected) && memcmp(data, expected, len) == 0;
}

static void CountFinalize(void *data) {
  *(int *)data += 1;
}

static bool Add(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  if (call->nargs < 2) {
    static const char message[] = "add expects two numbers";
    *result = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_TYPE, message, sizeof(message) - 1);
    return false;
  }

  double bias = call->data ? (double)*(int *)call->data : 0;
  *result = Ant_Embed_FromNumber(Ant_Embed_AsNumber(call->args[0]) + Ant_Embed_AsNumber(call->args[1]) + bias);
  return true;
}

static bool ReadThis(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  return Ant_Embed_Get(js, call->this_value, "name", 4, result);
}

static bool Point(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  assert(Ant_Embed_TypeOf(call->new_target) == ANT_EMBED_TYPE_FUNCTION);
  Set(js, call->this_value, "x", call->args[0]);
  *result = Ant_Embed_Undefined();
  return true;
}

static void TestValues(ant_t *js) {
  assert(Ant_Embed_Version()[0] != '\0');

  ant_value_t number = Eval(js, "1 + 2 * 3");
  assert(Ant_Embed_TypeOf(number) == ANT_EMBED_TYPE_NUMBER);
  assert(Ant_Embed_AsNumber(number) == 7);
  assert(isnan(Ant_Embed_AsNumber(Ant_Embed_Undefined())));

  assert(Ant_Embed_TypeOf(Ant_Embed_Undefined()) == ANT_EMBED_TYPE_UNDEFINED);
  assert(Ant_Embed_TypeOf(Ant_Embed_Null()) == ANT_EMBED_TYPE_NULL);
  assert(Ant_Embed_TypeOf(Ant_Embed_FromBoolean(true)) == ANT_EMBED_TYPE_BOOLEAN);
  assert(Ant_Embed_TypeOf(Eval(js, "10n")) == ANT_EMBED_TYPE_BIGINT);
  assert(Ant_Embed_TypeOf(Eval(js, "Symbol('s')")) == ANT_EMBED_TYPE_SYMBOL);
  assert(Ant_Embed_TypeOf(Eval(js, "({})")) == ANT_EMBED_TYPE_OBJECT);
  assert(Ant_Embed_TypeOf(Eval(js, "new Map()")) == ANT_EMBED_TYPE_OBJECT);
  assert(Ant_Embed_TypeOf(Eval(js, "(() => 1)")) == ANT_EMBED_TYPE_FUNCTION);
  assert(Ant_Embed_TypeOf(Eval(js, "Math.max")) == ANT_EMBED_TYPE_FUNCTION);
  assert(Ant_Embed_TypeOf(Eval(js, "class A {}; A")) == ANT_EMBED_TYPE_FUNCTION);

#ifdef ANT_HAVE_WASM
  assert(Ant_Embed_TypeOf(Eval(js, "globalThis.WebAssembly")) == ANT_EMBED_TYPE_OBJECT);
#else
  assert(Ant_Embed_TypeOf(Eval(js, "globalThis.WebAssembly")) == ANT_EMBED_TYPE_UNDEFINED);
#endif

  assert(Ant_Embed_IsArray(Eval(js, "[1, 2]")));
  assert(!Ant_Embed_IsArray(Eval(js, "({ length: 2 })")));
  assert(Ant_Embed_IsPromise(Eval(js, "Promise.resolve(1)")));
  assert(Ant_Embed_IsError(Eval(js, "new RangeError('x')")));
  assert(!Ant_Embed_IsError(Eval(js, "({ message: 'x' })")));
  assert(Ant_Embed_IsProxy(Eval(js, "new Proxy({}, {})")));
  assert(Ant_Embed_IsProxy(Eval(js, "new Proxy(function () {}, {})")));
  assert(!Ant_Embed_IsProxy(Eval(js, "({})")));
  assert(!Ant_Embed_IsProxy(Eval(js, "Proxy")));

  assert(Ant_Embed_ToBoolean(js, Eval(js, "'x'")));
  assert(!Ant_Embed_ToBoolean(js, Eval(js, "''")));
  assert(Ant_Embed_StrictEquals(js, String(js, "ab"), Eval(js, "'a' + 'b'")));
  assert(!Ant_Embed_StrictEquals(js, Ant_Embed_FromNumber(1), String(js, "1")));

  ant_value_t text = String(js, "h\xc3\xa9llo");
  assert(Ant_Embed_TypeOf(text) == ANT_EMBED_TYPE_STRING);
  assert(StringIs(js, text, "h\xc3\xa9llo"));
  assert(Ant_Embed_AsNumber(Get(js, text, "length")) == 5);
  assert(Ant_Embed_StringData(js, number, NULL) == NULL);

  double converted = 0;
  assert(Ant_Embed_ToNumber(js, String(js, "42"), &converted, NULL));
  assert(converted == 42);

  ant_value_t thrown = Ant_Embed_Undefined();
  assert(!Ant_Embed_ToNumber(js, Eval(js, "Symbol()"), &converted, &thrown));
  assert(Ant_Embed_IsError(thrown));

  ant_value_t rendered = Ant_Embed_Undefined();
  assert(Ant_Embed_ToString(js, Eval(js, "[1, [2, 3]]"), &rendered));
  assert(StringIs(js, rendered, "1,2,3"));
}

static void TestErrors(ant_t *js) {
  ant_value_t thrown = Ant_Embed_Undefined();

  assert(!Ant_Embed_Eval(js, "let x = {", 9, &thrown));
  assert(Ant_Embed_IsError(thrown));
  assert(StringIs(js, Get(js, thrown, "name"), "SyntaxError"));

  assert(!Ant_Embed_Eval(js, "missing + 1", 11, &thrown));
  assert(StringIs(js, Get(js, thrown, "name"), "ReferenceError"));

  assert(!Ant_Embed_Eval(js, "throw 42", 8, &thrown));
  assert(Ant_Embed_AsNumber(thrown) == 42);

  assert(!Ant_Embed_Eval(js, "throw { code: 'E_HOST' }", 24, &thrown));
  assert(StringIs(js, Get(js, thrown, "code"), "E_HOST"));

  assert(Ant_Embed_AsNumber(Eval(js, "2 + 2")) == 4);

  ant_value_t getter = Eval(js, "({ get boom() { throw new Error('getter failed') } })");
  assert(!Ant_Embed_Get(js, getter, "boom", 4, &thrown));
  assert(StringIs(js, Get(js, thrown, "message"), "getter failed"));

  ant_value_t frozen = Eval(js, "'use strict'; Object.freeze({ a: 1 })");
  ant_value_t setter = Eval(js, "({ set boom(v) { throw new TypeError('setter failed') } })");
  assert(!Ant_Embed_Set(js, setter, "boom", 4, Ant_Embed_Null(), &thrown));
  assert(StringIs(js, Get(js, thrown, "message"), "setter failed"));
  assert(Ant_Embed_AsNumber(Get(js, frozen, "a")) == 1);

  ant_value_t error = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_RANGE, "out of range", 12);
  assert(Ant_Embed_IsError(error));
  assert(StringIs(js, Get(js, error, "name"), "RangeError"));
  assert(StringIs(js, Get(js, error, "message"), "out of range"));

  assert(!Ant_Embed_Get(js, Ant_Embed_Null(), "x", 1, &thrown));
  assert(StringIs(js, Get(js, thrown, "message"), "Cannot read properties of null"));
  assert(!Ant_Embed_GetIndex(js, Ant_Embed_Undefined(), 0, &thrown));
  assert(Ant_Embed_IsError(thrown));
  assert(!Ant_Embed_Set(js, Ant_Embed_Undefined(), "x", 1, Ant_Embed_Null(), &thrown));
  assert(StringIs(js, Get(js, thrown, "message"), "Cannot set properties of undefined"));
  assert(!Ant_Embed_Has(js, Ant_Embed_Null(), "x", 1, &thrown));
  assert(Ant_Embed_IsError(thrown));
  assert(!Ant_Embed_Keys(js, Ant_Embed_Null(), &thrown));
  assert(Ant_Embed_IsError(thrown));
  assert(Ant_Embed_AsNumber(Get(js, Eval(js, "'abc'"), "length")) == 3);

  assert(!Ant_Embed_Call(js, Ant_Embed_FromNumber(1), Ant_Embed_Undefined(), NULL, 0, &thrown));
  assert(Ant_Embed_IsError(thrown));
  assert(!Ant_Embed_Construct(js, Eval(js, "(() => 1)"), NULL, 0, &thrown));
  assert(Ant_Embed_IsError(thrown));
}

static void TestObjects(ant_t *js) {
  ant_value_t object = Ant_Embed_CreateObject(js);
  ant_value_t found = Ant_Embed_Undefined();

  Set(js, object, "name", String(js, "ant"));
  Set(js, object, "count", Ant_Embed_FromNumber(3));
  assert(StringIs(js, Get(js, object, "name"), "ant"));
  assert(Ant_Embed_TypeOf(Get(js, object, "missing")) == ANT_EMBED_TYPE_UNDEFINED);
  assert(Ant_Embed_TypeOf(Get(js, object, "toString")) == ANT_EMBED_TYPE_FUNCTION);

  assert(Ant_Embed_Has(js, object, "count", 5, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_Has(js, object, "missing", 7, &found) && !Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_Delete(js, object, "count", 5, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_Has(js, object, "count", 5, &found) && !Ant_Embed_ToBoolean(js, found));

  ant_value_t symbol = Eval(js, "Symbol.for('embed')");
  assert(Ant_Embed_HasValue(js, object, symbol, &found) && !Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_SetValue(js, object, symbol, Ant_Embed_FromNumber(9), NULL));
  assert(Ant_Embed_GetValue(js, object, symbol, &found) && Ant_Embed_AsNumber(found) == 9);
  assert(Ant_Embed_HasValue(js, object, symbol, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_HasValue(js, object, String(js, "name"), &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_DeleteValue(js, object, symbol, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_HasValue(js, object, symbol, &found) && !Ant_Embed_ToBoolean(js, found));
  assert(!Ant_Embed_HasValue(js, Ant_Embed_FromNumber(1), symbol, &found) && Ant_Embed_IsError(found));
  assert(Ant_Embed_SetValue(js, object, symbol, Ant_Embed_FromNumber(9), NULL));

  ant_value_t fraction = Ant_Embed_FromNumber(1.5);
  assert(Ant_Embed_SetValue(js, object, fraction, Ant_Embed_FromNumber(4), NULL));
  assert(Ant_Embed_GetValue(js, object, fraction, &found) && Ant_Embed_AsNumber(found) == 4);
  assert(Ant_Embed_Get(js, object, "1.5", 3, &found) && Ant_Embed_AsNumber(found) == 4);
  assert(Ant_Embed_HasValue(js, object, fraction, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_DeleteValue(js, object, fraction, &found) && Ant_Embed_ToBoolean(js, found));
  assert(Ant_Embed_SetValue(js, object, Ant_Embed_FromBoolean(true), Ant_Embed_FromNumber(5), NULL));
  assert(Ant_Embed_Get(js, object, "true", 4, &found) && Ant_Embed_AsNumber(found) == 5);
  assert(Ant_Embed_Delete(js, object, "true", 4, &found) && Ant_Embed_ToBoolean(js, found));

  ant_value_t shown = Ant_Embed_Undefined();
  assert(Ant_Embed_Inspect(js, Eval(js, "[1, 'two']"), &shown));
  assert(StringIs(js, shown, "[ 1, 'two' ]"));
  assert(Ant_Embed_Inspect(js, Eval(js, "new RangeError('bad')"), &shown));
  assert(strstr(Ant_Embed_StringData(js, shown, NULL), "RangeError: bad\n    at ") != NULL);
  assert(Ant_Embed_Inspect(js, String(js, "quoted"), &shown) && StringIs(js, shown, "'quoted'"));
  assert(Ant_Embed_Inspect(js, Ant_Embed_FromNumber(1.5), &shown) && StringIs(js, shown, "1.5"));
  assert(Ant_Embed_GetValue(js, object, String(js, "name"), &found) && StringIs(js, found, "ant"));

  Set(js, object, "second", Ant_Embed_Null());
  ant_value_t keys = Ant_Embed_Undefined();
  assert(Ant_Embed_Keys(js, object, &keys));
  assert(Ant_Embed_ArrayLength(js, keys) == 2);
  assert(Ant_Embed_GetIndex(js, keys, 0, &found) && StringIs(js, found, "name"));
  assert(Ant_Embed_GetIndex(js, keys, 1, &found) && StringIs(js, found, "second"));

  ant_value_t array = Ant_Embed_CreateArray(js);
  for (int i = 0; i < 4; i++) Ant_Embed_ArrayPush(js, array, Ant_Embed_FromNumber(i * 10));
  assert(Ant_Embed_ArrayLength(js, array) == 4);
  assert(Ant_Embed_GetIndex(js, array, 2, &found) && Ant_Embed_AsNumber(found) == 20);
  assert(Ant_Embed_GetIndex(js, array, 9, &found) && Ant_Embed_TypeOf(found) == ANT_EMBED_TYPE_UNDEFINED);
  assert(Ant_Embed_SetIndex(js, array, 5, Ant_Embed_FromNumber(50), NULL));
  assert(Ant_Embed_ArrayLength(js, array) == 6);
  assert(Ant_Embed_SetIndex(js, object, 7, Ant_Embed_FromNumber(70), NULL));
  assert(Ant_Embed_GetIndex(js, object, 7, &found) && Ant_Embed_AsNumber(found) == 70);

  Set(js, Ant_Embed_Global(js), "hostArray", array);
  assert(Ant_Embed_AsNumber(Eval(js, "hostArray.reduce((a, b) => a + (b ?? 0), 0)")) == 110);
  assert(Ant_Embed_ArrayLength(js, object) == 0);
}

static void TestFunctions(ant_t *js) {
  static int bias = 100;
  ant_value_t global = Ant_Embed_Global(js);
  ant_value_t out = Ant_Embed_Undefined();

  ant_value_t add = Ant_Embed_CreateFunction(js, "add", 3, 2, Add, NULL, NULL);
  assert(Ant_Embed_TypeOf(add) == ANT_EMBED_TYPE_FUNCTION);
  Set(js, global, "add", add);
  Set(js, global, "addBiased", Ant_Embed_CreateFunction(js, "addBiased", 9, 2, Add, &bias, NULL));

  assert(Ant_Embed_AsNumber(Eval(js, "add(10, 32)")) == 42);
  assert(Ant_Embed_AsNumber(Eval(js, "addBiased(1, 2)")) == 103);
  assert(StringIs(js, Eval(js, "add.name + ':' + add.length"), "add:2"));
  assert(StringIs(js, Eval(js, "try { add(1) } catch (e) { e.constructor.name + ':' + e.message }"), "TypeError:add expects two numbers"));

  ant_value_t args[] = { Ant_Embed_FromNumber(6), Ant_Embed_FromNumber(7) };
  assert(Ant_Embed_Call(js, add, Ant_Embed_Undefined(), args, 2, &out));
  assert(Ant_Embed_AsNumber(out) == 13);
  assert(!Ant_Embed_Call(js, add, Ant_Embed_Undefined(), args, 1, &out));
  assert(StringIs(js, Get(js, out, "message"), "add expects two numbers"));

  ant_value_t multiply = Eval(js, "(function (a, b) { return a * b * (this?.scale ?? 1) })");
  ant_value_t receiver = Eval(js, "({ scale: 2, name: 'receiver' })");
  assert(Ant_Embed_Call(js, multiply, receiver, args, 2, &out));
  assert(Ant_Embed_AsNumber(out) == 84);

  Set(js, receiver, "read", Ant_Embed_CreateFunction(js, "read", 4, 0, ReadThis, NULL, NULL));
  Set(js, global, "receiver", receiver);
  assert(StringIs(js, Eval(js, "receiver.read()"), "receiver"));

  Set(js, global, "Point", Ant_Embed_CreateFunction(js, "Point", 5, 1, Point, NULL, NULL));
  assert(Ant_Embed_AsNumber(Eval(js, "const p = new Point(5); p instanceof Point ? p.x : -1")) == 5);

  ant_value_t date = Eval(js, "Date");
  ant_value_t epoch[] = { Ant_Embed_FromNumber(0) };
  assert(Ant_Embed_Construct(js, date, epoch, 1, &out));
  assert(Ant_Embed_AsNumber(Eval(js, "0")) == 0);
  ant_value_t method = Get(js, out, "getTime");
  assert(Ant_Embed_Call(js, method, out, NULL, 0, &out));
  assert(Ant_Embed_AsNumber(out) == 0);

  ant_value_t klass = Eval(js, "(class Box { constructor(v) { this.v = v } })");
  assert(Ant_Embed_Construct(js, klass, args, 1, &out));
  assert(Ant_Embed_AsNumber(Get(js, out, "v")) == 6);
}

static __attribute__((noinline)) ant_embed_handle_t RetainGraph(ant_t *js) {
  ant_value_t graph = Eval(js, "({ list: Array.from({ length: 64 }, (_, i) => ({ i, text: 'item-' + i })) })");
  return Ant_Embed_Retain(js, graph);
}

static __attribute__((noinline)) void Churn(ant_t *js) {
  volatile char scrub[4096];
  memset((void *)scrub, 0, sizeof(scrub));
  Eval(js, "for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })");
  Ant_Embed_CollectGarbage(js);
}

static void TestHandles(ant_t *js) {
  assert(Ant_Embed_Retain(js, Ant_Embed_FromNumber(1)) == 0);
  assert(Ant_Embed_Retain(js, Ant_Embed_Undefined()) == 0);
  assert(Ant_Embed_Retain(js, Ant_Embed_FromBoolean(true)) == 0);

  ant_embed_handle_t graph = RetainGraph(js);
  assert(graph != 0);

  ant_embed_handle_t extra[200];
  for (int i = 0; i < 200; i++) {
    extra[i] = Ant_Embed_Retain(js, Ant_Embed_CreateObject(js));
    assert(extra[i] != 0);
  }

  for (int i = 0; i < 3; i++) Churn(js);

  ant_value_t list = Get(js, Ant_Embed_HandleValue(js, graph), "list");
  assert(Ant_Embed_ArrayLength(js, list) == 64);

  ant_value_t item = Ant_Embed_Undefined();
  assert(Ant_Embed_GetIndex(js, list, 63, &item));
  assert(StringIs(js, Get(js, item, "text"), "item-63"));

  for (int i = 0; i < 200; i++) {
    assert(Ant_Embed_TypeOf(Ant_Embed_HandleValue(js, extra[i])) == ANT_EMBED_TYPE_OBJECT);
    Ant_Embed_Release(js, extra[i]);
  }

  Ant_Embed_Release(js, extra[0]);
  assert(Ant_Embed_TypeOf(Ant_Embed_HandleValue(js, extra[0])) == ANT_EMBED_TYPE_UNDEFINED);

  ant_embed_handle_t reused = Ant_Embed_Retain(js, list);
  assert(reused == extra[199]);
  assert(Ant_Embed_ArrayLength(js, Ant_Embed_HandleValue(js, reused)) == 64);

  Ant_Embed_Release(js, reused);
  Ant_Embed_Release(js, graph);
  assert(Ant_Embed_TypeOf(Ant_Embed_HandleValue(js, 123456)) == ANT_EMBED_TYPE_UNDEFINED);
}

static __attribute__((noinline)) void MakeGarbage(ant_t *js) {
  ant_value_t external = Ant_Embed_CreateExternal(js, &external_tag, &finalized, CountFinalize);
  assert(Ant_Embed_ExternalData(external, &external_tag) == &finalized);
  assert(Ant_Embed_ExternalData(external, &finalized) == NULL);
  assert(Ant_Embed_ExternalData(external, NULL) == NULL);
  assert(Ant_Embed_ExternalData(Ant_Embed_CreateObject(js), &external_tag) == NULL);
  assert(Ant_Embed_ExternalData(Ant_Embed_FromNumber(1), &external_tag) == NULL);

  ant_value_t function = Ant_Embed_CreateFunction(js, NULL, 0, 0, Add, &finalized, CountFinalize);
  assert(Ant_Embed_TypeOf(function) == ANT_EMBED_TYPE_FUNCTION);
}

static void TestFinalizers(void) {
  ant_t *js = Ant_Embed_Create(NULL);
  assert(js);

  finalized = 0;
  for (int i = 0; i < 8; i++) MakeGarbage(js);
  for (int i = 0; i < 3; i++) Churn(js);
  int collected = finalized;

  int kept = 0;
  Set(js, Ant_Embed_Global(js), "kept", Ant_Embed_CreateExternal(js, &external_tag, &kept, CountFinalize));
  Churn(js);
  assert(kept == 0);

  Ant_Embed_Destroy(js);
  assert(kept == 1);
  assert(finalized == 16);
  assert(collected > 0);
}

static void TestSourceLifetime(ant_t *js) {
  static const char source[] =
    "function lifetimeProbe(n) { if (n > 2) throw new Error('probe ' + n); return 'ok' + n }; lifetimeProbe";

  char *copy = malloc(sizeof(source));
  char *name = malloc(32);
  memcpy(copy, source, sizeof(source));
  strcpy(name, "lifetime/module.mjs");

  ant_value_t probe = Ant_Embed_Undefined();
  ant_value_t ns = Ant_Embed_Undefined();
  assert(Ant_Embed_Eval(js, copy, sizeof(source) - 1, &probe));

  static const char module[] =
    "export function where() { return import.meta.url }\n"
    "export function trace() { return new Error('here').stack }";
  char *module_copy = malloc(sizeof(module));
  memcpy(module_copy, module, sizeof(module));
  assert(Ant_Embed_EvalModule(js, name, strlen(name), module_copy, sizeof(module) - 1, &ns));

  ant_embed_handle_t probe_handle = Ant_Embed_Retain(js, probe);
  ant_embed_handle_t ns_handle = Ant_Embed_Retain(js, ns);

  memset(copy, '#', sizeof(source));
  memset(module_copy, '#', sizeof(module));
  memset(name, '#', 31);
  free(copy);
  free(module_copy);
  free(name);

  ant_value_t out = Ant_Embed_Undefined();
  ant_value_t arg = Ant_Embed_FromNumber(1);
  assert(Ant_Embed_Call(js, probe, Ant_Embed_Undefined(), &arg, 1, &out));
  assert(StringIs(js, out, "ok1"));

  arg = Ant_Embed_FromNumber(5);
  assert(!Ant_Embed_Call(js, probe, Ant_Embed_Undefined(), &arg, 1, &out));
  assert(StringIs(js, Get(js, out, "message"), "probe 5"));

  ant_value_t text = Ant_Embed_Undefined();
  assert(Ant_Embed_ToString(js, probe, &text));
  assert(strstr(Ant_Embed_StringData(js, text, NULL), "lifetimeProbe(n)") != NULL);

  assert(Ant_Embed_Call(js, Get(js, ns, "where"), Ant_Embed_Undefined(), NULL, 0, &out));
  assert(strstr(Ant_Embed_StringData(js, out, NULL), "lifetime/module.mjs") != NULL);

  assert(Ant_Embed_Call(js, Get(js, ns, "trace"), Ant_Embed_Undefined(), NULL, 0, &out));
  assert(strstr(Ant_Embed_StringData(js, out, NULL), "at trace (lifetime/module.mjs:2:") != NULL);

  Ant_Embed_Release(js, probe_handle);
  Ant_Embed_Release(js, ns_handle);
}

static void TestModules(ant_t *js) {
  static const char source[] =
    "let counter = 0;"
    "export function increment() { return ++counter }"
    "export const label = 'module';";

  ant_value_t ns = Ant_Embed_Undefined();
  ant_value_t out = Ant_Embed_Undefined();
  assert(Ant_Embed_EvalModule(js, "embed/counter.mjs", 17, source, sizeof(source) - 1, &ns));
  assert(StringIs(js, Get(js, ns, "label"), "module"));

  ant_value_t increment = Get(js, ns, "increment");
  for (int i = 0; i < 3; i++) assert(Ant_Embed_Call(js, increment, Ant_Embed_Undefined(), NULL, 0, &out));
  assert(Ant_Embed_AsNumber(out) == 3);

  assert(!Ant_Embed_EvalModule(js, "embed/broken.mjs", 16, "export const = 1", 16, &out));
  assert(Ant_Embed_IsError(out));

  static const char library[] = "export const answer = 42; export default 'host library';";
  assert(Ant_Embed_RegisterModule(js, "host:library", 12, library, sizeof(library) - 1));
  assert(!Ant_Embed_RegisterModule(js, "host:library", 12, library, sizeof(library) - 1));

  static const char consumer[] = "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;";
  assert(Ant_Embed_EvalModule(js, "embed/consumer.mjs", 18, consumer, sizeof(consumer) - 1, &ns));
  assert(StringIs(js, Get(js, ns, "seen"), "host library:42"));

  assert(!Ant_Embed_RegisterModule(js, "host:nul\0byte", 13, library, sizeof(library) - 1));
  assert(!Ant_Embed_EvalModule(js, "bad\0name.mjs", 12, "export {}", 9, &out));
  assert(Ant_Embed_IsError(out));

  assert(Ant_Embed_Import(js, "node:path", 9, &ns));
  assert(Ant_Embed_TypeOf(Get(js, ns, "join")) == ANT_EMBED_TYPE_FUNCTION);
  assert(!Ant_Embed_Import(js, "host:missing", 12, &out));
}

static bool Reenter(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  assert(call->nargs == 1);
  return Ant_Embed_Call(js, call->args[0], Ant_Embed_Undefined(), NULL, 0, result);
}

static void TestAsyncContextReentry(ant_t *js) {
  ant_value_t args[2], out;
  assert(Ant_Embed_Import(js, "node:async_hooks", 16, &args[0]));
  args[1] = Ant_Embed_CreateFunction(js, "reenter", 7, 1, Reenter, NULL, NULL);
  ant_value_t probe = Eval(js,
    "(({ AsyncLocalStorage }, reenter) => {"
    "  const storage = new AsyncLocalStorage();"
    "  return storage.run('outer', () => {"
    "    reenter(() => storage.enterWith('inner'));"
    "    return storage.getStore();"
    "  });"
    "})");
  assert(Ant_Embed_Call(js, probe, Ant_Embed_Undefined(), args, 2, &out));
  assert(StringIs(js, out, "inner"));
}

static void TestAsync(ant_t *js) {
  ant_value_t out = Ant_Embed_Undefined();

  ant_value_t promise = Ant_Embed_CreatePromise(js);
  assert(Ant_Embed_IsPromise(promise));
  assert(Ant_Embed_PromiseState(js, promise, &out) == ANT_EMBED_PROMISE_PENDING);
  assert(Ant_Embed_PromiseState(js, Ant_Embed_Null(), &out) == ANT_EMBED_PROMISE_INVALID);

  Set(js, Ant_Embed_Global(js), "hostPromise", promise);
  Eval(js, "globalThis.seen = []; hostPromise.then(v => seen.push(v))");
  Ant_Embed_ResolvePromise(js, promise, String(js, "resolved"));
  Ant_Embed_RunMicrotasks(js);

  assert(Ant_Embed_PromiseState(js, promise, &out) == ANT_EMBED_PROMISE_FULFILLED);
  assert(StringIs(js, out, "resolved"));
  assert(StringIs(js, Eval(js, "seen.join()"), "resolved"));

  ant_value_t rejected = Ant_Embed_CreatePromise(js);
  Ant_Embed_RejectPromise(js, rejected, Ant_Embed_FromNumber(7));
  assert(!Ant_Embed_Await(js, rejected, &out));
  assert(Ant_Embed_AsNumber(out) == 7);

  assert(Ant_Embed_Await(js, Ant_Embed_FromNumber(5), &out));
  assert(Ant_Embed_AsNumber(out) == 5);

  ant_value_t delayed = Eval(js, "new Promise(resolve => setTimeout(() => resolve('later'), 10))");
  assert(Ant_Embed_Await(js, delayed, &out));
  assert(StringIs(js, out, "later"));

  ant_value_t failing = Eval(js, "(async () => { await null; throw new Error('async failure') })()");
  assert(!Ant_Embed_Await(js, failing, &out));
  assert(StringIs(js, Get(js, out, "message"), "async failure"));

  Eval(js, "globalThis.order = []; setTimeout(() => order.push('b'), 20); setTimeout(() => order.push('a'), 5);"
           "queueMicrotask(() => order.push('micro')); order.push('sync')");
  Ant_Embed_RunLoop(js);
  assert(StringIs(js, Eval(js, "order.join()"), "sync,micro,a,b"));

  Eval(js, "globalThis.polled = false; setTimeout(() => { polled = true }, 5)");
  int turns = 0;
  while (Ant_Embed_Poll(js)) assert(++turns < 100000000);
  assert(Ant_Embed_ToBoolean(js, Eval(js, "polled")));
}

typedef struct {
  int resolved;
  int loaded;
} loader_counts_t;

static bool Resolve(ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result) {
  loader_counts_t *counts = data;
  counts->resolved++;
  assert(referrer != NULL);

  if (strcmp(specifier, "./math") == 0) *result = String(js, "app:math");
  else if (strcmp(specifier, "host:config") == 0) *result = String(js, "app:config");
  else if (strcmp(specifier, "host:denied") == 0) {
    *result = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_GENERIC, "denied by host", 14);
    return false;
  }

  return true;
}

static bool Load(ant_t *js, const char *key, void *data, ant_value_t *result) {
  loader_counts_t *counts = data;
  counts->loaded++;

  if (strcmp(key, "app:math") == 0) {
    *result = String(js, "export const square = x => x * x;");
    return true;
  }

  if (strcmp(key, "app:config") == 0) {
    *result = Ant_Embed_CreateObject(js);
    Set(js, *result, "limit", Ant_Embed_FromNumber(3));
    return true;
  }

  *result = Ant_Embed_CreateError(js, ANT_EMBED_ERROR_GENERIC, "unknown key", 11);
  return false;
}

static void TestBare(void) {
  ant_embed_options_t options = { .flags = ANT_EMBED_BARE };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);

  assert(Ant_Embed_AsNumber(Eval(js, "[1, 2, 3].map(x => x * 2).at(-1)")) == 6);
  assert(Ant_Embed_TypeOf(Eval(js, "typeof process === 'undefined' ? undefined : process")) == ANT_EMBED_TYPE_UNDEFINED);

  static const char untrusted[] = "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";
  ant_value_t out = Ant_Embed_Undefined();
  assert(!Ant_Embed_EvalModule(js, "sandbox/untrusted.mjs", 21, untrusted, sizeof(untrusted) - 1, &out));
  assert(Ant_Embed_IsError(out));

  loader_counts_t counts = {0};
  Ant_Embed_SetModuleLoader(js, Resolve, Load, &counts);

  static const char source[] =
    "import { square } from './math';"
    "import config from 'host:config';"
    "export const area = square(config.limit);";

  assert(Ant_Embed_EvalModule(js, "sandbox/main.mjs", 16, source, sizeof(source) - 1, &out));
  assert(Ant_Embed_AsNumber(Get(js, out, "area")) == 9);
  assert(counts.resolved == 2 && counts.loaded == 2);

  static const char denied[] = "import 'host:denied';";
  assert(!Ant_Embed_EvalModule(js, "sandbox/denied.mjs", 18, denied, sizeof(denied) - 1, &out));
  assert(StringIs(js, Get(js, out, "message"), "denied by host"));

  static const char dynamic[] =
    "export let seen = [];"
    "import('./math').then(m => seen.push(m.square(4)));"
    "import('host:unknown').catch(e => seen.push(e.constructor.name));";

  counts = (loader_counts_t){0};
  assert(Ant_Embed_EvalModule(js, "sandbox/dynamic.mjs", 19, dynamic, sizeof(dynamic) - 1, &out));
  for (int i = 0; i < 8; i++) Ant_Embed_RunMicrotasks(js);

  ant_value_t seen = Get(js, out, "seen");
  assert(Ant_Embed_ArrayLength(js, seen) == 2);
  assert(counts.resolved == 2 && counts.loaded == 0);

  static const char missing[] = "import 'node:fs';";
  assert(!Ant_Embed_EvalModule(js, "sandbox/missing.mjs", 19, missing, sizeof(missing) - 1, &out));
  assert(Ant_Embed_IsError(out));

  Ant_Embed_Destroy(js);
}

static __attribute__((noinline)) ant_t *CreateDeep(int depth) {
  volatile char pad[512];
  pad[0] = (char)depth;
  if (depth > 0) return CreateDeep(depth - 1 + pad[0] - (char)depth);
  return Ant_Embed_Create(NULL);
}

static ant_value_t Awaited(ant_t *js, const char *source) {
  ant_value_t out = Ant_Embed_Undefined();
  assert(Ant_Embed_Await(js, Eval(js, source), &out));
  return out;
}

static ant_value_t ImportVm(ant_t *js) {
  ant_value_t ns = Ant_Embed_Undefined();
  assert(Ant_Embed_Import(js, "node:vm", 7, &ns));
  return ns;
}

static void TestWeb(void) {
  static const char web_types[] =
    "[typeof ReadableStream, typeof WritableStream, typeof TransformStream, typeof CompressionStream,"
    " typeof TextDecoderStream, typeof CountQueuingStrategy, typeof TextEncoder, typeof URL, typeof URLSearchParams,"
    " typeof AbortController, typeof EventTarget, typeof DOMException, typeof structuredClone, typeof atob,"
    " typeof crypto.subtle].join()";
  static const char web_present[] =
    "function,function,function,function,function,function,function,function,function,"
    "function,function,function,function,function,object";
  static const char host_types[] =
    "[typeof process, typeof require, typeof fetch, typeof setTimeout, typeof Buffer, typeof addEventListener].join()";
  static const char host_absent[] = "undefined,undefined,undefined,undefined,undefined,undefined";

  ant_embed_options_t options = { .flags = ANT_EMBED_WEB };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);

  assert(StringIs(js, Eval(js, web_types), web_present));
  assert(StringIs(js, Eval(js, host_types), host_absent));

  ant_value_t out = Ant_Embed_Undefined();
  static const char untrusted[] = "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";
  assert(!Ant_Embed_EvalModule(js, "sandbox/untrusted.mjs", 21, untrusted, sizeof(untrusted) - 1, &out));
  assert(Ant_Embed_IsError(out));

  assert(StringIs(js, Awaited(js,
    "(async () => {"
    "  const chunks = [];"
    "  await new ReadableStream({ start(c) { c.enqueue(new TextEncoder().encode('ant '.repeat(64))); c.close() } })"
    "    .pipeThrough(new CompressionStream('gzip')).pipeThrough(new DecompressionStream('gzip'))"
    "    .pipeThrough(new TextDecoderStream()).pipeTo(new WritableStream({ write(c) { chunks.push(c) } }));"
    "  return chunks.join('') === 'ant '.repeat(64) ? 'ok' : 'bad';"
    "})()"), "ok"));

  assert(StringIs(js, Awaited(js,
    "(async () => {"
    "  const key = await crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, ['sign', 'verify']);"
    "  const mac = await crypto.subtle.sign('HMAC', key, new Uint8Array(8));"
    "  return [key.usages.join('+'), mac.byteLength, await crypto.subtle.verify('HMAC', key, mac, new Uint8Array(8))].join();"
    "})()"), "sign+verify,32,true"));

  assert(StringIs(js, Eval(js,
    "(() => { try { structuredClone(() => {}) } catch (e) {"
    "  return [e instanceof DOMException, e.name].join() } })()"), "true,DataCloneError"));
  assert(StringIs(js, Eval(js,
    "(() => { const seen = []; const ws = new WritableStream({ start(c) { seen.push(c.signal instanceof AbortSignal) } });"
    "  const ac = new AbortController(); ac.signal.addEventListener('abort', () => seen.push(ac.signal.reason.name));"
    "  ac.abort(); return seen.join() })()"), "true,AbortError"));
  assert(StringIs(js, Eval(js, "new URL('/b?x=1', 'https://a.test').searchParams.get('x') + atob(btoa('!'))"), "1!"));

  ant_value_t run = Get(js, ImportVm(js), "runInNewContext");
  ant_value_t probe = Ant_Embed_CreateString(js, web_types, sizeof(web_types) - 1);
  assert(Ant_Embed_Call(js, run, Ant_Embed_Undefined(), &probe, 1, &out));
  assert(StringIs(js, out, web_present));

  static const char realms[] =
    "(vm => {"
    "  const a = vm.createContext({}), b = vm.createContext({});"
    "  vm.runInContext('ReadableStream.prototype.mark = URL.prototype.mark = AbortSignal.prototype.mark = 1', a);"
    "  const inner = vm.runInContext('[new ReadableStream() instanceof ReadableStream,"
    "    Object.getPrototypeOf(new ReadableStream().getReader()) === ReadableStreamDefaultReader.prototype,"
    "    new ReadableStream().mark, new URL(\"a:b\").mark, new AbortController().signal.mark].join()', a);"
    "  const other = vm.runInContext('[ReadableStream.prototype.mark, URL.prototype.mark, AbortSignal.prototype.mark].join()', b);"
    "  const outer = [ReadableStream.prototype.mark, URL.prototype.mark, AbortSignal.prototype.mark].join();"
    "  const foreign = vm.runInContext('new ReadableStream()', a);"
    "  return [inner, other, outer, foreign instanceof ReadableStream, typeof foreign.getReader().read].join('|');"
    "})";
  ant_value_t vm = Get(js, ImportVm(js), "default");
  assert(Ant_Embed_Call(js, Eval(js, realms), Ant_Embed_Undefined(), &vm, 1, &out));
  assert(StringIs(js, out, "true,true,1,1,1|,,|,,|false|function"));

  for (int i = 0; i < 64; i++) {
    assert(Ant_Embed_Call(js, run, Ant_Embed_Undefined(), &probe, 1, &out));
    assert(StringIs(js, out, web_present));
  }
  assert(StringIs(js, Eval(js, web_types), web_present));

  Ant_Embed_Destroy(js);

  options.flags = ANT_EMBED_BARE;
  js = Ant_Embed_Create(&options);
  assert(js);

  assert(StringIs(js, Eval(js, "[typeof ReadableStream, typeof URL, typeof atob, typeof crypto].join()"),
    "undefined,undefined,undefined,undefined"));
  run = Get(js, ImportVm(js), "runInNewContext");
  probe = Ant_Embed_CreateString(js, "[typeof ReadableStream, typeof atob, typeof Array].join()", 57);
  assert(Ant_Embed_Call(js, run, Ant_Embed_Undefined(), &probe, 1, &out));
  assert(StringIs(js, out, "undefined,undefined,function"));

  ant_value_t crypto = Ant_Embed_Undefined();
  assert(Ant_Embed_Import(js, "node:crypto", 11, &crypto));
  ant_value_t sign = Eval(js,
    "(async crypto => {"
    "  const key = await crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, ['sign']);"
    "  return key.usages.join() + (await crypto.subtle.sign('HMAC', key, new Uint8Array(8))).byteLength;"
    "})");
  ant_value_t webcrypto = Get(js, crypto, "webcrypto");
  assert(Ant_Embed_Call(js, sign, Ant_Embed_Undefined(), &webcrypto, 1, &out));
  assert(Ant_Embed_Await(js, out, &out));
  assert(StringIs(js, out, "sign32"));

  Ant_Embed_Destroy(js);
}

static void TestStackBase(void) {
  ant_t *js = CreateDeep(32);
  assert(js);

  ant_value_t kept = Eval(js, "({ survivor: 'above the creation frame' })");
  for (int i = 0; i < 3; i++) {
    Eval(js, "for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })");
    Ant_Embed_CollectGarbage(js);
  }

  assert(StringIs(js, Get(js, kept, "survivor"), "above the creation frame"));
  Ant_Embed_Destroy(js);
}

#ifndef _WIN32
static uint64_t NowMs(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static void *InterruptLater(void *arg) {
  usleep(30000);
  Ant_Embed_Interrupt(arg);
  return NULL;
}

static bool EvalInterrupted(ant_t *js, const char *source) {
  pthread_t watchdog;
  assert(pthread_create(&watchdog, NULL, InterruptLater, js) == 0);

  ant_value_t out = Ant_Embed_Undefined();
  bool ok = Ant_Embed_Eval(js, source, strlen(source), &out);
  pthread_join(watchdog, NULL);

  return !ok && Ant_Embed_IsInterrupt(out);
}

static bool Spin(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  static const char source[] = "for (;;) {}";
  ant_value_t out = Ant_Embed_Undefined();

  bool ok = Ant_Embed_Eval(js, source, sizeof(source) - 1, &out);
  *(bool *)call->data = !ok && Ant_Embed_IsInterrupt(out);
  *result = Ant_Embed_FromNumber(1);

  return true;
}

static void TestInterrupt(void) {
  ant_embed_options_t options = { .flags = ANT_EMBED_INTERRUPTIBLE };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);

  assert(EvalInterrupted(js, "while (true) {}"));
  assert(Ant_Embed_AsNumber(Eval(js, "1 + 1")) == 2);

  assert(EvalInterrupted(js, "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }"));
  assert(EvalInterrupted(js, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);"));
  assert(Ant_Embed_AsNumber(Eval(js, "[1, 2, 3].length")) == 3);

  bool inner = false;
  Set(js, Ant_Embed_Global(js), "spin", Ant_Embed_CreateFunction(js, "spin", 4, 0, Spin, &inner, NULL));
  assert(EvalInterrupted(js, "spin(); globalThis.afterSpin = true"));
  assert(inner);
  assert(Ant_Embed_TypeOf(Eval(js, "globalThis.afterSpin")) == ANT_EMBED_TYPE_UNDEFINED);

  Eval(js, "globalThis.cell = new Int32Array(new SharedArrayBuffer(4))");
  uint64_t started = NowMs();
  assert(EvalInterrupted(js, "Atomics.wait(cell, 0, 0, 5000)"));
  assert(NowMs() - started < 2500);
  assert(EvalInterrupted(js, "Atomics.wait(cell, 0, 0)"));
  assert(StringIs(js, Eval(js, "Atomics.wait(cell, 0, 0, 1)"), "timed-out"));

  Eval(js, "Promise.resolve().then(() => { for (;;) {} }); 0");
  pthread_t watchdog;
  assert(pthread_create(&watchdog, NULL, InterruptLater, js) == 0);
  Ant_Embed_RunMicrotasks(js);
  pthread_join(watchdog, NULL);
  assert(Ant_Embed_AsNumber(Eval(js, "2 + 2")) == 4);

  ant_value_t out = Ant_Embed_Undefined();
  Ant_Embed_Interrupt(js);
  assert(!Ant_Embed_Eval(js, "for (;;) {}", 11, &out) && Ant_Embed_IsInterrupt(out));
  Ant_Embed_Interrupt(js);
  Ant_Embed_ClearInterrupt(js);
  assert(Ant_Embed_AsNumber(Eval(js, "3 + 3")) == 6);
  assert(!Ant_Embed_IsInterrupt(Eval(js, "new Error('plain')")));

  Ant_Embed_Destroy(js);

  js = Ant_Embed_Create(NULL);
  assert(js);
  Ant_Embed_Interrupt(js);
  assert(Ant_Embed_AsNumber(Eval(js, "let n = 0; for (let i = 0; i < 10; i++) n += i; n")) == 45);
  Ant_Embed_Destroy(js);
}

typedef struct {
  int calls;
  bool promise;
  char message[32];
} uncaught_log_t;

static void RecordUncaught(ant_t *js, ant_value_t promise, ant_value_t reason, void *data) {
  uncaught_log_t *log = data;
  size_t len = 0;
  const char *message = Ant_Embed_StringData(js, Get(js, reason, "message"), &len);

  log->calls++;
  log->promise = Ant_Embed_IsPromise(promise);
  snprintf(log->message, sizeof(log->message), "%.*s", (int)len, message ? message : "");
  assert(Ant_Embed_AsNumber(Eval(js, "20 + 1")) == 21);
}

static void TestUncaughtIn(ant_t *js, bool timers) {
  uncaught_log_t log = {0};
  Ant_Embed_SetUncaughtHandler(js, RecordUncaught, &log);

  Eval(js, "Promise.reject(new Error('oopsie')); 0");
  Ant_Embed_RunLoop(js);
  assert(log.calls == 1 && log.promise && strcmp(log.message, "oopsie") == 0);

  Eval(js, "Promise.reject(new Error('caught')).catch(() => {}); 0");
  Ant_Embed_RunLoop(js);
  assert(log.calls == 1);

  if (timers) {
    Eval(js, "setTimeout(() => { throw new Error('later') }, 0); 0");
    Ant_Embed_RunLoop(js);
    assert(log.calls == 2 && !log.promise && strcmp(log.message, "later") == 0);
  }

  Ant_Embed_SetUncaughtHandler(js, NULL, NULL);
  Eval(js, "Promise.reject(new Error('expected on stderr')); 0");
  Ant_Embed_RunLoop(js);

  assert(log.calls == (timers ? 2 : 1));
  assert(Ant_Embed_AsNumber(Eval(js, "4 + 4")) == 8);
}

static void TestUncaught(void) {
  ant_embed_options_t bare = { .flags = ANT_EMBED_BARE };
  ant_t *js = Ant_Embed_Create(&bare);
  assert(js);
  TestUncaughtIn(js, false);
  Ant_Embed_Destroy(js);

  js = Ant_Embed_Create(NULL);
  assert(js);
  TestUncaughtIn(js, true);
  Ant_Embed_Destroy(js);
}

static bool EvalHitsHeapLimit(ant_t *js, const char *source) {
  ant_value_t out = Ant_Embed_Undefined();
  if (Ant_Embed_Eval(js, source, strlen(source), &out)) return false;
  assert(Ant_Embed_IsHeapLimit(js, out));
  return Ant_Embed_IsInterrupt(out) && StringIs(js, Get(js, out, "code"), "ERR_HEAP_LIMIT_EXCEEDED");
}

static void TestHeapLimitIn(ant_t *js, bool buffers) {
  assert(Ant_Embed_AsNumber(Eval(js, "let n = 0; for (let i = 0; i < 2000000; i++) n += [i, { i }].length; n")) == 4000000);

  assert(EvalHitsHeapLimit(js, "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"));
  assert(Ant_Embed_AsNumber(Eval(js, "1 + 1")) == 2);

  assert(EvalHitsHeapLimit(js, "(() => { const keep = []; for (;;) keep.push({ a: keep.length, b: {} }) })()"));
  assert(EvalHitsHeapLimit(js, "(() => { const keep = []; for (;;) keep.push('x'.repeat(65536) + keep.length) })()"));
  if (buffers) assert(EvalHitsHeapLimit(js, "(() => { const keep = []; for (;;) keep.push(new Uint8Array(1 << 20)) })()"));

  assert(EvalHitsHeapLimit(js,
    "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()"));
  assert(Ant_Embed_TypeOf(Eval(js, "globalThis.caught")) == ANT_EMBED_TYPE_UNDEFINED);

  ant_value_t out = Ant_Embed_Undefined();
  Ant_Embed_Interrupt(js);
  assert(!Ant_Embed_Eval(js, "for (;;) {}", 11, &out) && Ant_Embed_IsInterrupt(out));
  assert(StringIs(js, Get(js, out, "code"), "ERR_SCRIPT_EXECUTION_INTERRUPTED"));
  assert(Ant_Embed_AsNumber(Eval(js, "2 + 3")) == 5);
}

static void TestHeapLimitThrash(void) {
  ant_embed_options_t options = { .flags = ANT_EMBED_BARE, .heap_limit = (size_t)256 << 20 };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);

  assert(EvalHitsHeapLimit(js,
    "(() => { const keep = []; globalThis.held = 0;"
    "  for (;;) {"
    "    keep.push(new Array(131072).fill(0)); globalThis.held = keep.length;"
    "    if (keep.length < 232) continue;"
    "    for (let i = 0; i < 500000; i++) globalThis.junk = [i];"
    "  } })()"));

  double held = Ant_Embed_AsNumber(Eval(js, "held"));
  assert(held >= 232 && held <= 253);
  assert(Ant_Embed_AsNumber(Eval(js, "1 + 1")) == 2);

  Ant_Embed_Destroy(js);
}

static void TestHeapLimit(void) {
  ant_embed_options_t options = { .heap_limit = (size_t)64 << 20 };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);
  TestHeapLimitIn(js, true);
  Ant_Embed_Destroy(js);

  options.flags = ANT_EMBED_BARE;
  js = Ant_Embed_Create(&options);
  assert(js);
  TestHeapLimitIn(js, false);
  Ant_Embed_Destroy(js);

  options.flags = ANT_EMBED_EXCEPTION_RECORDS;
  options.heap_limit = (size_t)92 << 20;
  js = Ant_Embed_Create(&options);
  assert(js);
  ant_value_t first, second, plain;
  const char *source = "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()";
  assert(!Ant_Embed_Eval(js, source, strlen(source), &first));
  assert(Ant_Embed_IsHeapLimit(js, first));
  ant_embed_handle_t saved = Ant_Embed_Retain(js, first);
  assert(saved);
  source = "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()";
  assert(!Ant_Embed_Eval(js, source, strlen(source), &second));
  assert(Ant_Embed_IsHeapLimit(js, second));
  source = "throw new Error('plain')";
  assert(!Ant_Embed_Eval(js, source, strlen(source), &plain));
  assert(!Ant_Embed_IsHeapLimit(js, plain));
  assert(StringIs(js, Get(js, Ant_Embed_ExceptionValue(js, plain), "message"), "plain"));
  Ant_Embed_Release(js, saved);
  Ant_Embed_Destroy(js);
}

static ant_t *created_on_signal_stack = (ant_t *)1;

static void CreateOnSignalStack(int signal_number) {
  (void)signal_number;
  created_on_signal_stack = Ant_Embed_Create(NULL);
}

static void TestForeignStack(void) {
  enum { ALTERNATE_STACK_SIZE = 1 << 20 };
  stack_t alternate = { .ss_sp = malloc(ALTERNATE_STACK_SIZE), .ss_size = ALTERNATE_STACK_SIZE };
  stack_t previous;
  assert(alternate.ss_sp && sigaltstack(&alternate, &previous) == 0);

  struct sigaction action = { .sa_handler = CreateOnSignalStack, .sa_flags = SA_ONSTACK };
  struct sigaction restore;
  sigemptyset(&action.sa_mask);
  assert(sigaction(SIGUSR1, &action, &restore) == 0);

  raise(SIGUSR1);
  assert(created_on_signal_stack == NULL);

  sigaction(SIGUSR1, &restore, NULL);
  sigaltstack(&previous, NULL);
  free(alternate.ss_sp);
}
#endif

static void TestDiagnostics(void) {
  ant_t *plain_js = Ant_Embed_Create(&(ant_embed_options_t){ .flags = ANT_EMBED_BARE });
  assert(plain_js);
  ant_value_t plain_error;
  const char *plain_source = "(function ordinary() { throw new Error('plain') })()";
  assert(!Ant_Embed_Eval(plain_js, plain_source, strlen(plain_source), &plain_error));
  assert(Ant_Embed_IsError(plain_error));
  ant_embed_diagnostics_t *plain_snapshot = Ant_Embed_CaptureDiagnostics(plain_js, plain_error);
  assert(plain_snapshot && plain_snapshot->frame_count > 0);
  assert(strcmp(plain_snapshot->frames[0].function_name, "ordinary") == 0);
  Ant_Embed_FreeDiagnostics(plain_snapshot);
  Ant_Embed_Destroy(plain_js);

  ant_embed_options_t options = { .flags = ANT_EMBED_BARE | ANT_EMBED_EXCEPTION_RECORDS };
  ant_t *js = Ant_Embed_Create(&options);
  assert(js);
  ant_value_t exception;
  const char *source = "(function saved() { throw 'first' })()";
  assert(!Ant_Embed_Eval(js, source, strlen(source), &exception));
  assert(!Ant_Embed_IsInterrupt(exception));
  assert(!Ant_Embed_IsHeapLimit(js, exception));
  ant_embed_handle_t retained = Ant_Embed_Retain(js, exception);
  assert(retained);
  Eval(js, "globalThis.reads = 0");
  assert(StringIs(js, Ant_Embed_ExceptionValue(js, exception), "first"));
  source = "throw { get stack() { reads++; throw 1 }, toString() { reads++; throw 2 } }";
  ant_value_t second;
  assert(!Ant_Embed_Eval(js, source, strlen(source), &second));
  ant_embed_diagnostics_t *plain = Ant_Embed_CaptureDiagnostics(js, second);
  assert(plain && strcmp(plain->message, "uncaught exception") == 0);
  assert(Ant_Embed_AsNumber(Eval(js, "reads")) == 0);
  Ant_Embed_FreeDiagnostics(plain);
  Ant_Embed_CollectGarbage(js);
  exception = Ant_Embed_HandleValue(js, retained);
  ant_embed_diagnostics_t *snapshot = Ant_Embed_CaptureDiagnostics(js, exception);
  assert(snapshot && snapshot->frame_count > 0 && !snapshot->truncated);
  assert(strcmp(snapshot->message, "first") == 0);
  assert(strcmp(snapshot->frames[0].function_name, "saved") == 0);
  Ant_Embed_Release(js, retained);
  Ant_Embed_Destroy(js);
  assert(snapshot->message_len == 5 && memcmp(snapshot->message, "first", 5) == 0);
  assert(strcmp(snapshot->frames[0].function_name, "saved") == 0);
  Ant_Embed_FreeDiagnostics(snapshot);
  Ant_Embed_FreeDiagnostics(NULL);
}

int main(void) {
  ant_t *js = Ant_Embed_Create(NULL);
  assert(js);

  assert(Ant_Embed_GetData(js) == NULL);
  Ant_Embed_SetData(js, &finalized);
  assert(Ant_Embed_GetData(js) == &finalized);

  TestValues(js);
  TestErrors(js);
  TestObjects(js);
  TestFunctions(js);
  TestHandles(js);
  TestSourceLifetime(js);
  TestModules(js);
  TestAsyncContextReentry(js);
  TestAsync(js);

  Ant_Embed_Destroy(js);

  TestFinalizers();
  TestBare();
  TestWeb();
  TestStackBase();
  TestDiagnostics();

#ifndef _WIN32
  TestInterrupt();
  TestUncaught();
  TestHeapLimit();
  TestHeapLimitThrash();
  TestForeignStack();
#endif

  puts("embed: ok");
  return 0;
}
