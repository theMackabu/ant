// TODO: split into includes

#pragma once

#include "regexp/regexp.h"

#include "utf8.h"
#include "utils.h"
#include "modules/regex.h"

// IWYU pragma: begin_exports
#include "cfunc.h"
#include "ascii.h"
#include "index.h"
#include "props.h"
#include "silver/call.h"
#include "protectors.h"
#include "modules/symbol.h"
#include "modules/iterator.h"
// IWYU pragma: end_exports

typedef ant_regexp_name_t regexp_group_name_t;

typedef struct compiled_regex_cache_entry {
  ant_regexp_t re;
  uint32_t lastindex_slot;
  ant_shape_t *lastindex_shape;
  ant_shape_t *groups_shape;
  uint32_t *groups_slot;
  uint32_t groups_slots;
} compiled_regex_cache_entry_t;

typedef ant_regexp_scope_t regex_match_scope_t;

typedef struct {
  ant_shape_t *shape;
  uint32_t index_slot;
  uint32_t input_slot;
  uint32_t groups_slot;
  uint32_t indices_slot;
} regexp_result_shape_t;

typedef struct {
  ant_value_t array;
  ant_value_t index;
  ant_value_t input;
  ant_value_t groups;
  ant_value_t indices;
  bool with_indices;
} regexp_exec_result_ctx_t;

enum {
#define REGEXP_FLAG(id, name, ch) REGEXP_FLAG_INDEX_##id,
#include "modules/regex_flags.h"
  REGEXP_FLAG_COUNT
};

enum {
#define REGEXP_FLAG(id, name, ch) REGEXP_FLAG_##id = 1 << REGEXP_FLAG_INDEX_##id,
#include "modules/regex_flags.h"
};

static constexpr int REGEXP_INLINE_CAPTURES = 32;

enum {
#define REGEXP_STATIC(id, name, alias) REGEXP_STATIC_INDEX_##id,
#include "modules/regex_statics.h"
  REGEXP_STATIC_VALUE_COUNT
};

typedef struct {
  ant_shape_t *base;
  ant_shape_t *shape;
} regexp_instance_shape_t;

typedef struct {
  ant_value_t pattern;
  ant_value_t flags;
  uint64_t epoch;
  compiled_regex_cache_entry_t *entry;
} regexp_site_entry_t;

typedef struct {
  ant_value_t pattern;
  uint64_t epoch;
  uint8_t flags_mask;
} regexp_validated_entry_t;

static constexpr size_t REGEXP_SITE_CACHE_SIZE = 64;

struct ant_regex_state {
  ant_regexp_cache_t *cache;
  regexp_site_entry_t sites[REGEXP_SITE_CACHE_SIZE];
  regexp_validated_entry_t validated[REGEXP_SITE_CACHE_SIZE];
  size_t live_object_data;

  regexp_instance_shape_t instance_shape;
  const ant_shape_t *pristine_flags_shape;
  const ant_realm_t *pristine_flags_realm;
  uint32_t pristine_flags_epoch;
  regexp_result_shape_t result_shape;
  regexp_result_shape_t result_indices_shape;

  ant_regexp_context_t *context;
  ant_value_t flag_strings[256];

  char *out_buf;
  size_t out_cap;
  bool out_busy;
  uint32_t string_replace_slot;
};

static constexpr uint32_t REGEXP_NATIVE_TAG = Ant_NativeTag("REGX");

static constexpr uint16_t REGEXP_STATIC_ALL_MATERIALIZED = (1u << REGEXP_STATIC_VALUE_COUNT) - 1;

static constexpr size_t REGEXP_OUT_SCRATCH_MAX = 1024 * 1024;

static constexpr uint32_t REGEXP_LAST_INDEX_SLOT = 0;

typedef struct {
  ant_object_t *obj;
  compiled_regex_cache_entry_t *compiled;
  uint32_t li_slot;
  uint8_t flags;
} regexp_fast_t;

typedef enum {
  REGEXP_FAST_PRISTINE,
  REGEXP_FAST_BUILTIN_EXEC,
} regexp_fast_tier_t;

typedef struct {
  const compiled_regex_cache_entry_t *compiled;
  const char *str;
  const size_t *ovector;
  uint32_t ovcount;
} regexp_named_ctx_t;

