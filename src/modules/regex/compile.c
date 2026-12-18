#include <ctype.h>

#include "regex_internal.h"

ant_regexp_context_t *regex_get_match_context(ant_t *js) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;
  if (!state->context) state->context = Ant_RegExp_ContextCreate(regexp_subject_has_js_line_breaks);
  return state->context;
}

__attribute__((noinline, cold)) ant_value_t regexp_match_error(ant_t *js, int rc) {
  if (rc == ANT_REGEXP_NOMATCH) return Ant_Value_Undefined;
  if (rc == ANT_REGEXP_NOMEMORY) return js_mkerr(js, "oom");
  return js_mkerr_typed(js, JS_ERR_RANGE, "Maximum call stack size exceeded");
}

ant_value_t regexp_subject_input(ant_t *js, ant_value_t subject) {
  ant_flat_string_t *flat = ant_str_flat_ptr(subject);
  if (!flat || !(flat->meta & STR_META_CODE_UNIT_VIEW)) return subject;
  if (subject == js->mutable_roots.regexp_view) return js->mutable_roots.regexp_view_source;
  return js_mkstr(js, flat->bytes, (size_t)flat->len);
}

__attribute__((noinline)) ant_value_t regexp_subject_view(ant_t *js, ant_value_t str) {
  ant_offset_t len, off = regexp_vstr(js, str, &len);
  const char *bytes = (const char *)(uintptr_t)off;
  ant_flat_string_t *source = str_flat_from_bytes(bytes);
  if (source->meta & STR_META_NO_SUPPLEMENTARY) return str;

  size_t supplementary = wtf8_count_supplementary(bytes, (size_t)len);
  source->meta &= ~(STR_META_NO_SUPPLEMENTARY | STR_META_SUPPLEMENTARY);
  source->meta |= supplementary ? STR_META_SUPPLEMENTARY : STR_META_NO_SUPPLEMENTARY;
  if (!supplementary) return str;

  char *out;
  ant_value_t view = js_mkstr_utf8_reserve(js, (size_t)len + supplementary * 2, &out);
  if (is_err(view)) return view;

  Ant_RegExp_SplitPairs(bytes, (size_t)len, out);
  ant_flat_string_t *flat = ant_str_flat_ptr(view);
  str_flat_set_ascii_state(flat, STR_ASCII_NO);
  flat->meta |= STR_META_WTF8_CHECKED | STR_META_WTF8_VALID | STR_META_CODE_UNIT_VIEW;

  js->mutable_roots.regexp_view_source = str;
  js->mutable_roots.regexp_view = view;
  return view;
}

static uint64_t compiled_regex_key_hash(const char *pattern, size_t pattern_len, uint8_t flags_mask) {
  return ant_hash_mix(Ant_Hash_Keyed(pattern, pattern_len) ^ ant_hash_secret[0], ((uint64_t)flags_mask << 32) ^ ant_hash_secret[4]);
}

static void compiled_regex_entry_init(ant_regexp_t *re) {
  if (re->tag & REGEXP_FLAG_STICKY) re->plain_literal = re->anchored_literal = false;
}

static void compiled_regex_entry_release(ant_regexp_t *re) {
  compiled_regex_cache_entry_t *entry = (compiled_regex_cache_entry_t *)re;
  ant_shape_release(entry->lastindex_shape);
  ant_shape_release(entry->groups_shape);
  free(entry->groups_slot);
}

static compiled_regex_cache_entry_t *compiled_regex_cache_get(
  ant_regex_state_t *state, const char *pattern, size_t pattern_len, uint8_t flags_mask, const char **syntax_error
) {
  if (!state->cache) state->cache = Ant_RegExp_CacheCreate(
    sizeof(compiled_regex_cache_entry_t), compiled_regex_entry_init, compiled_regex_entry_release
  );
  return (compiled_regex_cache_entry_t *)Ant_RegExp_CacheGet(
    state->cache, pattern, pattern_len, regexp_engine_flags(flags_mask), flags_mask,
    compiled_regex_key_hash(pattern, pattern_len, flags_mask), syntax_error
  );
}

compiled_regex_cache_entry_t *compiled_regex_cache_acquire(
  ant_t *js, const char *pattern, size_t pattern_len, uint8_t flags_mask, const char **syntax_error
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;
  compiled_regex_cache_entry_t *entry = compiled_regex_cache_get(state, pattern, pattern_len, flags_mask, syntax_error);
  if (entry) entry->re.refs++;
  return entry;
}

