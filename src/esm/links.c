#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "shapes.h"
#include "esm/links.h"
#include "esm/loader.h"
#include "ant.h"
#include "errors.h"
#include "props.h"
#include "arrays.h"
#include "protectors.h"
#include "silver/engine.h"

enum { LINK_TARGET, LINK_NAME, LINK_FIELDS };
enum { ORIGIN_MODULE, ORIGIN_NAME, ORIGIN_IS_STAR, ORIGIN_FIELDS };
enum { IMPORT_IS_DEFAULT = 1 << 0, IMPORT_IS_NAMESPACE = 1 << 1 };

typedef struct {
  ant_value_t module;
  const char *name;
} link_origin_t;

typedef struct {
  esm_link_t *items;
  int count, cap;
  bool failed;
} link_list_t;

typedef struct {
  ant_t *js;
  ant_value_t *changed;
  int count, cap;
} link_run_t;

static ant_value_t link_name_value(const char *interned) {
  return Ant_Value_FromNumber((double)(uintptr_t)interned);
}

static const char *link_value_name(ant_value_t value) {
  return (const char *)(uintptr_t)Ant_Value_AsNumberUnchecked(value);
}

static bool link_is_default(const char *name, size_t len) {
  return len == 7 && memcmp(name, "default", 7) == 0;
}

static bool link_is_namespace(ant_value_t ns) {
  return vtype(ns) == kTypeObject && js_check_brand(ns, BRAND_MODULE_NAMESPACE);
}

static ant_value_t link_state(ant_t *js, ant_value_t ns) {
  ant_value_t state = js_get_slot(ns, SLOT_DATA);
  if (is_object_type(state)) return state;
  state = Ant_Object_CreateBare(js);
  js_set_slot_wb(js, ns, SLOT_DATA, state);
  return state;
}

static ant_value_t link_peek(ant_value_t ns, internal_slot_t slot) {
  ant_value_t state = js_get_slot(ns, SLOT_DATA);
  return is_object_type(state) ? js_get_slot(state, slot) : Ant_Value_Undefined;
}

static ant_value_t link_table(ant_t *js, ant_value_t ns, internal_slot_t slot, bool array) {
  ant_value_t holder = link_state(js, ns), table = js_get_slot(holder, slot);
  if (is_object_type(table)) return table;
  table = array ? Ant_Array_Create(js) : Ant_Object_CreateBare(js);
  js_set_slot_wb(js, holder, slot, table);
  return table;
}

static bool link_find(ant_value_t table, const char *name, ant_value_t *out) {
  ant_object_t *ptr = is_object_type(table) ? js_obj_ptr(js_as_obj(table)) : NULL;
  int32_t slot = ptr && ptr->shape ? ant_shape_lookup_interned(ptr->shape, name) : -1;
  if (slot < 0) return false;
  *out = ant_object_prop_get_unchecked(ptr, (uint32_t)slot);
  return true;
}

static void link_put(ant_t *js, ant_value_t table, const char *name, ant_value_t value) {
  mkprop_interned_attrs_impl(js, table, name, strlen(name), value, ANT_PROP_ATTR_DEFAULT, 0);
}

static void link_list_add(link_list_t *list, esm_link_t link) {
  if (list->count == list->cap) {
    int cap = list->cap ? list->cap * 2 : 8;
    esm_link_t *items = realloc(list->items, (size_t)cap * sizeof(*items));
    if (!items) { list->failed = true; return; }
    list->items = items;
    list->cap = cap;
  }
  list->items[list->count++] = link;
}

static bool link_spec_is_named(const sv_ast_t *spec) {
  return spec && spec->type == N_IMPORT_SPEC && ast_right(spec) && ast_right(spec)->type == N_IDENT;
}