typedef struct {
  const regexp_fast_t *fast;
  ant_value_t str;
  const char *str_ptr;
  ant_offset_t str_len;
  size_t offset;
  utf16_pos_t pos;
  regex_match_scope_t scope;
  void *lean_code;
  void *lean_context;
  bool global;
  bool sticky;
  bool done;
  bool captures;
  bool collected;
  bool is_near;
  size_t count;
  size_t last_start;
  size_t last_end;
} regexp_fast_scan_t;

#define REGEXP_FLAG(id, name, ch) ant_value_t builtin_regexp_get_##name(ant_params_t);
#include "modules/regex_flags.h"

#define REGEXP_STATIC(id, name, alias)              \
  ant_value_t regexp_static_get_##id(ant_params_t); \
  ant_value_t regexp_static_set_##id(ant_params_t);
#include "modules/regex_statics.h"

__attribute__((noinline, cold)) void update_regexp_statics_eager(
  ant_t *js, ant_value_t subject,
  size_t *ovector, uint32_t ovcount
);
ant_value_t regexp_subject_input(ant_t *js, ant_value_t subject);
__attribute__((noinline)) ant_value_t regexp_subject_view(ant_t *js, ant_value_t str);
__attribute__((noinline, cold)) ant_value_t regexp_match_error(ant_t *js, int rc);
static constexpr size_t REGEXP_SCAN_NEAR = 4;


static inline ant_value_t regexp_scan_error(ant_t *js, int rc) {
  return __builtin_expect(rc == ANT_REGEXP_NOMATCH, 1) ? Ant_Value_Undefined : regexp_match_error(js, rc);
}

static __attribute__((always_inline)) inline bool regexp_flat_plain(const ant_flat_string_t *flat) {
  return flat != NULL && (flat->meta & STR_META_NO_SUPPLEMENTARY) != 0;
}

static __attribute__((always_inline)) inline bool regexp_flat_mark_ascii(const ant_flat_string_t *flat) {
  if (flat == NULL || str_flat_ascii_state(flat) != STR_ASCII_YES) return false;
  ((ant_flat_string_t *)flat)->meta |= STR_META_NO_SUPPLEMENTARY;
  return true;
}

static __attribute__((always_inline)) inline bool regexp_subject_plain(ant_value_t str) {
  const ant_flat_string_t *flat = ant_str_flat_ptr(str);
  return regexp_flat_plain(flat) || regexp_flat_mark_ascii(flat);
}

static __attribute__((always_inline)) inline bool regexp_subject_select_flat(
  ant_t *js, const compiled_regex_cache_entry_t *compiled, ant_value_t str,
  ant_value_t *subject, const ant_flat_string_t **flat
) {
  *subject = str;
  *flat = ant_str_flat_ptr(str);
  if (__builtin_expect(!compiled->re.code_units, 1) || regexp_flat_plain(*flat)) return true;
  if (regexp_flat_mark_ascii(*flat)) return true;

  if (str == js->mutable_roots.regexp_view_source) *subject = js->mutable_roots.regexp_view;
  else if (is_err(*subject = regexp_subject_view(js, str))) return false;
  if (*subject != str) *flat = (const ant_flat_string_t *)vptr(*subject);
  return true;
}

static __attribute__((always_inline)) inline bool regexp_subject_select(
  ant_t *js, const compiled_regex_cache_entry_t *compiled, ant_value_t str, ant_value_t *subject
) {
  const ant_flat_string_t *flat;
  return regexp_subject_select_flat(js, compiled, str, subject, &flat);
}

static inline ant_value_t regexp_subject_units(ant_t *js, ant_value_t str) {
  if (regexp_subject_plain(str)) return str;
  if (str == js->mutable_roots.regexp_view_source) return js->mutable_roots.regexp_view;
  return regexp_subject_view(js, str);
}

void regexp_init_flags(ant_t *js, ant_value_t obj, ant_value_t flags, bool is_new);
ant_value_t regexp_species_ctor(ant_t *js, ant_value_t rx, const char *method);
ant_value_t regexp_species_construct(ant_t *js, ant_value_t rx, ant_value_t ctor, ant_value_t *ctor_args, int nargs);
ant_value_t regexp_species_copy(ant_t *js, ant_value_t rx, const char *method, bool sticky, ant_value_t *flags);

