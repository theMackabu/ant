#include "../regexp.hh"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

extern "C" {
int pcre2_jit_match_lean(
  const pcre2_code *code, PCRE2_SPTR subject, PCRE2_SIZE length, PCRE2_SIZE start_offset,
  pcre2_match_data *match_data, pcre2_match_context *mcontext, PCRE2_SIZE **ovector, uint32_t *ovcount
);
int pcre2_jit_match_lean_near(
  const pcre2_code *code, PCRE2_SPTR subject, PCRE2_SIZE length, PCRE2_SIZE start_offset,
  pcre2_match_data *match_data, pcre2_match_context *mcontext, PCRE2_SIZE **ovector, uint32_t *ovcount,
  int is_near
);
}

static_assert(ANT_REGEXP_NOMATCH == PCRE2_ERROR_NOMATCH);
static_assert(ANT_REGEXP_RETRY == PCRE2_ERROR_JIT_STACKLIMIT);
static_assert(ANT_REGEXP_LIMIT == PCRE2_ERROR_MATCHLIMIT);
static_assert(ANT_REGEXP_NOMEMORY == PCRE2_ERROR_NOMEMORY);
static_assert(ANT_REGEXP_UNSET == PCRE2_UNSET);
static_assert(sizeof(PCRE2_SIZE) == sizeof(size_t));

namespace ant::regexp {

namespace {

constexpr size_t DeepStackMax = static_cast<size_t>(256) * 1024 * 1024;
constexpr uint32_t HeapLimitKib = 128 * 1024;
constexpr size_t ScratchHeapKeep = 1024 * 1024;
constexpr size_t DeepSubjectMin = 4096;
constexpr size_t EagerSubject = 1024;

enum : uint8_t { VariantNone, VariantPending, VariantReady, VariantFailed };

struct State {
  pcre2_code *code = nullptr;
  pcre2_code *line_code = nullptr;
  char *line_text = nullptr;
  size_t line_length = 0;
  uint8_t line_state = VariantNone;
  bool jit_ready = false;
  bool jit_pending = false;
  bool line_jit_ready = false;
  bool caseless = false;
  pcre2_code *sticky_code = nullptr;
  size_t sticky_length = 0;
  uint8_t sticky_state = VariantNone;

  char *sticky_text() { return reinterpret_cast<char *>(this + 1); }
  uint8_t interpreted = 0;
};

struct Context {
  ant_regexp_context_t shared;
  pcre2_jit_stack *stack = nullptr;
  pcre2_match_context *deep = nullptr;
  pcre2_jit_stack *deep_stack = nullptr;
  bool deep_used = false;
  Stack native_stack;
  ant_regexp_line_breaks_t line_breaks = nullptr;
};

State &state_of(const ant_regexp_t *re) {
  return *static_cast<State *>(re->engine);
}

Context &context_of(ant_regexp_context_t *shared) {
  return *reinterpret_cast<Context *>(shared);
}

void limits(pcre2_match_context *context) {
  pcre2_set_match_limit(context, UINT32_MAX);
  pcre2_set_depth_limit(context, UINT32_MAX);
  pcre2_set_heap_limit(context, HeapLimitKib);
}

struct CompileContext {
  pcre2_compile_context *context = nullptr;

  ~CompileContext() { pcre2_compile_context_free(context); }