static bool link_find_import(sv_ast_t *program, const sv_ast_t *local, esm_link_t *link) {
  for (int i = 0; i < ast_argc(program); i++) {
    const sv_ast_t *stmt = ast_arg(program, i);
    if (!stmt || stmt->type != N_IMPORT_DECL) continue;
    for (int j = 0; j < ast_argc(stmt); j++) {
      const sv_ast_t *spec = ast_arg(stmt, j);
      if (!link_spec_is_named(spec) || ast_len(ast_right(spec)) != ast_len(local)) continue;
      if (memcmp(ast_str(ast_right(spec)), ast_str(local), ast_len(local)) != 0) continue;
      link->request = i;
      if (spec->flags & IMPORT_IS_NAMESPACE) {
        link->kind = ESM_LINK_NAMESPACE;
        return true;
      }
      bool named = !(spec->flags & IMPORT_IS_DEFAULT) && ast_left(spec) && ast_left(spec)->type == N_IDENT;
      link->from = named ? ast_str(ast_left(spec)) : "default";
      link->from_len = named ? ast_len(ast_left(spec)) : 7;
      return true;
    }
  }
  return false;
}

int esm_links_collect(sv_ast_t *program, esm_link_t **out) {
  link_list_t list = {0};
  for (int i = 0; i < ast_argc(program); i++) {
    const sv_ast_t *stmt = ast_arg(program, i);
    if (!stmt || stmt->type != N_EXPORT || (stmt->flags & (EX_DEFAULT | EX_DECL))) continue;
    bool from = stmt->flags & EX_FROM;
    if ((stmt->flags & EX_STAR) && !(stmt->flags & EX_NAMESPACE)) {
      link_list_add(&list, (esm_link_t){.kind = ESM_LINK_STAR, .request = i});
      continue;
    }
    for (int j = 0; j < ast_argc(stmt); j++) {
      const sv_ast_t *spec = ast_arg(stmt, j);
      if (!link_spec_is_named(spec)) continue;
      esm_link_t link = {.kind = ESM_LINK_NAME, .request = i, .name = ast_str(ast_right(spec)), .name_len = ast_len(ast_right(spec))};
      if (stmt->flags & EX_NAMESPACE) link.kind = ESM_LINK_NAMESPACE;
      else if (!ast_left(spec) || ast_left(spec)->type != N_IDENT) continue;
      else if (from) {
        link.from = ast_str(ast_left(spec));
        link.from_len = ast_len(ast_left(spec));
      } else if (!link_find_import(program, ast_left(spec), &link)) continue;
      link_list_add(&list, link);
    }
  }
  *out = list.items;
  if (!list.failed) return list.count;
  free(list.items);
  *out = NULL;
  return -1;
}

static bool link_pending(ant_t *js, ant_value_t ns, const char *name) {
  ant_value_t entry;
  return link_find(link_peek(ns, SLOT_MODULE_PENDING), name, &entry) && entry == Ant_Value_True;
}

static void link_set_pending(ant_t *js, ant_value_t ns, const char *name, bool pending) {
  if (link_pending(js, ns, name) == pending) return;
  ant_value_t table = link_table(js, ns, SLOT_MODULE_PENDING, false), count = js_get_slot(table, SLOT_DATA);
  double left = (vtype(count) == kTypeNumber ? Ant_Value_AsNumberUnchecked(count) : 0) + (pending ? 1 : -1);
  link_put(js, table, name, Ant_Value_FromBool(pending));
  if (pending) js->modules.uninitialized_exports++;
  else js->modules.uninitialized_exports--;
  js_set_slot(table, SLOT_DATA, Ant_Value_FromNumber(left));
  if (left == 0) js_set_slot(link_state(js, ns), SLOT_MODULE_PENDING, Ant_Value_Undefined);
}

void esm_export_mark_pending(ant_t *js, ant_value_t ns, const char *name, size_t len) {
  const char *interned = intern_string(js, name, len);
  if (interned) link_set_pending(js, ns, interned, true);
}

static bool link_origin_of(ant_t *js, ant_value_t ns, const char *name, link_origin_t *origin, bool *star) {
  *origin = (link_origin_t){.module = ns, .name = name};
  *star = false;
  ant_value_t entry;
  if (!link_is_namespace(ns) || !link_find(link_peek(ns, SLOT_MODULE_ORIGINS), name, &entry) || entry == Ant_Value_False) return false;
  if (!is_object_type(entry)) {
    origin->name = NULL;
    *star = true;
    return true;
  }
  origin->module = js_arr_get(js, entry, ORIGIN_MODULE);
  origin->name = link_value_name(js_arr_get(js, entry, ORIGIN_NAME));
  *star = js_arr_get(js, entry, ORIGIN_IS_STAR) == Ant_Value_True;
  return true;
}