static inline bool regexp_flags_have(ant_t *js, ant_value_t flags, char flag) {
  ant_offset_t len;
  const char *text = (const char *)(uintptr_t)vstr(js, flags, &len);
  return memchr(text, flag, (size_t)len) != NULL;
}
ant_regexp_context_t *regex_get_match_context(ant_t *js);
compiled_regex_cache_entry_t *compiled_regex_cache_acquire(
  ant_t *js,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask,
  const char **syntax_error
);
void regexp_object_finalize(ant_t *js, ant_object_t *obj);
void regexp_object_compiled_detach(ant_t *js, ant_value_t regexp);
void regexp_sites_clear(ant_regex_state_t *state);
compiled_regex_cache_entry_t *regexp_site_lookup(ant_t *js, ant_value_t source, ant_value_t flags, uint8_t flags_mask);
compiled_regex_cache_entry_t *regexp_attach_compiled(
  ant_t *js, ant_value_t regexp_obj, compiled_regex_cache_entry_t *compiled
);
compiled_regex_cache_entry_t *regex_get_or_compile(
  ant_t *js,
  ant_value_t regexp_obj,
  uint8_t flags_mask,
  compiled_regex_cache_entry_t *compiled
);
bool regexp_has_internal_slots(ant_t *js, ant_value_t value);
ant_value_t regexp_syntax_error_value(
  ant_t *js, const char *pattern, size_t pattern_len, uint8_t flags_mask, const char *message
);
ant_value_t builtin_RegExp(ant_params_t);
bool regexp_pos_last_index(utf16_pos_t *pos, double index, uint8_t flags, size_t *start);
double regexp_advance_string_index(
  ant_t *js, const char *str, ant_offset_t len, double index, bool full_unicode
);
__attribute__((noinline)) bool regexp_subject_has_js_line_breaks(const char *str, size_t len);
bool regexp_lastindex_fast_location(
  compiled_regex_cache_entry_t *compiled,
  ant_value_t regexp,
  ant_object_t **out_obj,
  uint32_t *out_slot
);
void regexp_lastindex_cache_location(
  ant_t *js,
  compiled_regex_cache_entry_t *compiled,
  ant_value_t regexp
);
ant_value_t regexp_set_lastindex(
  ant_t *js,
  compiled_regex_cache_entry_t *compiled,
  ant_value_t regexp,
  ant_value_t value
);
bool regexp_fast_get(ant_t *js, ant_value_t rx, regexp_fast_tier_t tier, regexp_fast_t *fast);

static __attribute__((always_inline)) inline bool regexp_fast_get_pristine(ant_t *js, ant_value_t rx, regexp_fast_t *fast) {
  ant_regex_state_t *state = js->regex_state;
  if (!state || vtype(rx) != kTypeObject || js->regexp.protector_invalid) return false;
  ant_object_t *obj = js_obj_ptr(rx);
  if (
    obj->shape != state->instance_shape.shape || obj->native_tag != REGEXP_NATIVE_TAG ||
    !obj->flags.regexp_brand || obj->flags.is_exotic ||
    ant_object_proto(obj) != js->builtins.regexp_proto ||
    vtype(ant_object_prop_get_unchecked(obj, REGEXP_LAST_INDEX_SLOT)) != kTypeNumber
  ) return false;
  compiled_regex_cache_entry_t *compiled = obj->native_ptr;
  *fast = (regexp_fast_t){
    .obj = obj, .compiled = compiled,
    .li_slot = REGEXP_LAST_INDEX_SLOT, .flags = compiled->re.tag,
  };
  return true;
}
__attribute__((noinline)) ant_value_t regexp_read_lastindex_slow(
  ant_t *js, compiled_regex_cache_entry_t *compiled_hint, ant_value_t regexp, ant_value_t str_arg, double *out
);
ant_value_t regexp_exec_result(
  ant_t *js, ant_value_t regexp, const compiled_regex_cache_entry_t *compiled, ant_value_t str_arg,
  utf16_pos_t *pos, double index, const size_t *ovector, uint32_t ovcount
);
__attribute__((aligned(16)))
ant_value_t regexp_exec_internal(ant_t *js, ant_value_t regexp, ant_value_t str_arg, bool truthy_only);
ant_value_t builtin_regexp_exec(ant_params_t);
ant_value_t builtin_regexp_toString(ant_params_t);
ant_value_t builtin_regexp_compile(ant_params_t);
ant_value_t builtin_regexp_escape(ant_params_t);
bool regexp_named_capture(void *ctx, const char *name, size_t len, repl_capture_t *out);
ant_value_t regexp_groups_from(
  ant_t *js, compiled_regex_cache_entry_t *compiled, const ant_value_t *values, uint32_t count
);
ant_value_t regexp_exec_abstract(ant_t *js, ant_value_t rx, ant_value_t str);
ant_value_t regexp_read_flags(ant_t *js, ant_value_t rx, bool *global, bool *full_unicode);
ant_value_t regexp_advance_last_index(ant_t *js, ant_value_t rx, ant_value_t str, bool full_unicode);
ant_value_t regexp_result_get(ant_t *js, ant_value_t result, size_t index);