  pcre2_compile_context *get(bool caseless) {
    if (context) return context;
    context = pcre2_compile_context_create(nullptr);
    if (!context) return nullptr;
    pcre2_set_newline(context, PCRE2_NEWLINE_LF);
    pcre2_set_compile_extra_options(
      context, PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES | (caseless ? PCRE2_EXTRA_CASELESS_RESTRICT : 0)
    );
    return context;
  }
};

pcre2_code *build(const char *text, size_t length, bool lines, bool caseless, bool anchored) {
  static thread_local CompileContext contexts[2];
  pcre2_compile_context *context = contexts[caseless].get(caseless);
  if (!context) return nullptr;

  int error;
  PCRE2_SIZE offset;
  uint32_t options = PCRE2_UTF | PCRE2_MATCH_UNSET_BACKREF | PCRE2_DOLLAR_ENDONLY | (lines ? PCRE2_ALT_CIRCUMFLEX : 0) |
    (caseless ? PCRE2_CASELESS : 0) | (anchored ? PCRE2_ANCHORED : 0);
  return pcre2_compile(reinterpret_cast<PCRE2_SPTR>(text), length, options, &error, &offset, context);
}

uint32_t decode(const uint8_t *at, const uint8_t *end, size_t *width) {
  uint8_t lead = *at;
  size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
  if (size > static_cast<size_t>(end - at)) size = static_cast<size_t>(end - at);
  uint32_t cp = size == 1 ? lead : size == 2 ? lead & 0x1F : size == 3 ? lead & 0x0F : lead & 0x07;
  for (size_t i = 1; i < size; i++) cp = (cp << 6) | (at[i] & 0x3F);
  *width = size;
  return cp;
}

int callout(pcre2_callout_block *block, void *data) {
  const ant_regexp_t *re = static_cast<const ant_regexp_t *>(data);
  bool unicode = re->flags & (ANT_REGEXP_UNICODE | ANT_REGEXP_UNICODE_SETS);
  uint32_t group = block->callout_number;
  if (!group || group >= block->capture_top) return 0;

  PCRE2_SIZE from = block->offset_vector[2 * group], to = block->offset_vector[2 * group + 1];
  if (from == PCRE2_UNSET) return 0;

  const uint8_t *subject = block->subject;
  const uint8_t *source = subject + from, *source_end = subject + to;
  const uint8_t *at = subject + block->current_position, *end = subject + block->subject_length;
  while (source < source_end) {
    if (at >= end) return 1;
    size_t a_width, b_width;
    uint32_t a = decode(source, source_end, &a_width);
    uint32_t b = decode(at, end, &b_width);
    if (a != b && canonicalize(a, unicode) != canonicalize(b, unicode)) return 1;
    source += a_width;
    at += b_width;
  }
  return 0;
}

bool line_breaks(const char *subject, size_t length) {
  if (memchr(subject, '\r', length)) return true;
  const char *at = subject, *end = subject + length;
  while ((at = static_cast<const char *>(memchr(at, 0xE2, static_cast<size_t>(end - at)))) && end - at >= 3) {
    if (static_cast<uint8_t>(at[1]) == 0x80 && (static_cast<uint8_t>(at[2]) == 0xA8 || static_cast<uint8_t>(at[2]) == 0xA9)) return true;
    at++;
  }
  return false;
}

bool line_prepare(State &state) {
  if (state.line_state == VariantReady) return true;
  if (state.line_state != VariantPending) return false;

  uint32_t captures = 0, line_captures = 0;
  pcre2_code *code = build(state.line_text, state.line_length, true, state.caseless, false);
  pcre2_pattern_info(state.code, PCRE2_INFO_CAPTURECOUNT, &captures);
  if (code) pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &line_captures);
  if (!code || captures != line_captures) {
    pcre2_code_free(code);
    state.line_state = VariantFailed;
    return false;
  }

  state.line_code = code;
  state.line_jit_ready = pcre2_jit_compile(code, PCRE2_JIT_COMPLETE) == 0;
  state.line_state = VariantReady;
  return true;
}

[[gnu::noinline]] bool sticky_prepare(State &state, size_t length) {
  if (state.sticky_state == VariantReady) return true;
  if (state.sticky_state != VariantPending) return false;
  if (state.interpreted == 0 && length < EagerSubject) return false;

  uint32_t captures = 0, sticky_captures = 0;
  pcre2_code *code = build(state.sticky_text(), state.sticky_length, false, state.caseless, true);
  pcre2_pattern_info(state.code, PCRE2_INFO_CAPTURECOUNT, &captures);
  if (code) pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &sticky_captures);
  if (!code || captures != sticky_captures || pcre2_jit_compile(code, PCRE2_JIT_COMPLETE) != 0) {
    pcre2_code_free(code);
    state.sticky_state = VariantFailed;
    return false;
  }

  state.sticky_code = code;
  state.sticky_state = VariantReady;
  return true;
}

