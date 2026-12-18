#pragma once

#include <new>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "regexp/regexp.h"

namespace ant::regexp {

[[noreturn]] void out_of_memory();

inline void *allocate(void *block, size_t size) {
  void *grown = realloc(block, size ? size : 1);
  if (!grown) out_of_memory();
  return grown;
}

template <class T>
class Vec {
public:
  Vec() = default;
  Vec(const Vec &) = delete;
  Vec &operator=(const Vec &) = delete;
  Vec(Vec &&other) noexcept : items(other.items), count(other.count), capacity(other.capacity) {
    other.items = nullptr;
    other.count = other.capacity = 0;
  }
  Vec &operator=(Vec &&other) noexcept {
    if (this != &other) {
      clear();
      free(items);
      items = other.items;
      count = other.count;
      capacity = other.capacity;
      other.items = nullptr;
      other.count = other.capacity = 0;
    }
    return *this;
  }
  ~Vec() {
    clear();
    free(items);
  }

  uint32_t size() const { return count; }
  bool empty() const { return count == 0; }
  T *data() { return items; }
  const T *data() const { return items; }
  T &operator[](uint32_t index) { return items[index]; }
  const T &operator[](uint32_t index) const { return items[index]; }
  T &back() { return items[count - 1]; }
  T *begin() { return items; }
  T *end() { return items + count; }
  const T *begin() const { return items; }
  const T *end() const { return items + count; }

  void reserve(uint32_t wanted) {
    if (wanted <= capacity) return;
    uint32_t grown = capacity ? capacity * 2 : 8;
    while (grown < wanted) grown *= 2;
    T *moved = static_cast<T *>(allocate(nullptr, sizeof(T) * grown));
    for (uint32_t i = 0; i < count; i++) {
      new (&moved[i]) T(std::move(items[i]));
      items[i].~T();
    }
    free(items);
    items = moved;
    capacity = grown;
  }

  T &push(T value) {
    reserve(count + 1);
    return *new (&items[count++]) T(std::move(value));
  }

  void pop() { items[--count].~T(); }

  void clear() {
    while (count) pop();
  }

private:
  T *items = nullptr;
  uint32_t count = 0;
  uint32_t capacity = 0;
};

template <class T, uint32_t N>
class Inline {
public:
  Inline() = default;
  Inline(const Inline &) = delete;
  Inline &operator=(const Inline &) = delete;
  ~Inline() {
    if (items != local) free(items);
  }

  uint32_t size() const { return count; }
  T *data() { return items; }
  T &operator[](uint32_t index) { return items[index]; }
  const T &operator[](uint32_t index) const { return items[index]; }
  T &back() { return items[count - 1]; }
  const T *begin() const { return items; }
  const T *end() const { return items + count; }
  void truncate(uint32_t length) { count = length; }
  void pop() { count--; }

  void reserve(uint32_t wanted) {
    if (wanted <= capacity) return;
    uint32_t grown = capacity * 2;
    while (grown < wanted) grown *= 2;
    T *moved = static_cast<T *>(allocate(items == local ? nullptr : items, sizeof(T) * grown));
    if (items == local) memcpy(moved, local, sizeof(T) * count);
    items = moved;
    capacity = grown;
  }

  void push(T value) {
    if (count == capacity) reserve(count + 1);
    items[count++] = value;
  }

  void extend(uint32_t length) { count = length; }

private:
  T local[N];
  T *items = local;
  uint32_t count = 0;
  uint32_t capacity = N;
};

class Arena {
public:
  Arena() = default;
  Arena(const Arena &) = delete;
  Arena &operator=(const Arena &) = delete;
  ~Arena();

  void *take(size_t size) {
    size = (size + 15) & ~static_cast<size_t>(15);
    if (__builtin_expect(!head && size <= sizeof(local) - local_used, 1)) {
      void *taken = local + local_used;
      local_used += size;
      return taken;
    }
    return grow(size);
  }

  template <class T>
  T *make() {
    return new (take(sizeof(T))) T();
  }