static inline bool regexp_fast_matches_flags(const regexp_fast_t *fast, bool global, bool full_unicode) {
  bool fast_unicode = (fast->flags & (REGEXP_FLAG_UNICODE | REGEXP_FLAG_UNICODE_SET)) != 0;
  return ((fast->flags & REGEXP_FLAG_GLOBAL) != 0) == global && fast_unicode == full_unicode;
}
ant_value_t regexp_result_length(ant_t *js, ant_value_t result, size_t *out);
ant_value_t regexp_result_index(ant_t *js, ant_value_t result);
bool regexp_result_strings(ant_t *js, ant_value_t result, ant_offset_t ncaptures);
ant_value_t regexp_result_groups(ant_t *js, ant_value_t result);
ant_value_t regexp_last_index_get(ant_t *js, ant_value_t rx, double *out);
ant_value_t regexp_last_index_put(ant_t *js, ant_value_t rx, double value);
ant_value_t builtin_regexp_test(ant_params_t);
bool regexp_shape_flags_pristine(ant_t *js, const ant_shape_t *own_shape);
ant_value_t regexp_read_flag(ant_t *js, ant_value_t rx, int index);
ant_value_t builtin_regexp_source_getter(ant_params_t);
ant_value_t builtin_regexp_flags_getter(ant_params_t);
ant_value_t regexp_match_fast(ant_t *js, ant_value_t rx, const regexp_fast_t *fast, ant_value_t str);
ant_value_t builtin_regexp_symbol_match(ant_params_t);
ant_value_t regexp_matchall_next(ant_params_t);
ant_value_t builtin_regexp_symbol_matchAll(ant_params_t);
ant_value_t builtin_string_matchAll(ant_params_t);
bool regexp_literal_init_fast(
  ant_t *js, ant_value_t regexp_obj, ant_value_t pattern, ant_value_t flags,
  compiled_regex_cache_entry_t *compiled
);
ant_value_t regexp_replace_fast_string(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_str
);
ant_value_t regexp_replace_fast_function(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_fn
);
ant_value_t regexp_symbol_replace_impl(
  ant_t *js, ant_value_t rx, ant_value_t str, ant_value_t replace_value, const regexp_fast_t *known
);
ant_value_t builtin_regexp_symbol_replace(ant_params_t);
ant_value_t builtin_regexp_symbol_search(ant_params_t);
ant_value_t regexp_search_fast(ant_t *js, const regexp_fast_t *fast, ant_value_t str);
ant_value_t builtin_regexp_symbol_split(ant_params_t);

typedef struct {
  union {
    repl_buf_t sink;
    struct {
      char *buf;
      size_t len;
      size_t cap;
    };
  };
  bool scratch;
  bool ascii;
  bool pairs;
  bool alloc_failed;
} regexp_out_t;

static_assert(offsetof(regexp_out_t, sink) == 0, "template growth uses the enclosing regexp_out_t");
bool regexp_out_grow(repl_buf_t *sink, size_t needed);

static constexpr size_t REGEXP_OUT_MAX_BYTES = (size_t)ANT_STRING_MAX_LENGTH * 3;

static inline bool regexp_bytes_known_ascii(const char *bytes) {
  return str_flat_ascii_state(str_flat_from_bytes(bytes)) == STR_ASCII_YES;
}

static inline ant_value_t regexp_out_too_long(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid string length");
}

static inline ant_value_t regexp_out_error(ant_t *js, const regexp_out_t *out) {
  return out->alloc_failed ? js_mkerr(js, "oom") : regexp_out_too_long(js);
}

bool regexp_out_begin(ant_t *js, regexp_out_t *out, size_t need);
bool regexp_out_append(regexp_out_t *out, const char *data, size_t n);
void regexp_out_end(ant_t *js, regexp_out_t *out);
ant_value_t regexp_out_finish(ant_t *js, regexp_out_t *out, const char *tail, size_t tail_len);
ant_value_t builtin_string_replace(ant_params_t);
ant_value_t builtin_string_replaceAll(ant_params_t);
ant_value_t regexp_string_pattern_call(ant_t *js, ant_value_t str, ant_value_t pattern, bool search);
ant_value_t builtin_string_search(ant_params_t);
ant_value_t builtin_string_match(ant_params_t);

