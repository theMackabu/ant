#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  ANT_REGEXP_IGNORE_CASE  = 1 << 0,
  ANT_REGEXP_MULTILINE    = 1 << 1,
  ANT_REGEXP_DOT_ALL      = 1 << 2,
  ANT_REGEXP_UNICODE      = 1 << 3,
  ANT_REGEXP_UNICODE_SETS = 1 << 4,
  ANT_REGEXP_STICKY       = 1 << 5,
};

enum {
  ANT_REGEXP_NOMATCH  = -1,
  ANT_REGEXP_RETRY    = -46,
  ANT_REGEXP_LIMIT    = -47,
  ANT_REGEXP_NOMEMORY = -48,
};

#define ANT_REGEXP_UNSET (~(size_t)0)
#define ANT_REGEXP_LITERAL_MAX 32

typedef struct {
  const char *name;
  uint32_t length;
  uint32_t group;
} ant_regexp_name_t;

typedef struct ant_regexp ant_regexp_t;
typedef struct ant_regexp_cache ant_regexp_cache_t;
typedef void (*ant_regexp_hook_t)(ant_regexp_t *re);

struct ant_regexp {
  void *lean;
  size_t lean_limit;
  void *scratch;
  void *engine;
  ant_regexp_name_t *names;
  size_t refs;
  uint32_t name_count;
  uint32_t capture_count;
  uint8_t flags;
  uint8_t tag;
  bool native;
  bool has_callouts;
  bool scratch_in_use;
  bool plain_literal;
  bool anchored_literal;
  bool code_units;
  uint8_t literal_len;
  uint8_t required_literal_len;
  char literal[ANT_REGEXP_LITERAL_MAX];
  char required_literal[ANT_REGEXP_LITERAL_MAX];
  char *pattern;
  size_t pattern_len;
  uint64_t hash;
  ant_regexp_hook_t release;
};

typedef struct ant_regexp_context {
  void *lean;
  void *engine;
} ant_regexp_context_t;

typedef struct {
  ant_regexp_t *re;
  void *data;
  void *lean;
  size_t *ovector;
  size_t literal[2];
  uint32_t ovcount;
  bool borrowed;
  bool slow;
  bool checked;
  bool line;
  bool captures;
} ant_regexp_scope_t;

const char *Ant_RegExp_SyntaxError(const char *pattern, size_t length, uint32_t flags);
const char *Ant_RegExp_Init(ant_regexp_t *re, const char *pattern, size_t length, uint32_t flags);
void Ant_RegExp_Destroy(ant_regexp_t *re);

ant_regexp_cache_t *Ant_RegExp_CacheCreate(size_t entry_size, ant_regexp_hook_t init, ant_regexp_hook_t release);
void Ant_RegExp_CacheAge(ant_regexp_cache_t *cache);
void Ant_RegExp_CacheDestroy(ant_regexp_cache_t *cache);
ant_regexp_t *Ant_RegExp_CacheGet(
  ant_regexp_cache_t *cache, const char *pattern, size_t length,
  uint32_t flags, uint8_t tag, uint64_t hash, const char **error
);
void Ant_RegExp_Release(ant_regexp_t *re);

typedef bool (*ant_regexp_line_breaks_t)(const char *subject, size_t length);

ant_regexp_context_t *Ant_RegExp_ContextCreate(ant_regexp_line_breaks_t line_breaks);
void Ant_RegExp_ContextDestroy(ant_regexp_context_t *context);
void Ant_RegExp_ContextTrim(ant_regexp_context_t *context);

bool Ant_RegExp_ScopeBeginSlow(ant_regexp_t *re, ant_regexp_scope_t *scope);
void Ant_RegExp_ScopeEndSlow(ant_regexp_scope_t *scope);
void Ant_RegExp_Arm(ant_regexp_context_t *context, ant_regexp_t *re);

const char *Ant_RegExp_Find(const char *haystack, size_t haystack_len, const char *needle, size_t needle_len);
static inline __attribute__((always_inline)) const char *Ant_RegExp_FindBytes(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len
) {
  enum { VECTOR_MIN = 64 };
  if (needle_len == 0 || needle_len > haystack_len) return NULL;

  const char *at = haystack, *last = haystack + (haystack_len - needle_len);
  do {
    at = (const char *)memchr(at, (unsigned char)needle[0], (size_t)(last - at) + 1);
    if (!at || needle_len == 1 || memcmp(at + 1, needle + 1, needle_len - 1) == 0) return at;
    at++;
    if (last - at >= VECTOR_MIN) return Ant_RegExp_Find(at, (size_t)(last - at) + needle_len, needle, needle_len);
  } while (at <= last);

  return NULL;
}