static bool link_is_unresolved(ant_t *js, ant_value_t ns, const char *name) {
  ant_value_t entry;
  return link_is_namespace(ns) && link_find(link_peek(ns, SLOT_MODULE_ORIGINS), name, &entry) && entry == Ant_Value_False;
}

void esm_links_declare(ant_t *js, ant_value_t ns, const esm_link_t *links, int count) {
  for (int i = 0; i < count; i++) {
    if (links[i].kind == ESM_LINK_STAR) continue;
    const char *name = intern_string(js, links[i].name, links[i].name_len);
    if (name) link_put(js, link_table(js, ns, SLOT_MODULE_ORIGINS, false), name, Ant_Value_False);
  }
}

static bool link_origin_same(link_origin_t a, link_origin_t b) {
  return a.module == b.module && a.name == b.name;
}

static void link_set_origin(ant_t *js, ant_value_t ns, const char *name, link_origin_t origin, bool star) {
  ant_value_t entry = Ant_Value_Null;
  if (origin.name) {
    const ant_value_t fields[ORIGIN_FIELDS] = {origin.module, link_name_value(origin.name), Ant_Value_FromBool(star)};
    entry = js_mkarr_dense_literal(js, fields, ORIGIN_FIELDS);
  }
  link_put(js, link_table(js, ns, SLOT_MODULE_ORIGINS, false), name, entry);
}

static bool link_awaits_origin(ant_value_t ns, const char *name) {
  ant_value_t state = js_get_slot(ns, SLOT_DATA), entry;
  if (!is_object_type(state)) return false;
  if (link_find(js_get_slot(state, SLOT_MODULE_ORIGINS), name, &entry) && is_object_type(entry)) {
    int count;
    const ant_value_t *fields = array_dense_view(js_obj_ptr(js_as_obj(entry)), &count);
    if (!link_is_namespace(fields[ORIGIN_MODULE])) return false;
    name = link_value_name(fields[ORIGIN_NAME]);
    state = js_get_slot(fields[ORIGIN_MODULE], SLOT_DATA);
    if (!is_object_type(state)) return false;
  }
  return link_find(js_get_slot(state, SLOT_MODULE_PENDING), name, &entry) && entry == Ant_Value_True;
}

bool esm_export_is_pending(ant_t *js, ant_value_t ns, const char *name, size_t len) {
  if (!js->modules.uninitialized_exports || !link_is_namespace(ns)) return false;
  const char *interned = intern_string(js, name, len);
  return interned && link_awaits_origin(ns, interned);
}

ant_value_t esm_export_pending_error(ant_t *js, const char *name, size_t len) {
  return js_mkerr_typed(js, JS_ERR_REFERENCE, "Cannot access '%.*s' before initialization", (int)len, name);
}

bool esm_has_export(
  ant_t *js,
  ant_value_t ns,
  const char *name,
  size_t len
) {
  if (!is_object_type(ns)) return false;

  ant_value_t as_obj = js_as_obj(ns);
  if (is_proxy(as_obj)) return false;
  if (lkp(js, as_obj, name, len).obj) return true;

  prop_meta_t meta;
  return lookup_string_prop_meta(js, as_obj, name, len, &meta);
}

ant_value_t esm_missing_export_error(ant_t *js, ant_value_t ns, const char *name, size_t len) {
  const char *display_name = js_module_ctx_filename(js_get_slot(ns, SLOT_MODULE_CTX));
  if (!display_name) display_name = "<unknown>";
  return js_mkerr_typed(js, JS_ERR_SYNTAX, "The requested module '%s' does not provide an export named '%.*s'", display_name, (int)len, name);
}