static inline uint8_t regexp_parse_flags_mask(const char *fstr, ant_offset_t flen) {
  uint8_t mask = 0;
  for (ant_offset_t k = 0; k < flen; k++) {
  switch (fstr[k]) {
#define REGEXP_FLAG(id, name, ch) case ch: mask |= REGEXP_FLAG_##id; break;
#include "modules/regex_flags.h"
    default: break;
  }}
  return mask;
}

static inline uint8_t regexp_flags_mask(
  ant_t *js,
  ant_value_t regexp,
  compiled_regex_cache_entry_t **compiled_out
) {
  compiled_regex_cache_entry_t *compiled = js_get_native(
    regexp, REGEXP_NATIVE_TAG
  );
  if (compiled_out) *compiled_out = compiled;
  if (compiled) {
    return compiled->re.tag;
  }

  ant_value_t internal_mask = js_get_slot(regexp, SLOT_REGEXP_FLAGS_MASK);
  return vtype(internal_mask) == kTypeNumber ? (uint8_t)Ant_Value_AsNumberUnchecked(internal_mask) : 0;
}

static inline ant_value_t regexp_static_empty(ant_t *js) {
  return js->builtins.regexp_empty_string
    ? js->builtins.regexp_empty_string
    : Ant_Value_Undefined;
}

static inline void regexp_statics_clear_materialized(ant_t *js) {
  ant_regexp_realm_t *statics = &js->regexp;
  uint16_t mask = statics->static_materialized_mask;
  if (__builtin_expect(mask == 0, 1)) return;

  ant_value_t empty = regexp_static_empty(js);
  while (mask) {
    unsigned idx = (unsigned)__builtin_ctz((unsigned)mask);
    js->mutable_roots.regexp_static_values[idx] = empty;
    mask &= (uint16_t)(mask - 1);
  }
  statics->static_materialized_mask = 0;
}

static inline void update_regexp_statics(
  ant_t *js,
  ant_value_t subject,
  size_t *ovector,
  uint32_t ovcount
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) {
    update_regexp_statics_eager(js, subject, ovector, ovcount);
    return;
  }

  regexp_statics_clear_materialized(js);
  js->mutable_roots.regexp_static_subject = subject;
  js->regexp.static_ovector[0] = ovector[0];
  js->regexp.static_ovector[1] = ovector[1];
  js->regexp.static_last_group = ovcount - 1;
  if (ovcount > 1) {
    uint32_t stored = ovcount < ANT_REGEXP_STATIC_OVECTOR_COUNT ? ovcount : ANT_REGEXP_STATIC_OVECTOR_COUNT;
    memcpy(js->regexp.static_ovector + 2, ovector + 2, (size_t)(stored - 1) * 2 * sizeof(*ovector));
    if (__builtin_expect(ovcount > ANT_REGEXP_STATIC_OVECTOR_COUNT, 0)) {
      js->regexp.static_paren[0] = ovector[2 * (ovcount - 1)];
      js->regexp.static_paren[1] = ovector[2 * (ovcount - 1) + 1];
    }
  }
  js->regexp.static_pending = true;
}

static inline ant_value_t regexp_capture_value(ant_t *js, const char *str_ptr, const size_t *ovector, uint32_t index) {
  size_t start = ovector[2 * index];
  if (start == ANT_REGEXP_UNSET) return Ant_Value_Undefined;
  return js_mkstr_byte_range(js, str_ptr, start, ovector[2 * index + 1] - start);
}

static inline uint32_t regexp_engine_flags(uint8_t flags_mask) {
  uint32_t flags = 0;
  if (flags_mask & REGEXP_FLAG_IGNORE_CASE) flags |= ANT_REGEXP_IGNORE_CASE;
  if (flags_mask & REGEXP_FLAG_MULTILINE) flags |= ANT_REGEXP_MULTILINE;
  if (flags_mask & REGEXP_FLAG_DOTALL) flags |= ANT_REGEXP_DOT_ALL;
  if (flags_mask & REGEXP_FLAG_UNICODE) flags |= ANT_REGEXP_UNICODE;
  if (flags_mask & REGEXP_FLAG_UNICODE_SET) flags |= ANT_REGEXP_UNICODE_SETS;
  if (flags_mask & REGEXP_FLAG_STICKY) flags |= ANT_REGEXP_STICKY;
  return flags;
}

