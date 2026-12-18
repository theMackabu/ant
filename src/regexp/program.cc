#include "regexp.hh"

using namespace ant::regexp;

const char *Ant_RegExp_SyntaxError(const char *source, size_t length, uint32_t flags) {
  flags &= ~static_cast<uint32_t>(ANT_REGEXP_STICKY);
  Pattern pattern;
  return message(parse(pattern, source, length, flags, false));
}

static void describe(ant_regexp_t *re, const Pattern &pattern, const Facts &facts) {
  re->capture_count = pattern.groups;
  re->code_units = facts.code_units;

  if (uint32_t count = pattern.names.size()) {
    size_t bytes = 0;
    for (const GroupName &name : pattern.names) bytes += name.length;
    ant_regexp_name_t *names = static_cast<ant_regexp_name_t *>(allocate(nullptr, sizeof(*names) * count + bytes));
    char *text = reinterpret_cast<char *>(names + count);
    for (uint32_t i = 0; i < count; i++) {
      const GroupName &name = pattern.names[i];
      memcpy(text, name.text, name.length);
      names[i] = ant_regexp_name_t{ text, name.length, name.group };
      text += name.length;
    }
    re->names = names;
    re->name_count = count;
  }

  bool anchored = false;
  if (literal(pattern, re->literal, &re->literal_len, &anchored)) {
    re->plain_literal = !anchored;
    re->anchored_literal = anchored;
  }
}

static bool attach(ant_regexp_t *re, const Pattern &pattern, const char *source, size_t length) {
  re->required_literal_len = required_literal(pattern, re->required_literal);
  if (pcre2_attach(*re, pattern, source, length)) return true;
  re->required_literal_len = 0;
  return false;
}

namespace {

struct Spare {
  void *block = nullptr;
  ~Spare() { free(block); }
};

thread_local Spare spare;

Owned *owned_take() {
  Owned *owned = static_cast<Owned *>(spare.block ? spare.block : allocate(nullptr, sizeof(Owned)));
  spare.block = nullptr;
  new (&owned->pattern) Pattern;
  return owned;
}

void owned_give(Owned *owned) {
  owned->pattern.~Pattern();
  if (spare.block) free(owned);
  else spare.block = owned;
}

}

const char *Ant_RegExp_Init(ant_regexp_t *re, const char *source, size_t length, uint32_t flags) {
  memset(re, 0, sizeof(*re));
  re->lean_limit = ~static_cast<size_t>(0);
  re->flags = static_cast<uint8_t>(flags);
  flags &= ~static_cast<uint32_t>(ANT_REGEXP_STICKY);

  Owned *owned = owned_take();
  Pattern &pattern = owned->pattern;
  if (Error error = parse(pattern, source, length, flags, true); error != Error::None) {
    owned_give(owned);
    return message(error);
  }

  Facts facts = analyze(pattern);
  describe(re, pattern, facts);

  bool heavy = pattern.set_points >= HeavySetPoints;
  bool eligible = !facts.native;
  if (eligible && !heavy && attach(re, pattern, source, length)) {
    owned_give(owned);
    return nullptr;
  }

  new (&owned->native) Native(pattern);
  if (owned->native.compile()) {
    owned->promote = eligible && heavy;
    owned->budget = pattern.set_points * PromoteBytesPerPoint;
    re->engine = owned;
    re->native = true;
    return nullptr;
  }

  owned->native.~Native();
  bool attached = eligible && heavy && attach(re, pattern, source, length);
  owned_give(owned);
  if (attached) return nullptr;

  Ant_RegExp_Destroy(re);
  return message(Error::TOO_LARGE);
}

void Ant_RegExp_Destroy(ant_regexp_t *re) {
  if (re->native) {
    Owned *owned = static_cast<Owned *>(re->engine);
    owned->~Owned();
    free(owned);
    free(re->scratch);
  } else if (re->engine) pcre2_detach(*re);
  free(re->names);
  memset(re, 0, sizeof(*re));
}