size_t Ant_RegExp_FindSpans(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len,
  size_t *cursor, size_t *spans, size_t capacity
);
void Ant_RegExp_SplitPairs(const char *subject, size_t length, char *out);
size_t Ant_RegExp_JoinPairs(const char *subject, size_t length, char *out);

int Ant_RegExp_Lean(
  const void *code, const char *subject, size_t length, size_t start,
  void *data, void *lean_context, size_t **ovector, uint32_t *ovcount
);
int Ant_RegExp_LeanNear(
  const void *code, const char *subject, size_t length, size_t start,
  void *data, void *lean_context, size_t **ovector, uint32_t *ovcount, int near
);
int Ant_RegExp_MatchSlow(
  ant_regexp_context_t *context, ant_regexp_t *re, const char *subject, size_t length,
  size_t start, bool sticky, ant_regexp_scope_t *scope
);

static inline __attribute__((always_inline)) bool Ant_RegExp_ScopeBegin(ant_regexp_t *re, ant_regexp_scope_t *scope) {
  scope->re = re;
  if (__builtin_expect(re->scratch_in_use || !re->scratch, 0)) return Ant_RegExp_ScopeBeginSlow(re, scope);
  re->scratch_in_use = true;
  scope->data = re->scratch;
  scope->lean = re->lean;
  scope->borrowed = true;
  scope->slow = false;
  scope->checked = false;
  scope->line = false;
  return true;
}

static inline __attribute__((always_inline)) void Ant_RegExp_ScopeEnd(ant_regexp_scope_t *scope) {
  if (!scope->data) return;
  if (__builtin_expect(!scope->borrowed || scope->slow, 0)) {
    Ant_RegExp_ScopeEndSlow(scope);
    return;
  }
  scope->re->scratch_in_use = false;
  scope->data = NULL;
}

static inline __attribute__((always_inline)) bool Ant_RegExp_IsLiteral(const ant_regexp_t *re) {
  return re->plain_literal || re->anchored_literal;
}

static inline __attribute__((always_inline)) int Ant_RegExp_MatchLiteral(
  const ant_regexp_t *re, const char *subject, size_t length, size_t start,
  ant_regexp_scope_t *scope, size_t **ovector, uint32_t *ovcount
) {
  size_t size = re->literal_len;
  if (re->plain_literal) {
    if (start > length) return ANT_REGEXP_NOMATCH;
    const char *match = Ant_RegExp_Find(subject + start, length - start, re->literal, size);
    if (!match) return ANT_REGEXP_NOMATCH;
    scope->literal[0] = (size_t)(match - subject);
  } else {
    if (start != 0 || length < size) return ANT_REGEXP_NOMATCH;
    for (size_t i = 0; i < size; i++)
      if (subject[i] != re->literal[i]) return ANT_REGEXP_NOMATCH;
    scope->literal[0] = 0;
  }
  scope->literal[1] = scope->literal[0] + size;
  *ovector = scope->literal;
  *ovcount = 1;
  return 1;
}

static inline __attribute__((always_inline)) int Ant_RegExp_Match(
  ant_regexp_context_t *context, ant_regexp_t *re, const char *subject, size_t length,
  size_t start, bool sticky, ant_regexp_scope_t *scope, size_t **ovector, uint32_t *ovcount
) {
  if (re->required_literal_len && length >= 128 && start <= length &&
      !Ant_RegExp_Find(subject + start, length - start, re->required_literal, re->required_literal_len))
    return ANT_REGEXP_NOMATCH;
  if (!scope->data && !Ant_RegExp_ScopeBegin(re, scope)) return ANT_REGEXP_NOMEMORY;
  if (__builtin_expect(scope->lean && !sticky && length < re->lean_limit, 1)) {
    if (__builtin_expect(re->has_callouts, 0)) Ant_RegExp_Arm(context, re);
    int rc = Ant_RegExp_Lean(scope->lean, subject, length, start, scope->data, context->lean, ovector, ovcount);
    if (__builtin_expect(rc != ANT_REGEXP_RETRY, 1)) return rc;
  }
  int rc = Ant_RegExp_MatchSlow(context, re, subject, length, start, sticky, scope);
  *ovector = scope->ovector;
  *ovcount = scope->ovcount;
  return rc;
}

#ifdef __cplusplus
}
#endif