static inline regexp_site_entry_t *regexp_site_for(ant_regex_state_t *state, ant_value_t source) {
  return &state->sites[(vdata(source) >> 4) % REGEXP_SITE_CACHE_SIZE];
}

static __attribute__((always_inline)) inline ant_offset_t regexp_vstr(ant_t *js, ant_value_t value, ant_offset_t *len) {
  ant_flat_string_t *flat = ant_str_flat_ptr(value);
  if (!flat) return vstr(js, value, len);
  *len = flat->len;
  return (ant_offset_t)(uintptr_t)flat->bytes;
}

static __attribute__((always_inline)) inline ant_regexp_context_t *regexp_match_context(ant_t *js) {
  ant_regex_state_t *state = js->regex_state;
  return __builtin_expect(state && state->context, 1) ? state->context : regex_get_match_context(js);
}

static __attribute__((always_inline)) inline int regexp_match_code(
  ant_t *js,
  compiled_regex_cache_entry_t *compiled,
  const char *str_ptr,
  ant_offset_t str_len,
  size_t start_offset,
  bool sticky,
  regex_match_scope_t *scope,
  size_t **ovector,
  uint32_t *ovcount
) {
  ant_regexp_t *re = &compiled->re;
  ant_regexp_context_t *context = regexp_match_context(js);
  if (__builtin_expect(!context, 0)) return ANT_REGEXP_NOMEMORY;
  return Ant_RegExp_Match(context, re, str_ptr, (size_t)str_len, start_offset, sticky, scope, ovector, ovcount);
}

static __attribute__((always_inline)) inline int regexp_match(
  ant_t *js, compiled_regex_cache_entry_t *compiled,
  const char *str_ptr, ant_offset_t str_len, size_t start_offset, bool sticky,
  regex_match_scope_t *scope, size_t **ovector, uint32_t *ovcount
) {
  if (Ant_RegExp_IsLiteral(&compiled->re) && !sticky)
    return Ant_RegExp_MatchLiteral(&compiled->re, str_ptr, (size_t)str_len, start_offset, scope, ovector, ovcount);
  return regexp_match_code(js, compiled, str_ptr, str_len, start_offset, sticky, scope, ovector, ovcount);
}

static inline ant_offset_t regexp_units_vstr(ant_t *js, ant_value_t str, ant_offset_t *len) {
  ant_value_t subject = regexp_subject_units(js, str);
  return vstr(js, is_err(subject) ? str : subject, len);
}

static inline double regexp_fast_last_index(const regexp_fast_t *fast) {
  return fast->obj ? Ant_Value_AsNumberUnchecked(ant_object_prop_get_unchecked(fast->obj, fast->li_slot)) : 0;
}

static __attribute__((always_inline)) inline ant_value_t regexp_fast_set_last_index(
  ant_t *js, ant_value_t rx, const regexp_fast_t *fast, double value
) {
  if (fast->obj) {
    ant_object_prop_set_unchecked(fast->obj, fast->li_slot, Ant_Value_FromNumber(value));
    return Ant_Value_Undefined;
  }
  if (vtype(rx) == kTypeUndefined) return Ant_Value_Undefined;
  return regexp_set_lastindex(js, fast->compiled, rx, Ant_Value_FromNumber(value));
}