ant_value_t esm_import_default(ant_t *js, ant_value_t ns) {
  if (vtype(ns) != kTypeObject) return ns;
  ant_value_t value = js_get_slot(ns, SLOT_DEFAULT);
  if (vtype(value) != kTypeUndefined) return value;
  if (esm_export_is_pending(js, ns, "default", 7) || js_get_slot(ns, SLOT_MODULE_LOADING) == Ant_Value_False)
    return esm_export_pending_error(js, "default", 7);
  if (js_try_get_own_data_prop(js, ns, "default", 7, &value) && vtype(value) == kTypeUndefined) return value;
  return ns;
}

ant_value_t esm_import_undefined(
  ant_t *js, ant_value_t ns, const char *name, uint32_t len
) {
  bool known = false;
  if (vtype(ns) == kTypeObject) {
    const ant_object_t *ptr = js_obj_ptr(js_as_obj(ns));
    known = ptr->shape && ant_shape_lookup_interned(ptr->shape, name) >= 0;
    if (js->modules.uninitialized_exports && link_is_namespace(ns) && link_awaits_origin(ns, name)) return esm_export_pending_error(js, name, len);
  }
  known = known || esm_has_export(js, ns, name, len);
  bool loading = vtype(js_get_slot(ns, SLOT_MODULE_LOADING)) == kTypeBool;
  if (loading && esm_awaits_unread_export(js, ns, name, known)) return esm_export_pending_error(js, name, len);
  if (known || loading) return Ant_Value_Undefined;
  return esm_missing_export_error(js, ns, name, len);
}

static bool link_list_push(ant_t *js, ant_value_t list, ant_value_t target, const char *name) {
  ant_value_t key = name ? link_name_value(name) : Ant_Value_Undefined;
  for (ant_offset_t i = 0, count = js_arr_len(js, list); i < count; i += LINK_FIELDS)
    if (js_arr_get(js, list, i + LINK_TARGET) == target && js_arr_get(js, list, i + LINK_NAME) == key) return false;
  js_arr_push(js, list, target);
  js_arr_push(js, list, key);
  return true;
}

static ant_value_t link_named_list(ant_t *js, ant_value_t table, const char *name) {
  ant_value_t list;
  if (link_find(table, name, &list)) return list;
  list = Ant_Array_Create(js);
  link_put(js, table, name, list);
  return list;
}

static void link_unsubscribe(ant_t *js, link_origin_t origin, ant_value_t ns, const char *name) {
  ant_value_t list;
  if (!origin.name || !link_is_namespace(origin.module) || !link_find(js_get_slot(origin.module, SLOT_DATA), origin.name, &list)) return;
  ant_offset_t last = js_arr_len(js, list) - LINK_FIELDS;
  for (ant_offset_t i = 0; i <= last; i += LINK_FIELDS) {
    if (js_arr_get(js, list, i + LINK_TARGET) != ns || js_arr_get(js, list, i + LINK_NAME) != link_name_value(name)) continue;
    for (ant_offset_t j = 0; j < LINK_FIELDS; j++) js_arr_set_index(js, list, i + j, js_arr_get(js, list, last + j));
    js_arr_set_dense_length(js, list, last);
    return;
  }
}

static ant_value_t link_uninitialized_getter(ant_params_t) {
  size_t len;
  const char *name = js_getstr(js, js_func_data(call_func), &len);
  return esm_export_pending_error(js, name, len);
}

static const ant_shape_prop_t *link_guarded(const ant_object_t *ptr, uint32_t slot) {
  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, slot);
  return prop && prop->type == ANT_SHAPE_KEY_STRING && prop->has_getter ? prop : NULL;
}

