#include "../regexp.hh"

namespace ant::regexp {

namespace {

enum : uint8_t {
  Nullable = 1 << 0,
  Captures = 1 << 1,
  Skippable = 1 << 2,
  Backrefs = 1 << 3,
  Variable = 1 << 4,
  Checks = 1 << 5,
};

bool single(const Node *n) {
  return n->kind == NodeKind::Char || n->kind == NodeKind::Any || n->kind == NodeKind::Set;
}

bool surrogate(uint32_t cp) {
  return cp >= 0xD800 && cp <= 0xDFFF;
}

class Analysis {
public:
  explicit Analysis(const Pattern &pattern) : pattern(pattern) {}

  Facts run() {
    uint8_t root = visit(pattern.root);
    Facts facts;
    facts.nullable = (root & Nullable) != 0;
    facts.native = native || duplicate_names();
    facts.code_units = !(pattern.flags & (FlagUnicode | FlagUnicodeSets)) && (units || facts.nullable);
    return facts;
  }

private:
  const Pattern &pattern;
  bool native = false;
  bool units = false;

  bool duplicate_names() const {
    for (uint32_t i = 0; i < pattern.names.size(); i++) {
      for (uint32_t j = 0; j < i; j++) {
        const GroupName &a = pattern.names[i], &b = pattern.names[j];
        if (a.length == b.length && !memcmp(a.text, b.text, a.length)) return true;
      }
    }
    return false;
  }

  uint8_t visit(const Node *n) {
    switch (n->kind) {
      case NodeKind::Char:
        units |= surrogate(n->value);
        return 0;
      case NodeKind::Any:
        units = true;
        return 0;
      case NodeKind::Set: {
        const ClassSet &set = pattern.sets[n->value];
        bool reaches = false;
        for (uint32_t i = 0; i + 1 < set.length && !reaches; i += 2)
          reaches = set.points[i] <= 0xDFFF && set.points[i + 1] > 0xD800;
        units |= set.invert || reaches;
        return 0;
      }
      case NodeKind::LineEnd:
      case NodeKind::WordBoundary:
      case NodeKind::NotWordBoundary:
        return Nullable | Checks;
      case NodeKind::Backref:
        return Nullable | Backrefs;
      case NodeKind::Group:
        return visit(n->child) | (n->value ? Captures : 0);
      case NodeKind::Look: {
        uint8_t inner = visit(n->child);
        bool unsound = (inner & Variable) && (inner & Checks);
        if (n->behind && ((inner & (Captures | Backrefs)) || unsound)) native = true;
        return inner | Nullable | Checks;
      }
      case NodeKind::Repeat: {
        uint8_t inner = visit(n->child);
        if (!single(n->child)) {
          bool repeats = n->max > 1 && (inner & Captures) && (inner & (Skippable | Backrefs));
          if ((inner & Nullable) || repeats) native = true;
        }
        if (n->min == 0) inner |= Nullable | ((inner & Captures) ? Skippable : 0);
        if (n->min != n->max) inner |= Variable;
        return inner;
      }
      case NodeKind::Sequence: {
        uint8_t all = Nullable, any = 0;
        for (uint32_t i = 0; i < n->count; i++) {
          uint8_t part = visit(n->children[i]);
          all &= part;
          any |= part;
        }
        return (any & ~Nullable) | (all & Nullable);
      }
      case NodeKind::Alternation: {
        uint8_t any = 0;
        for (uint32_t i = 0; i < n->count; i++) any |= visit(n->children[i]);
        return any | Variable | ((any & Captures) ? Skippable : 0);
      }
      default:
        return Nullable;
    }
  }
};

size_t encode(char *out, uint32_t cp) {
  if (cp < 0x80) {
    out[0] = static_cast<char>(cp);
    return 1;
  }
  if (cp < 0x800) {
    out[0] = static_cast<char>(0xC0 | (cp >> 6));
    out[1] = static_cast<char>(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = static_cast<char>(0xE0 | (cp >> 12));
    out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[2] = static_cast<char>(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = static_cast<char>(0xF0 | (cp >> 18));
  out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
  out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
  out[3] = static_cast<char>(0x80 | (cp & 0x3F));
  return 4;
}

bool plain(const Node *n) {
  return n->kind == NodeKind::Char && !(n->flags & FlagIgnoreCase) && !surrogate(n->value);
}

}

Facts analyze(const Pattern &pattern) {
  if (pattern.routed) return Analysis(pattern).run();
  Facts facts;
  facts.nullable = pattern.root->nullable;
  facts.code_units = !(pattern.flags & (FlagUnicode | FlagUnicodeSets)) && (pattern.units || facts.nullable);
  return facts;
}

bool literal(const Pattern &pattern, char *out, uint8_t *length, bool *anchored) {
  const Node *root = pattern.root;
  Node *const *items = root->children;
  uint32_t count = root->count;
  const Node *only = root;
  if (root->kind != NodeKind::Sequence) {
    items = const_cast<Node *const *>(&only);
    count = 1;
  }

  uint32_t from = 0;
  *anchored = count > 1 && items[0]->kind == NodeKind::LineStart && !(items[0]->flags & FlagMultiline);
  if (*anchored) from = 1;

  size_t used = 0;
  for (uint32_t i = from; i < count; i++) {
    if (!plain(items[i])) return false;
    char bytes[4];
    size_t size = encode(bytes, items[i]->value);
    if (used + size > ANT_REGEXP_LITERAL_MAX) return false;
    memcpy(out + used, bytes, size);
    used += size;
  }
  if (!used) return false;
  *length = static_cast<uint8_t>(used);
  return true;
}

uint8_t required_literal(const Pattern &pattern, char *out) {
  if (pattern.flags & (FlagIgnoreCase | FlagUnicodeSets)) return 0;
  const Node *root = pattern.root;
  if (root->kind != NodeKind::Sequence) return 0;

  size_t best = 0, start = 0;
  for (uint32_t i = 0; i <= root->count; i++) {
    const Node *item = i < root->count ? root->children[i] : nullptr;
    if (item && plain(item) && item->value < 0x80) continue;
    size_t length = i - start < ANT_REGEXP_LITERAL_MAX ? i - start : ANT_REGEXP_LITERAL_MAX;
    if (length >= 4 && length > best) {
      for (size_t k = 0; k < length; k++) out[k] = static_cast<char>(root->children[start + k]->value);
      best = length;
    }
    start = i + 1;
  }
  return static_cast<uint8_t>(best);
}

}