[[gnu::noinline, gnu::cold]] bool tier_up(ant_regexp_t *re, State &state, size_t length) {
  if (state.interpreted == 0 && length < EagerSubject) return false;
  state.jit_pending = false;
  state.jit_ready = pcre2_jit_compile(state.code, PCRE2_JIT_COMPLETE) == 0;
  if (state.jit_ready && state.line_state == VariantNone) re->lean = state.code;
  return state.jit_ready;
}

[[gnu::noinline]] int deep_match(
  Context &context, ant_regexp_t *re, const pcre2_code *code, const char *subject, size_t length,
  size_t start, uint32_t options, pcre2_match_data *data
) {
  if (!context.deep_stack) {
    context.deep = pcre2_match_context_create(nullptr);
    context.deep_stack = context.deep ? pcre2_jit_stack_create(1024 * 1024, DeepStackMax, nullptr) : nullptr;
    if (!context.deep_stack) {
      pcre2_match_context_free(context.deep);
      context.deep = nullptr;
      return PCRE2_ERROR_NOMEMORY;
    }
    limits(context.deep);
    pcre2_jit_stack_assign(context.deep, nullptr, context.deep_stack);
  }

  context.deep_used = true;
  pcre2_set_callout(context.deep, re->has_callouts ? callout : nullptr, re);
  return pcre2_jit_match(code, reinterpret_cast<PCRE2_SPTR>(subject), length, start, options, data, context.deep);
}

[[gnu::noinline, gnu::cold]] bool promote(ant_regexp_t *re, ant_regexp_scope_t *scope) {
  Owned *owned = static_cast<Owned *>(re->engine);
  owned->promote = false;
  re->required_literal_len = required_literal(owned->pattern, re->required_literal);
  if (!pcre2_attach(*re, owned->pattern, nullptr, 0)) {
    re->required_literal_len = 0;
    return false;
  }

  free(re->scratch);
  owned->~Owned();
  free(owned);
  re->native = false;
  re->scratch = pcre2_match_data_create_from_pattern(state_of(re).code, nullptr);
  re->scratch_in_use = re->scratch != nullptr;
  scope->data = re->scratch;
  scope->lean = re->lean;
  return true;
}

[[gnu::noinline, gnu::cold]] bool refresh(ant_regexp_t *re, ant_regexp_scope_t *scope) {
  free(scope->data);
  scope->captures = false;
  scope->data = pcre2_match_data_create_from_pattern(state_of(re).code, nullptr);
  return scope->data != nullptr;
}

void *scratch_create(const ant_regexp_t *re) {
  if (re->native) return malloc(sizeof(size_t) * 2 * re->capture_count);
  return pcre2_match_data_create_from_pattern(state_of(re).code, nullptr);
}

}

bool pcre2_attach(ant_regexp_t &re, const Pattern &pattern, const char *source, size_t length) {
  Translation exact;
  pcre2_code *code;
  const char *text = source;
  size_t text_length = length;
  if (source && passes_through(source, length, pattern.flags, exact)) {
    exact.caseless = (pattern.flags & FlagIgnoreCase) != 0;
    bool rewritten = exact.text.size() != 0;
    if (rewritten) text = exact.text.data(), text_length = exact.text.size();
    code = build(text, text_length, false, exact.caseless, false);
  } else {
    exact.text.truncate(0);
    translate(pattern, false, exact);
    text = exact.text.data(), text_length = exact.text.size();
    code = build(text, text_length, false, exact.caseless, false);
  }
  if (!code) return false;

  bool sticky = (re.flags & ANT_REGEXP_STICKY) && !exact.line_anchors;
  State *state = new (allocate(nullptr, sizeof(State) + (sticky ? text_length : 0))) State();
  state->code = code;
  state->caseless = exact.caseless;
  state->jit_pending = true;
  if (sticky) {
    state->sticky_length = text_length;
    memcpy(state->sticky_text(), text, text_length);
    state->sticky_state = VariantPending;
  }
  if (exact.line_anchors) {
    Translation plain;
    translate(pattern, true, plain);
    state->line_length = plain.text.size();
    state->line_text = static_cast<char *>(allocate(nullptr, state->line_length + 1));
    memcpy(state->line_text, plain.text.data(), state->line_length);
    state->line_state = VariantPending;
  }

  uint32_t first_type = 0;
  pcre2_pattern_info(code, PCRE2_INFO_FIRSTCODETYPE, &first_type);
  if (first_type != 0) re.required_literal_len = 0;

  re.has_callouts = exact.callouts;
  re.engine = state;
  return true;
}