static __attribute__((always_inline)) inline ant_value_t regexp_exec_run_on(
  ant_t *js, ant_value_t regexp, const regexp_fast_t *fast,
  double last_index, ant_value_t subject, const ant_flat_string_t *flat, ant_value_t str_arg, bool truthy_only
) {
  compiled_regex_cache_entry_t *compiled = fast->compiled;
  uint8_t flags = fast->flags;
  ant_offset_t str_len, str_off;
  if (__builtin_expect(flat != NULL, 1)) {
    str_len = flat->len;
    str_off = (ant_offset_t)(uintptr_t)flat->bytes;
  } else str_off = vstr(js, subject, &str_len);
  const char *str_ptr = (const char *)(uintptr_t)str_off;
  bool uses_last_index = (flags & (REGEXP_FLAG_GLOBAL | REGEXP_FLAG_STICKY)) != 0;
  size_t start = 0;
  utf16_pos_t pos = {0};
  if (uses_last_index || !truthy_only) utf16_pos_init(&pos, str_ptr, str_len);
  if (uses_last_index && !regexp_pos_last_index(&pos, last_index, flags, &start)) {
    ant_value_t stored = regexp_fast_set_last_index(js, regexp, fast, 0);
    return is_err(stored) ? stored : Ant_Value_Null;
  }

  regex_match_scope_t scope = {0};
  size_t *ovector;
  uint32_t ovcount;
  int rc = regexp_match(
    js, compiled, str_ptr, str_len, start, (flags & REGEXP_FLAG_STICKY) != 0,
    &scope, &ovector, &ovcount
  );
  if (rc < 0) {
    Ant_RegExp_ScopeEnd(&scope);
    if (__builtin_expect(rc != ANT_REGEXP_NOMATCH, 0)) {
      ant_value_t error = regexp_match_error(js, rc);
      if (is_err(error)) return error;
    }
    if (!uses_last_index) return Ant_Value_Null;
    ant_value_t stored = regexp_fast_set_last_index(js, regexp, fast, 0);
    return is_err(stored) ? stored : Ant_Value_Null;
  }

  update_regexp_statics(js, subject, ovector, ovcount);
  double index = truthy_only ? 0 : (double)utf16_pos_units(&pos, ovector[0]);
  if (uses_last_index) {
    ant_value_t stored = regexp_fast_set_last_index(js, regexp, fast, (double)utf16_pos_units(&pos, ovector[1]));
    utf16_pos_save(&pos);
    if (is_err(stored)) {
      Ant_RegExp_ScopeEnd(&scope);
      return stored;
    }
  }

  if (truthy_only) {
    Ant_RegExp_ScopeEnd(&scope);
    return Ant_Value_True;
  }

  ant_value_t result = regexp_exec_result(js, regexp, compiled, str_arg, &pos, index, ovector, ovcount);
  utf16_pos_save(&pos);
  Ant_RegExp_ScopeEnd(&scope);
  return result;
}

static __attribute__((always_inline)) inline ant_value_t regexp_exec_run(
  ant_t *js, ant_value_t regexp, const regexp_fast_t *fast,
  double last_index, ant_value_t str_arg, bool truthy_only
) {
  const ant_flat_string_t *flat;
  ant_value_t subject;
  if (!regexp_subject_select_flat(js, fast->compiled, str_arg, &subject, &flat)) return subject;
  return regexp_exec_run_on(js, regexp, fast, last_index, subject, flat, str_arg, truthy_only);
}

static inline size_t regexp_advance_empty_match(const char *str_ptr, ant_offset_t str_len, size_t offset) {
  if (offset < (size_t)str_len) return offset + (size_t)utf8_char_len_at(str_ptr, str_len, (ant_offset_t)offset);
  return offset + 1;
}

static __attribute__((always_inline)) inline void regexp_fast_scan_begin(
  ant_t *js, regexp_fast_scan_t *scan, const regexp_fast_t *fast, ant_value_t str
) {
  ant_offset_t str_len, str_off = regexp_vstr(js, str, &str_len);
  scan->fast = fast;
  scan->str = str;
  scan->str_ptr = (const char *)(uintptr_t)str_off;
  scan->str_len = str_len;
  scan->offset = 0;
  scan->scope.data = NULL;
  scan->lean_code = NULL;
  scan->global = (fast->flags & REGEXP_FLAG_GLOBAL) != 0;
  scan->sticky = (fast->flags & REGEXP_FLAG_STICKY) != 0;
  scan->done = false;
  scan->captures = false;
  scan->collected = false;
  scan->count = 0;
  scan->last_end = 0;
  if (scan->global || !scan->sticky) return;
  utf16_pos_init(&scan->pos, scan->str_ptr, str_len);
  if (regexp_pos_last_index(&scan->pos, regexp_fast_last_index(fast), fast->flags, &scan->offset)) return;
  regexp_fast_set_last_index(js, Ant_Value_Undefined, fast, 0);
  scan->done = true;
}

static __attribute__((always_inline)) inline void *regexp_fast_scan_lean_code(
  ant_t *js, regexp_fast_scan_t *scan
) {
  const ant_regexp_t *re = &scan->fast->compiled->re;
  if (
    !re->lean || scan->sticky || re->plain_literal || re->anchored_literal ||
    re->has_callouts || (size_t)scan->str_len >= re->lean_limit
  ) return NULL;
  ant_regexp_context_t *context = regexp_match_context(js);
  if (!context) return NULL;
  scan->lean_context = context->lean;
  return re->lean;
}