void esm_guard_exports(ant_t *js, ant_value_t ns) {
  if (!js->modules.uninitialized_exports || !link_is_namespace(ns)) return;
  ant_object_t *ptr = js_obj_ptr(js_as_obj(ns));
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, ns);
  for (uint32_t slot = 0; slot < ant_shape_count(ptr->shape); slot++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, slot);
    if (!prop || prop->type != ANT_SHAPE_KEY_STRING || prop->has_getter || !link_awaits_origin(ns, prop->key.interned)) continue;
    const char *name = prop->key.interned;
    size_t len = intern_length(name);
    ant_value_t getter = js_make_data_cfunc(js, js_mkstr(js, name, len), link_uninitialized_getter);
    if (is_err(getter)) return;
    js_set_accessor_desc(js, js_as_obj(ns), name, len, getter, Ant_Value_Undefined, JS_DESC_E);
    if (!ptr->flags.is_exotic) js_obj_mark_exotic(ptr);
  }
}

void esm_release_guard(ant_value_t ns) {
  ant_object_t *ptr = link_is_namespace(ns) ? js_obj_ptr(js_as_obj(ns)) : NULL;
  if (!ptr || !ptr->flags.is_exotic) return;
  for (uint32_t slot = 0; slot < ant_shape_count(ptr->shape); slot++) if (link_guarded(ptr, slot)) return;
  js_obj_clear_exotic(ptr);
}

ant_value_t esm_check_initialized(ant_t *js, ant_value_t obj, const char *interned) {
  if (!link_is_namespace(obj)) return Ant_Value_Undefined;
  const ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  int32_t found = interned ? ant_shape_lookup_interned(ptr->shape, interned) : -1;
  if (interned && (found < 0 || !link_guarded(ptr, (uint32_t)found))) return Ant_Value_Undefined;
  for (uint32_t slot = 0; !interned && slot < ant_shape_count(ptr->shape); slot++) {
    const ant_shape_prop_t *prop = link_guarded(ptr, slot);
    if (prop) interned = prop->key.interned;
  }
  return interned ? esm_export_pending_error(js, interned, intern_length(interned)) : Ant_Value_Undefined;
}

static bool link_unguard(ant_t *js, ant_value_t ns, const char *name) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(ns));
  int32_t slot = ptr->flags.is_exotic ? ant_shape_lookup_interned(ptr->shape, name) : -1;
  if (slot < 0 || !link_guarded(ptr, (uint32_t)slot)) return true;
  return js_obj_ensure_unique_shape(ptr) && ant_shape_set_data_slot(js, ptr->shape, (uint32_t)slot, ANT_PROP_ATTR_ENUMERABLE);
}

static ant_value_t link_store(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value) {
  if (!link_unguard(js, ns, name)) return js_mkerr(js, "oom");
  ant_value_t stored = mkprop_interned_attrs_impl(js, ns, name, len, value, ANT_PROP_ATTR_ENUMERABLE, MKPROP_EXPOSE_CFUNC);
  if (!is_err(stored) && link_is_default(name, len)) js_set_slot_wb(js, ns, SLOT_DEFAULT, stored);
  return stored;
}

ant_value_t esm_export_write_interned(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value) {
  if (vtype(ns) != kTypeObject) return js_mkerr_typed(js, JS_ERR_SYNTAX, "export used outside module");
  value = link_store(js, ns, name, len, value);
  if (is_err(value)) return value;
  ant_value_t state = js_get_slot(ns, SLOT_DATA), list;
  if (!is_object_type(state)) return Ant_Value_FromNumber(0);
  if (vtype(js_get_slot(state, SLOT_MODULE_PENDING)) != kTypeUndefined) link_set_pending(js, ns, name, false);
  if (!link_find(state, name, &list)) return Ant_Value_FromNumber(0);

  int count;
  const ant_value_t *readers = array_dense_view(js_obj_ptr(js_as_obj(list)), &count);
  for (int i = 0; readers && i < count; i += LINK_FIELDS) {
    const char *to = link_value_name(readers[i + LINK_NAME]);
    ant_object_t *target = js_obj_ptr(js_as_obj(readers[i + LINK_TARGET]));
    int32_t slot = ant_shape_lookup_interned(target->shape, to);
    if (slot < 0 || !link_unguard(js, readers[i + LINK_TARGET], to)) continue;
    ant_object_prop_set_unchecked(target, (uint32_t)slot, value);
    gc_write_barrier(js, target, value);
    ant_property_mutation_invalidate(js, target, to);
    if (strcmp(to, "default") == 0) js_set_slot_wb(js, readers[i + LINK_TARGET], SLOT_DEFAULT, value);
  }
  return Ant_Value_FromNumber(0);
}