static void regexp_object_compiled_unref(ant_t *js, compiled_regex_cache_entry_t *compiled) {
  ant_regex_state_t *state = js->regex_state;
  if (state && state->live_object_data > 0) state->live_object_data--;
  Ant_RegExp_Release(&compiled->re);
}

static void regexp_object_compiled_release(
  ant_t *js, ant_value_t regexp, compiled_regex_cache_entry_t *compiled
) {
  if (!compiled) return;
  js_clear_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_unref(js, compiled);
}

void regexp_object_finalize(ant_t *js, ant_object_t *obj) {
  if (obj->native_tag == REGEXP_NATIVE_TAG && obj->native_ptr && !ant_object_sidecar(obj)) {
    compiled_regex_cache_entry_t *compiled = obj->native_ptr;
    obj->native_ptr = NULL;
    obj->native_tag = 0;
    regexp_object_compiled_unref(js, compiled);
    return;
  }
  ant_value_t regexp = js_obj_from_ptr(obj);
  compiled_regex_cache_entry_t *compiled =
    js_get_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_release(js, regexp, compiled);
}

void regexp_object_compiled_detach(ant_t *js, ant_value_t regexp) {
  compiled_regex_cache_entry_t *compiled =
    js_get_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_release(js, regexp, compiled);
}

static void regexp_site_release(regexp_site_entry_t *site) {
  compiled_regex_cache_entry_t *entry = site->entry;
  *site = (regexp_site_entry_t){0};
  if (entry) Ant_RegExp_Release(&entry->re);
}

void regexp_sites_clear(ant_regex_state_t *state) {
  for (size_t i = 0; i < REGEXP_SITE_CACHE_SIZE; i++) regexp_site_release(&state->sites[i]);
}

compiled_regex_cache_entry_t *regexp_site_lookup(ant_t *js, ant_value_t source, ant_value_t flags, uint8_t flags_mask) {
  ant_regex_state_t *state = js->regex_state;
  if (!state || vtype(source) != kTypeString) return NULL;

  uint64_t epoch = gc_strings_sweep_epoch();
  regexp_site_entry_t *site = regexp_site_for(state, source);
  if (site->pattern == source && site->epoch == epoch && site->entry->re.tag == flags_mask) return site->entry;

  ant_offset_t plen;
  const char *pattern_ptr = (const char *)(uintptr_t)vstr(js, source, &plen);
  
  compiled_regex_cache_entry_t *compiled = compiled_regex_cache_get(state, pattern_ptr, (size_t)plen, flags_mask, NULL);
  if (!compiled) return NULL;
  
  compiled->re.refs++;
  regexp_site_release(site);
  *site = (regexp_site_entry_t){ .pattern = source, .flags = flags, .epoch = epoch, .entry = compiled };
  
  return compiled;
}

compiled_regex_cache_entry_t *regexp_attach_compiled(
  ant_t *js, ant_value_t regexp_obj, compiled_regex_cache_entry_t *compiled
) {
  ant_object_t *obj_ptr = js_obj_ptr(regexp_obj);
  compiled->re.refs++;
  
  if (obj_ptr->finalizer && obj_ptr->finalizer != regexp_object_finalize) {
    Ant_RegExp_Release(&compiled->re);
    return NULL;
  }

  js_set_native(regexp_obj, compiled, REGEXP_NATIVE_TAG);
  if (js_get_native(regexp_obj, REGEXP_NATIVE_TAG) != compiled) {
    Ant_RegExp_Release(&compiled->re);
    return NULL;
  }
  
  js_set_finalizer(regexp_obj, regexp_object_finalize);
  js->regex_state->live_object_data++;
  
  return compiled;
}

compiled_regex_cache_entry_t *regex_get_or_compile(
  ant_t *js, ant_value_t regexp_obj, uint8_t flags_mask,
  compiled_regex_cache_entry_t *compiled
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;

  if (!compiled) compiled = js_get_native(regexp_obj, REGEXP_NATIVE_TAG);
  if (compiled && compiled->re.tag == flags_mask) return compiled;
  if (compiled) regexp_object_compiled_release(js, regexp_obj, compiled);
  compiled = regexp_site_lookup(js, js_get_slot(regexp_obj, SLOT_DATA), 0, flags_mask);
  if (!compiled) return NULL;

  return regexp_attach_compiled(js, regexp_obj, compiled);
}