  template <class T>
  T *array(size_t count) {
    return static_cast<T *>(take(sizeof(T) * (count ? count : 1)));
  }

private:
  struct Block {
    Block *next;
    size_t used;
    size_t size;
  };
  void *grow(size_t size);

  Block *head = nullptr;
  size_t local_used = 0;
  alignas(16) char local[1024];
};

enum : uint8_t {
  FlagIgnoreCase = ANT_REGEXP_IGNORE_CASE,
  FlagMultiline = ANT_REGEXP_MULTILINE,
  FlagDotAll = ANT_REGEXP_DOT_ALL,
  FlagUnicode = ANT_REGEXP_UNICODE,
  FlagUnicodeSets = ANT_REGEXP_UNICODE_SETS,
};

constexpr uint32_t Infinite = UINT32_MAX;
constexpr uint32_t MaxCodePoint = 0x10FFFF;

uint32_t canonicalize(uint32_t cp, bool unicode);

constexpr uint32_t MaxCaseVariants = 8;
uint32_t case_variants(uint32_t cp, bool unicode, uint32_t *out);

enum class Error : uint8_t {
  None,
#define REGEXP_SYNTAX_ERROR(id, message) id,
#include "regexp/syntax_errors.h"
};

enum class Property : uint8_t { Category, Script, Binary, Strings };

const char *message(Error error);
bool known_property(Property kind, const char *name);
bool id_start(uint32_t cp);
bool id_continue(uint32_t cp);
bool folds_within_ascii(uint32_t cp, bool unicode);
const bool *ascii_fold_escapes(bool unicode);

class Edges {
public:
  Edges() = default;
  Edges(const Edges &other) { assign(other); }
  Edges(Edges &&other) noexcept { take(other); }
  Edges &operator=(const Edges &other) {
    if (this != &other) {
      release();
      assign(other);
    }
    return *this;
  }
  Edges &operator=(Edges &&other) noexcept {
    if (this != &other) {
      release();
      take(other);
    }
    return *this;
  }
  ~Edges() { release(); }

  uint32_t size() const { return count; }
  bool empty() const { return count == 0; }
  const uint32_t *data() const { return items; }
  uint32_t operator[](uint32_t index) const { return items[index]; }
  bool borrowed() const { return capacity == 0; }
  uint32_t back() const { return items[count - 1]; }
  uint32_t &back() {
    if (borrowed()) reserve(count);
    return items[count - 1];
  }

  void borrow(const uint32_t *points, uint32_t length) {
    release();
    items = const_cast<uint32_t *>(points);
    count = length;
    capacity = 0;
  }

  void reserve(uint32_t wanted) {
    if (wanted <= capacity) return;
    uint32_t room = wanted < 16 ? 16 : wanted;
    bool owned = items != local && !borrowed();
    uint32_t *grown = static_cast<uint32_t *>(allocate(owned ? items : nullptr, sizeof(uint32_t) * room));
    if (!owned) memcpy(grown, items, sizeof(uint32_t) * count);
    items = grown;
    capacity = room;
  }

  void push(uint32_t value) {
    if (count >= capacity) reserve(count < 8 ? 16 : count * 2);
    items[count++] = value;
  }

  uint32_t *writable(uint32_t room) {
    reserve(room);
    return items;
  }

  void resize(uint32_t length) { count = length; }

  void append(const uint32_t *points, uint32_t length) {
    reserve(count + length);
    memcpy(items + count, points, sizeof(uint32_t) * length);
    count += length;
  }

private:
  uint32_t local[16];
  uint32_t *items = local;
  uint32_t count = 0;
  uint32_t capacity = 16;

  void release() {
    if (items != local && !borrowed()) free(items);
    items = local;
    count = 0;
    capacity = 16;
  }

  void assign(const Edges &other) {
    if (other.borrowed()) {
      items = other.items;
      count = other.count;
      capacity = 0;
      return;
    }
    if (other.count > capacity) {
      capacity = other.count;
      items = static_cast<uint32_t *>(allocate(nullptr, sizeof(uint32_t) * capacity));
    }
    count = other.count;
    memcpy(items, other.items, sizeof(uint32_t) * count);
  }