static __attribute__((always_inline)) inline int regexp_fast_scan_finish(
  ant_t *js, regexp_fast_scan_t *scan, size_t **ovector, uint32_t *ovcount, int rc
) {
  if (rc < 0) {
    scan->done = true;
    return rc;
  }

  size_t start = (*ovector)[0], end = (*ovector)[1];
  if (!scan->global) {
    update_regexp_statics(js, scan->str, *ovector, *ovcount);
    scan->done = true;
  } else {
    if (*ovcount > 1) {
      if (!scan->collected) update_regexp_statics(js, scan->str, *ovector, *ovcount);
      scan->captures = true;
    }
    if (scan->count == 0) scan->lean_code = regexp_fast_scan_lean_code(js, scan);
    scan->is_near = start - scan->offset < REGEXP_SCAN_NEAR;
  }
  scan->count++;
  scan->last_start = start;
  scan->last_end = end;
  scan->offset = start == end ? regexp_advance_empty_match(scan->str_ptr, scan->str_len, end) : end;
  return rc;
}

static __attribute__((noinline)) int regexp_fast_scan_match(
  ant_t *js, regexp_fast_scan_t *scan, size_t **ovector, uint32_t *ovcount
) {
  return regexp_match(
    js, scan->fast->compiled, scan->str_ptr, scan->str_len, scan->offset,
    scan->sticky, &scan->scope, ovector, ovcount
  );
}

static __attribute__((always_inline)) inline int regexp_fast_scan_first(
  ant_t *js, regexp_fast_scan_t *scan, size_t **ovector, uint32_t *ovcount
) {
  if (scan->done || scan->offset > (size_t)scan->str_len) return ANT_REGEXP_NOMATCH;
  return regexp_fast_scan_finish(js, scan, ovector, ovcount, regexp_match(
    js, scan->fast->compiled, scan->str_ptr, scan->str_len, scan->offset,
    scan->sticky, &scan->scope, ovector, ovcount
  ));
}

static __attribute__((always_inline)) inline int regexp_fast_scan_resume(
  ant_t *js, regexp_fast_scan_t *scan, size_t **ovector, uint32_t *ovcount
) {
  if (scan->done || scan->offset > (size_t)scan->str_len) return ANT_REGEXP_NOMATCH;
  int rc;
  if (
    !scan->lean_code ||
    __builtin_expect((rc = Ant_RegExp_LeanNear(
      scan->lean_code, scan->str_ptr, (size_t)scan->str_len, scan->offset,
      scan->scope.data, scan->lean_context, ovector, ovcount, scan->is_near
    )) == ANT_REGEXP_RETRY, 0)
  ) rc = regexp_fast_scan_match(js, scan, ovector, ovcount);
  return regexp_fast_scan_finish(js, scan, ovector, ovcount, rc);
}

static __attribute__((always_inline)) inline int regexp_fast_scan_next(
  ant_t *js, regexp_fast_scan_t *scan, size_t **ovector, uint32_t *ovcount
) {
  if (scan->done || scan->offset > (size_t)scan->str_len) return ANT_REGEXP_NOMATCH;
  int rc;
  if (
    !scan->lean_code ||
    __builtin_expect((rc = Ant_RegExp_LeanNear(
      scan->lean_code, scan->str_ptr, (size_t)scan->str_len, scan->offset,
      scan->scope.data, scan->lean_context, ovector, ovcount, scan->is_near
    )) == ANT_REGEXP_RETRY, 0)
  ) rc = regexp_match(
    js, scan->fast->compiled, scan->str_ptr, scan->str_len, scan->offset,
    scan->sticky, &scan->scope, ovector, ovcount
  );
  return regexp_fast_scan_finish(js, scan, ovector, ovcount, rc);
}

static __attribute__((always_inline)) inline void regexp_fast_scan_end(ant_t *js, regexp_fast_scan_t *scan) {
  Ant_RegExp_ScopeEnd(&scan->scope);
  if (scan->global) {
    if (scan->count && !scan->captures) {
      size_t last[2] = { scan->last_start, scan->last_end };
      update_regexp_statics(js, scan->str, last, 1);
    }
    regexp_fast_set_last_index(js, Ant_Value_Undefined, scan->fast, 0);
  } else if (scan->sticky) regexp_fast_set_last_index(
    js, Ant_Value_Undefined, scan->fast,
    scan->count ? (double)utf16_pos_units(&scan->pos, scan->last_end) : 0
  );
}

static inline ant_value_t regexp_replace_fast(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replacement, bool func_replace
) {
  return func_replace
    ? regexp_replace_fast_function(js, fast, str, replacement)
    : regexp_replace_fast_string(js, fast, str, replacement);
}