void pcre2_detach(ant_regexp_t &re) {
  State *state = static_cast<State *>(re.engine);
  pcre2_match_data_free(static_cast<pcre2_match_data *>(re.scratch));
  re.scratch = nullptr;
  pcre2_code_free(state->sticky_code);
  pcre2_code_free(state->line_code);
  pcre2_code_free(state->code);
  free(state->line_text);
  free(state);
  re.engine = nullptr;
}

}

using namespace ant::regexp;

ant_regexp_context_t *Ant_RegExp_ContextCreate(ant_regexp_line_breaks_t breaks) {
  Context *context = new (allocate(nullptr, sizeof(Context))) Context();
  pcre2_match_context *match = pcre2_match_context_create(nullptr);
  if (!match) {
    free(context);
    return nullptr;
  }
  limits(match);
  context->stack = pcre2_jit_stack_create(32 * 1024, 512 * 1024, nullptr);
  if (context->stack) pcre2_jit_stack_assign(match, nullptr, context->stack);
  context->shared.lean = match;
  context->shared.engine = context;
  context->line_breaks = breaks ? breaks : line_breaks;
  return &context->shared;
}

void Ant_RegExp_ContextTrim(ant_regexp_context_t *shared) {
  Context &context = context_of(shared);
  if (!context.deep_used && context.deep_stack) {
    pcre2_jit_stack_free(context.deep_stack);
    pcre2_match_context_free(context.deep);
    context.deep_stack = nullptr;
    context.deep = nullptr;
  }
  context.deep_used = false;
  context.native_stack.trim();
}

void Ant_RegExp_ContextDestroy(ant_regexp_context_t *shared) {
  if (!shared) return;
  Context &context = context_of(shared);
  pcre2_jit_stack_free(context.deep_stack);
  pcre2_match_context_free(context.deep);
  pcre2_jit_stack_free(context.stack);
  pcre2_match_context_free(static_cast<pcre2_match_context *>(shared->lean));
  context.native_stack.release();
  free(&context);
}

bool Ant_RegExp_ScopeBeginSlow(ant_regexp_t *re, ant_regexp_scope_t *scope) {
  scope->slow = false;
  scope->checked = false;
  scope->line = false;
  scope->lean = re->lean;
  if (re->scratch_in_use) {
    scope->borrowed = false;
    scope->captures = re->native;
    scope->data = scratch_create(re);
    return scope->data != nullptr;
  }
  re->scratch = scratch_create(re);
  if (!re->scratch) return false;
  re->scratch_in_use = true;
  scope->data = re->scratch;
  scope->borrowed = true;
  return true;
}

void Ant_RegExp_ScopeEndSlow(ant_regexp_scope_t *scope) {
  ant_regexp_t *re = scope->re;
  if (scope->borrowed) {
    re->scratch_in_use = false;
    if (scope->slow && !re->native) {
      State &state = state_of(re);
      pcre2_match_data *data = static_cast<pcre2_match_data *>(re->scratch);
      if (state.interpreted == 1 || pcre2_get_match_data_heapframes_size(data) > ScratchHeapKeep) {
        pcre2_match_data_free(data);
        re->scratch = nullptr;
      }
    }
  } else if (scope->captures) free(scope->data);
  else pcre2_match_data_free(static_cast<pcre2_match_data *>(scope->data));
  scope->data = nullptr;
}

[[gnu::always_inline]] void Ant_RegExp_Arm(ant_regexp_context_t *context, ant_regexp_t *re) {
  pcre2_set_callout(static_cast<pcre2_match_context *>(context->lean), callout, re);
}

[[gnu::always_inline]] int Ant_RegExp_Lean(
  const void *code, const char *subject, size_t length, size_t start,
  void *data, void *lean_context, size_t **ovector, uint32_t *ovcount
) {
  return pcre2_jit_match_lean(
    static_cast<const pcre2_code *>(code), reinterpret_cast<PCRE2_SPTR>(subject), length, start,
    static_cast<pcre2_match_data *>(data), static_cast<pcre2_match_context *>(lean_context), ovector, ovcount
  );
}