  void take(Edges &other) {
    count = other.count;
    if (other.items == other.local) {
      memcpy(local, other.local, sizeof(uint32_t) * count);
      return;
    }
    items = other.items;
    capacity = other.capacity;
    other.items = other.local;
    other.count = 0;
    other.capacity = 16;
  }
};

class CharSet {
public:

  static CharSet all();
  static CharSet folded();
  static CharSet from(const uint32_t *points, uint32_t length) {
    CharSet set;
    set.edges.append(points, length);
    return set;
  }

  void add(uint32_t first, uint32_t last);
  void unite(const CharSet &other);
  void intersect(const CharSet &other);
  void subtract(const CharSet &other);
  void invert();
  void canonicalize(bool unicode);

  bool empty() const { return edges.empty(); }
  bool shared() const { return edges.borrowed(); }
  void borrow(const CharSet &other) { edges.borrow(other.edges.data(), other.edges.size()); }
  bool contains(uint32_t cp) const;
  uint32_t size() const { return edges.size(); }
  const uint32_t *points() const { return edges.data(); }
  uint32_t last() const { return edges.empty() ? 0 : edges[edges.size() - 1] - 1; }

  void close_over_case(bool unicode);
  void add_case_sources(bool unicode);

  bool general_category(const char *name, bool negated);
  bool script(const char *name, bool extensions, bool negated);
  bool binary(const char *name, bool negated);

private:
  Edges edges;

  void combine(const CharSet &other, int operation);
  void insert(uint32_t first, uint32_t end);
  void merge(const CharSet &other);
};

struct Text {
  Vec<uint32_t> units;
};

class ClassValue {
public:
  CharSet set;
  Vec<Text> strings;

  void add_string(const uint32_t *units, uint32_t length);
  void unite(ClassValue &other);
  void intersect(const ClassValue &other);
  void subtract(const ClassValue &other);
  bool sequences(const char *name);
  bool has_string(const uint32_t *units, uint32_t length) const;
};

enum class NodeKind : uint8_t {
  Empty,
  Char,
  Any,
  Set,
  LineStart,
  LineEnd,
  WordBoundary,
  NotWordBoundary,
  Backref,
  Group,
  Look,
  Repeat,
  Alternation,
  Sequence,
};

struct Node {
  NodeKind kind = NodeKind::Empty;
  uint8_t flags = 0;
  bool behind = false;
  bool negate = false;
  bool greedy = true;
  bool nullable = true;
  bool captures = false;
  char shorthand = 0;
  uint32_t value = 0;
  uint32_t min = 0;
  uint32_t max = 0;
  uint32_t group_first = 0;
  uint32_t group_last = 0;
  Node *child = nullptr;
  Node **children = nullptr;
  uint32_t count = 0;
};

constexpr uint32_t TwoByteFirst = 0x80;
constexpr uint32_t TwoByteEnd = 0x800;
constexpr uint32_t TwoByteMapEdges = 64;

struct ClassMatch {
  const uint32_t *points;
  uint32_t length;
  uint32_t two_first;
  uint32_t two_count;
  bool invert;
  bool two_mapped;
  bool ascii[128];
  uint8_t two[];

  bool two_byte(uint32_t cp) const {
    uint32_t bit = cp - two_first;
    if (bit < two_count) return (two[bit >> 3] >> (bit & 7)) & 1;
    return two_mapped ? invert : search(cp);
  }

  bool test(uint32_t cp) const {
    if (cp < TwoByteFirst) return ascii[cp];
    if (cp < TwoByteEnd) return two_byte(cp);
    return search(cp);
  }