ant_value_t esm_export_write(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value) {
  const char *interned = intern_string(js, name, len);
  return interned ? esm_export_write_interned(js, ns, interned, len, value) : js_mkerr(js, "oom");
}

static void link_note_changed(link_run_t *run, ant_value_t ns) {
  for (int i = run->count; i-- > 0;)
    if (run->changed[i] == ns) return;
  if (run->count == run->cap) {
    int cap = run->cap ? run->cap * 2 : 4;
    ant_value_t *changed = realloc(run->changed, (size_t)cap * sizeof(*changed));
    if (!changed) return;
    run->changed = changed;
    run->cap = cap;
  }
  run->changed[run->count++] = ns;
}

static void link_remove(link_run_t *run, ant_value_t ns, const char *name, link_origin_t origin) {
  ant_t *js = run->js;
  link_origin_t held;
  bool star;
  if (!link_origin_of(js, ns, name, &held, &star) || !star || !link_origin_same(held, origin)) return;
  link_set_origin(js, ns, name, (link_origin_t){0}, true);
  link_unsubscribe(js, origin, ns, name);
  esm_namespace_remove(js, ns, name);

  ant_value_t stars = link_peek(ns, SLOT_MODULE_STARS);
  for (ant_offset_t i = 0; is_object_type(stars) && i < js_arr_len(js, stars); i += LINK_FIELDS)
    link_remove(run, js_arr_get(js, stars, i + LINK_TARGET), name, origin);
}

static ant_value_t link_receive(link_run_t *run, ant_value_t ns, const char *name, ant_value_t value, link_origin_t origin, bool star);

static ant_value_t link_forward(link_run_t *run, ant_value_t ns, const char *name, ant_value_t value, link_origin_t origin) {
  ant_t *js = run->js;
  ant_value_t stars = link_peek(ns, SLOT_MODULE_STARS), list, result = Ant_Value_Undefined;
  for (ant_offset_t i = 0; is_object_type(stars) && i < js_arr_len(js, stars) && !is_err(result); i += LINK_FIELDS)
    result = link_receive(run, js_arr_get(js, stars, i + LINK_TARGET), name, value, origin, true);
  if (!link_find(link_peek(ns, SLOT_MODULE_LINKS), name, &list)) return result;
  for (ant_offset_t i = 0; i < js_arr_len(js, list) && !is_err(result); i += LINK_FIELDS)
    result = link_receive(run, js_arr_get(js, list, i + LINK_TARGET), link_value_name(js_arr_get(js, list, i + LINK_NAME)), value, origin, false);
  return result;
}

static ant_value_t link_receive(link_run_t *run, ant_value_t ns, const char *name, ant_value_t value, link_origin_t origin, bool star) {
  ant_t *js = run->js;
  link_origin_t held;
  bool held_star, known = link_origin_of(js, ns, name, &held, &held_star);
  ant_value_t current;
  bool exists = js_try_get_own_data_prop_interned(js, ns, name, &current) || esm_has_export(js, ns, name, strlen(name));
  if (star) {
    if (link_is_default(name, strlen(name)) || (exists && !(known && held_star)) || (known && !held.name)) return Ant_Value_Undefined;
    if (known && !link_origin_same(held, origin)) {
      link_remove(run, ns, name, held);
      return Ant_Value_Undefined;
    }
  }

  bool same = known && link_origin_same(held, origin);
  if (same && exists && current == value) return Ant_Value_Undefined;
  if (!same) {
    if (known) link_unsubscribe(js, held, ns, name);
    link_set_origin(js, ns, name, origin, star);
    if (link_is_namespace(origin.module)) link_list_push(js, link_named_list(js, link_state(js, origin.module), origin.name), ns, name);
  }
  if (!exists) link_note_changed(run, ns);
  ant_value_t stored = link_store(js, ns, name, strlen(name), value);
  return is_err(stored) ? stored : link_forward(run, ns, name, stored, origin);
}