[[gnu::always_inline]] int Ant_RegExp_LeanNear(
  const void *code, const char *subject, size_t length, size_t start,
  void *data, void *lean_context, size_t **ovector, uint32_t *ovcount, int near
) {
  return pcre2_jit_match_lean_near(
    static_cast<const pcre2_code *>(code), reinterpret_cast<PCRE2_SPTR>(subject), length, start,
    static_cast<pcre2_match_data *>(data), static_cast<pcre2_match_context *>(lean_context), ovector, ovcount, near
  );
}

int Ant_RegExp_MatchSlow(
  ant_regexp_context_t *shared, ant_regexp_t *re, const char *subject, size_t length,
  size_t start, bool sticky, ant_regexp_scope_t *scope
) {
  scope->ovector = nullptr;
  scope->ovcount = 0;

  bool promoted = false;
  if (re->native) {
    Owned *owned = static_cast<Owned *>(re->engine);
    if (owned->promote && scope->borrowed) {
      size_t cost = (start < length ? length - start : 0) + PromoteCallCost;
      if (cost < owned->budget) owned->budget -= cost;
      else promoted = promote(re, scope);
    }
  }
  if (promoted && !scope->data) return ANT_REGEXP_NOMEMORY;

  if (re->native) {
    Native *native = &static_cast<Owned *>(re->engine)->native;
    size_t *captures = static_cast<size_t *>(scope->data);
    int status = native->match(context_of(shared).native_stack, reinterpret_cast<const uint8_t *>(subject), length, start, sticky, captures);
    if (status == 0) return ANT_REGEXP_NOMATCH;
    if (status < 0) return ANT_REGEXP_LIMIT;
    scope->ovector = captures;
    scope->ovcount = re->capture_count;
    return static_cast<int>(re->capture_count);
  }

  if (!scope->borrowed && scope->captures && !refresh(re, scope)) return ANT_REGEXP_NOMEMORY;

  Context &context = context_of(shared);
  State &state = state_of(re);
  pcre2_match_context *match = static_cast<pcre2_match_context *>(shared->lean);
  pcre2_match_data *data = static_cast<pcre2_match_data *>(scope->data);
  PCRE2_SPTR text = reinterpret_cast<PCRE2_SPTR>(subject);
  if (re->has_callouts) pcre2_set_callout(match, callout, re);

  uint32_t options = sticky ? PCRE2_ANCHORED : 0;
  pcre2_code *code = state.code;
  bool jit_ready = state.jit_ready;
  bool anchored = sticky && state.sticky_state != VariantNone && sticky_prepare(state, length);
  if (anchored) {
    options = 0;
    code = state.sticky_code;
    jit_ready = true;
  }
  if (state.line_state != VariantNone) {
    if (!scope->checked) {
      scope->line = !context.line_breaks(subject, length) && line_prepare(state);
      scope->checked = true;
    }
    if (scope->line) {
      code = state.line_code;
      jit_ready = state.line_jit_ready;
    }
  }

  int rc;
  if (options == 0 && (jit_ready || (state.jit_pending && code == state.code && tier_up(re, state, length)))) {
    if (length >= DeepSubjectMin && length >= re->lean_limit) {
      rc = deep_match(context, re, code, subject, length, start, options, data);
    } else {
      rc = pcre2_jit_match_lean(code, text, length, start, data, match, &scope->ovector, &scope->ovcount);
      if (rc != PCRE2_ERROR_JIT_STACKLIMIT) {
        if (!anchored) scope->lean = code;
        return rc;
      }
      if (length >= DeepSubjectMin && length < re->lean_limit) re->lean_limit = length;
      rc = deep_match(context, re, code, subject, length, start, options, data);
    }
  } else {
    if (state.interpreted < UINT8_MAX) state.interpreted++;
    scope->slow = true;
    rc = pcre2_match(code, text, length, start, options | PCRE2_NO_UTF_CHECK, data, match);
  }

  if (rc >= 0) {
    scope->ovector = pcre2_get_ovector_pointer(data);
    scope->ovcount = pcre2_get_ovector_count(data);
  }
  return rc;
}