  bool search(uint32_t cp) const {
    uint32_t low = 0, high = length;
    while (low < high) {
      uint32_t middle = (low + high) / 2;
      if (points[middle] <= cp) low = middle + 1;
      else high = middle;
    }
    return ((low & 1) != 0) != invert;
  }
};

struct ClassSet {
  uint32_t *points;
  uint32_t length;
  bool invert;
  bool fold;
  bool unicode;
  bool beyond_ascii;
  ClassMatch *match;
};

struct GroupName {
  char *text = nullptr;
  uint32_t length = 0;
  uint32_t group = 0;
};

struct Reference {
  uint32_t *groups = nullptr;
  uint32_t count = 0;
};

struct Pattern {
  Arena arena;
  Node *root = nullptr;
  uint8_t flags = 0;
  bool folds = false;
  bool units = false;
  bool routed = false;
  uint32_t set_points = 0;
  uint32_t groups = 1;
  Inline<ClassSet, 8> sets;
  Vec<GroupName> names;
  Vec<Reference> references;

  Pattern() = default;
  Pattern(const Pattern &) = delete;
  ~Pattern() {
    for (GroupName &name : names) free(name.text);
    for (Reference &reference : references) free(reference.groups);
  }
};

Error parse(Pattern &pattern, const char *source, size_t length, uint32_t flags, bool build);

enum class Op : uint8_t {
  Char,
  CharEither,
  CharPair,
  CharFold,
  Any,
  Set,
  LineStart,
  LineEnd,
  WordBoundary,
  NotWordBoundary,
  Backref,
  Save,
  Reset,
  Jump,
  Split,
  Run,
  RegisterSet,
  RegisterAdd,
  BranchBelow,
  BranchReached,
  Mark,
  Progress,
  LookBegin,
  LookEnd,
  Match,
};

enum : uint8_t {
  InstBackward = 1 << 0,
  InstMultiline = 1 << 1,
  InstDotAll = 1 << 2,
  InstFold = 1 << 3,
  InstNegate = 1 << 4,
  InstLazy = 1 << 5,
  InstCounted = 1 << 6,
};

struct Inst {
  Op op;
  uint8_t flags;
  uint16_t x;
  uint32_t a;
  uint32_t b;
};

struct Entry {
  uint32_t kind;
  uint32_t pc;
  size_t a;
  size_t b;
};

struct Stack {
  Entry *entries = nullptr;
  size_t capacity = 0;
  bool used = false;

  void trim();
  void release();
};

}

namespace ant::regexp {

struct Native {
  Pattern &pattern;
  Vec<Inst> code;
  uint32_t registers = 0;
  bool unicode = false;
  bool anchored = false;
  bool filtered = false;
  uint8_t first_count = 0;
  uint8_t first_byte = 0;
  uint8_t prefix_length = 0;
  uint64_t second = ~static_cast<uint64_t>(0);
  union {
    bool first[256] = {};
    char prefix[ANT_REGEXP_LITERAL_MAX];
  };

  size_t local_slots[8];
  size_t *slots = nullptr;
  size_t *values = nullptr;

  explicit Native(Pattern &pattern) : pattern(pattern) {}
  Native(const Native &) = delete;
  ~Native() {
    if (slots != local_slots) free(slots);
    free(values);
  }

  bool compile();
  int match(Stack &stack, const uint8_t *subject, size_t length, size_t start, bool sticky, size_t *captures);
};

struct Facts {
  bool native = false;
  bool code_units = false;
  bool nullable = false;
};

Facts analyze(const Pattern &pattern);
bool literal(const Pattern &pattern, char *out, uint8_t *length, bool *anchored);
uint8_t required_literal(const Pattern &pattern, char *out);

struct Translation {
  Inline<char, 1024> text;
  bool callouts = false;
  bool line_anchors = false;
  bool caseless = false;
};

void translate(const Pattern &pattern, bool plain_lines, Translation &out);

struct Owned {
  Pattern pattern;
  Native native{pattern};
  size_t budget = 0;
  bool promote = false;
};

constexpr uint32_t HeavySetPoints = 8;
constexpr size_t PromoteBytesPerPoint = 16;
constexpr size_t PromoteCallCost = 64;

bool passes_through(const char *source, size_t length, uint32_t flags, Translation &out);
bool pcre2_attach(ant_regexp_t &re, const Pattern &pattern, const char *source, size_t length);
void pcre2_detach(ant_regexp_t &re);

}