static ant_value_t link_read(ant_t *js, ant_value_t source, const char *name) {
  ant_value_t value;
  if (js_try_get_own_data_prop_interned(js, source, name, &value)) return value;
  return link_is_namespace(source) && link_awaits_origin(source, name) ? Ant_Value_Undefined : js_get(js, source, name);
}

static ant_value_t link_star(link_run_t *run, ant_value_t source, ant_value_t target) {
  ant_t *js = run->js;
  if (vtype(source) != kTypeObject) return js_mkerr_typed(js, JS_ERR_SYNTAX, "Cannot re-export from non-object module");
  if (link_is_namespace(source) && !link_list_push(js, link_table(js, source, SLOT_MODULE_STARS, true), target, NULL)) return Ant_Value_Undefined;

  link_list_t names = {0};
  ant_iter_t iter = js_prop_iter_begin(js, source);
  const char *key;
  size_t len;
  ant_value_t value, result = Ant_Value_Undefined;
  while (js_prop_iter_next(&iter, &key, &len, &value))
    if (!link_is_default(key, len)) link_list_add(&names, (esm_link_t){.name = intern_string(js, key, len)});
  js_prop_iter_end(&iter);

  for (int i = 0; i < names.count && !is_err(result); i++) {
    const char *name = names.items[i].name;
    if (!name || link_is_unresolved(js, source, name)) continue;
    link_origin_t origin;
    bool star;
    link_origin_of(js, source, name, &origin, &star);
    value = link_read(js, source, name);
    result = is_err(value) ? value : link_receive(run, target, name, value, origin, true);
  }
  free(names.items);
  return names.failed ? js_mkerr(js, "oom") : result;
}

static ant_value_t link_apply(link_run_t *run, ant_value_t source, ant_value_t target, const esm_link_t *link, bool loaded) {
  ant_t *js = run->js;
  if (link->kind == ESM_LINK_STAR) return link_star(run, source, target);
  const char *name = intern_string(js, link->name, link->name_len);
  const char *from = link->kind == ESM_LINK_NAMESPACE ? intern_string(js, "*namespace*", 11) : intern_string(js, link->from, link->from_len);
  if (!name || !from) return js_mkerr(js, "oom");
  if (link->kind == ESM_LINK_NAMESPACE) return link_receive(run, target, name, source, (link_origin_t){source, from}, false);

  bool is_default = link_is_default(from, link->from_len);
  if (link_is_namespace(source)) {
    link_list_push(js, link_named_list(js, link_table(js, source, SLOT_MODULE_LINKS, false), from), target, name);
    if (link_is_unresolved(js, source, from)) return Ant_Value_Undefined;
  }

  bool exported = esm_has_export(js, source, from, link->from_len);
  if (!exported && !loaded) return Ant_Value_Undefined;
  if (!exported && !is_default) {
    if (vtype(source) == kTypeObject && js_get_slot(source, SLOT_MODULE_LOADING) == Ant_Value_True) return Ant_Value_Undefined;
    return esm_missing_export_error(js, source, from, link->from_len);
  }

  link_origin_t origin;
  bool star;
  link_origin_of(js, source, from, &origin, &star);
  ant_value_t value = exported ? link_read(js, source, from) : Ant_Value_Undefined;
  if (is_default && vtype(value) == kTypeUndefined && !esm_export_is_pending(js, source, from, link->from_len)) value = esm_import_default(js, source);
  return is_err(value) ? value : link_receive(run, target, name, value, origin, false);
}

ant_value_t esm_link_export(ant_t *js, ant_value_t source, ant_value_t target, const esm_link_t *link, bool loaded) {
  if (!loaded && (vtype(source) != kTypeObject || js_obj_ptr(js_as_obj(source))->flags.extensible)) return Ant_Value_Undefined;
  link_run_t run = {.js = js};
  ant_value_t result = link_apply(&run, source, target, link, loaded);
  for (int i = 0; i < run.count; i++) esm_namespace_sort(js, run.changed[i]);
  free(run.changed);
  return result;
}
