#include "../regexp.hh"

#include <algorithm>

#define REGEXP_UNICODE_TABLES
#include "regexp_unicode.h"

extern "C" {
#include "unicode.h"
}

namespace ant::regexp {

[[noreturn]] void out_of_memory() {
  abort();
}

Arena::~Arena() {
  while (head) {
    Block *next = head->next;
    free(head);
    head = next;
  }
}

void *Arena::grow(size_t size) {
  if (!head || head->size - head->used < size) {
    size_t room = size > 4000 ? size : 4000;
    Block *block = static_cast<Block *>(allocate(nullptr, sizeof(Block) + room));
    block->next = head;
    block->used = 0;
    block->size = room;
    head = block;
  }
  void *taken = reinterpret_cast<char *>(head + 1) + head->used;
  head->used += size;
  return taken;
}

namespace {

class Reader {
public:
  explicit Reader(uint32_t offset) : at(regexp_unicode_bytes + offset) {}

  uint32_t next() {
    uint32_t value = 0;
    for (int shift = 0;; shift += 7) {
      uint8_t byte = *at++;
      value |= static_cast<uint32_t>(byte & 0x7F) << shift;
      if (!(byte & 0x80)) return value;
    }
  }

  uint8_t byte() { return *at++; }

  int32_t next_signed() {
    uint32_t value = next();
    return (value & 1) ? -static_cast<int32_t>(value >> 1) - 1 : static_cast<int32_t>(value >> 1);
  }

private:
  const uint8_t *at;
};

struct Mapping {
  struct Pair {
    uint32_t key;
    uint32_t value;
  };

  uint32_t *from;
  uint32_t *to;
  Pair *sources;
  uint32_t count;

  explicit Mapping(const regexp_unicode_entry_t &entry) : count(entry.count) {
    from = static_cast<uint32_t *>(allocate(nullptr, sizeof(uint32_t) * count * 2));
    to = from + count;
    sources = static_cast<Pair *>(allocate(nullptr, sizeof(Pair) * count));
    Reader reader(entry.offset);
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; i++) {
      previous += reader.next();
      from[i] = previous;
      to[i] = static_cast<uint32_t>(static_cast<int32_t>(previous) + reader.next_signed());
      sources[i] = Pair{ to[i], from[i] };
    }
    std::sort(sources, sources + count, [](const Pair &a, const Pair &b) { return a.key < b.key; });
  }

  uint32_t first_from(uint32_t cp) const {
    return static_cast<uint32_t>(std::lower_bound(from, from + count, cp) - from);
  }

  uint32_t first_source(uint32_t cp) const {
    const Pair *at = std::lower_bound(sources, sources + count, cp, [](const Pair &pair, uint32_t key) { return pair.key < key; });
    return static_cast<uint32_t>(at - sources);
  }

  uint32_t find(uint32_t cp) const {
    uint32_t low = 0, high = count;
    while (low < high) {
      uint32_t middle = (low + high) / 2;
      if (from[middle] < cp) low = middle + 1;
      else high = middle;
    }
    return low < count && from[low] == cp ? to[low] : cp;
  }
};

const Mapping &mapping(bool unicode) {
  static const Mapping fold(regexp_unicode_fold);
  static const Mapping upper(regexp_unicode_upper);
  return unicode ? fold : upper;
}

template <size_t N>
const regexp_unicode_entry_t *lookup(const regexp_unicode_entry_t (&table)[N], const char *name) {
  size_t low = 0, high = N;
  while (low < high) {
    size_t middle = (low + high) / 2;
    int order = strcmp(table[middle].name, name);
    if (order == 0) return &table[middle];
    if (order < 0) low = middle + 1;
    else high = middle;
  }
  return nullptr;
}

}

const char *message(Error error) {
  static const char *const messages[] = {
    nullptr,
#define REGEXP_SYNTAX_ERROR(id, message) message,
#include "regexp/syntax_errors.h"
  };
  return messages[static_cast<uint8_t>(error)];
}

bool known_property(Property kind, const char *name) {
  switch (kind) {
    case Property::Category: return lookup(regexp_unicode_categories, name) != nullptr;
    case Property::Script: return lookup(regexp_unicode_scripts, name) != nullptr;
    case Property::Binary: return lookup(regexp_unicode_binary, name) != nullptr;
    case Property::Strings: return lookup(regexp_unicode_strings, name) != nullptr;
  }
  return false;
}

bool id_start(uint32_t cp) {
  if (cp < 128) return cp == '$' || cp == '_' || ((cp | 32) >= 'a' && (cp | 32) <= 'z');
  return unicode_is_id_start(cp);
}

bool id_continue(uint32_t cp) {
  if (cp < 128) return cp == '$' || cp == '_' || ((cp | 32) >= 'a' && (cp | 32) <= 'z') || (cp >= '0' && cp <= '9');
  return unicode_is_id_continue(cp);
}

const bool *ascii_fold_escapes(bool unicode) {
  struct Reach {
    bool beyond[128] = {};
    explicit Reach(bool unicode) {
      const Mapping &map = mapping(unicode);
      for (uint32_t i = 0; i < map.count; i++)
        if (map.from[i] >= 128 && map.to[i] < 128) beyond[map.to[i]] = beyond[map.to[i] ^ 32] = true;
    }
  };
  static const Reach folded(true), upper(false);
  return (unicode ? folded : upper).beyond;
}

bool folds_within_ascii(uint32_t cp, bool unicode) {
  return cp < 128 && !ascii_fold_escapes(unicode)[cp];
}

uint32_t canonicalize(uint32_t cp, bool unicode) {
  if (cp < 128) {
    if (unicode) return cp >= 'A' && cp <= 'Z' ? cp + 32 : cp;
    return cp >= 'a' && cp <= 'z' ? cp - 32 : cp;
  }
  return mapping(unicode).find(cp);
}

CharSet CharSet::all() {
  CharSet set;
  set.add(0, MaxCodePoint);
  return set;
}

CharSet CharSet::folded() {
  CharSet set = all();
  set.canonicalize(true);
  return set;
}

void CharSet::combine(const CharSet &other, int operation) {
  Edges result;
  uint32_t i = 0, j = 0, a = edges.size(), b = other.edges.size();
  bool inside = false;
  while (i < a || j < b) {
    uint32_t edge;
    if (j >= b || (i < a && edges[i] <= other.edges[j])) {
      edge = edges[i];
      if (j < b && other.edges[j] == edge) j++;
      i++;
    } else edge = other.edges[j++];

    bool left = i & 1, right = j & 1;
    bool now = operation == 0 ? left || right : operation == 1 ? left && right : left && !right;
    if (now != inside) {
      result.push(edge);
      inside = now;
    }
  }
  edges = std::move(result);
}

void CharSet::add(uint32_t first, uint32_t last) {
  if (edges.empty() || first > edges.back()) {
    edges.push(first);
    edges.push(last + 1);
    return;
  }
  if (first == edges.back()) {
    edges.back() = last + 1;
    return;
  }
  CharSet range;
  range.edges.push(first);
  range.edges.push(last + 1);
  combine(range, 0);
}

void CharSet::unite(const CharSet &other) { combine(other, 0); }
void CharSet::intersect(const CharSet &other) { combine(other, 1); }
void CharSet::subtract(const CharSet &other) { combine(other, 2); }

void CharSet::invert() {
  CharSet everything = all();
  everything.combine(*this, 2);
  edges = std::move(everything.edges);
}

static void add_sorted(CharSet &set, Vec<uint32_t> &points) {
  std::sort(points.begin(), points.end());
  for (uint32_t i = 0; i < points.size(); i++)
    if (i == 0 || points[i] != points[i - 1]) set.add(points[i], points[i]);
}

void CharSet::canonicalize(bool unicode) {
  const Mapping &map = mapping(unicode);
  uint32_t letters = unicode ? 'A' : 'a';
  int32_t shift = unicode ? 32 : -32;
  CharSet moved, mapped;
  Vec<uint32_t> images;
  for (uint32_t r = 0; r + 1 < edges.size(); r += 2) {
    uint32_t low = edges[r], high = edges[r + 1];
    uint32_t first = low > letters ? low : letters, end = high < letters + 26 ? high : letters + 26;
    if (first < end) {
      moved.add(first, end - 1);
      mapped.add(first + shift, end - 1 + shift);
    }
    for (uint32_t i = map.first_from(low > 128 ? low : 128); i < map.count && map.from[i] < high; i++) {
      moved.add(map.from[i], map.from[i]);
      images.push(map.to[i]);
    }
  }
  if (moved.empty()) return;

  if (!images.empty()) {
    CharSet extra;
    add_sorted(extra, images);
    mapped.unite(extra);
  }
  subtract(moved);
  unite(mapped);
}

void CharSet::close_over_case(bool unicode) {
  const Mapping &map = mapping(unicode);
  canonicalize(unicode);
  uint32_t letters = unicode ? 'a' : 'A';
  int32_t shift = unicode ? -32 : 32;
  CharSet added;
  Vec<uint32_t> sources;
  for (uint32_t r = 0; r + 1 < edges.size(); r += 2) {
    uint32_t low = edges[r], high = edges[r + 1];
    uint32_t first = low > letters ? low : letters, end = high < letters + 26 ? high : letters + 26;
    if (first < end) added.add(first + shift, end - 1 + shift);
    for (uint32_t i = map.first_source(low); i < map.count && map.sources[i].key < high; i++)
      if (map.sources[i].value >= 128) sources.push(map.sources[i].value);
  }
  if (!sources.empty()) {
    CharSet extra;
    add_sorted(extra, sources);
    added.unite(extra);
  }
  if (!added.empty()) unite(added);
}

bool CharSet::contains(uint32_t cp) const {
  uint32_t low = 0, high = edges.size();
  while (low < high) {
    uint32_t middle = (low + high) / 2;
    if (edges[middle] <= cp) low = middle + 1;
    else high = middle;
  }
  return (low & 1) != 0;
}

static void add_range(void *set, uint32_t first, uint32_t last) {
  static_cast<CharSet *>(set)->add(first, last);
}

static void build(CharSet &set, const regexp_unicode_entry_t &entry) {
  uint32_t base = entry.count >> REGEXP_UNICODE_BASE_SHIFT, count = entry.count & ((1u << REGEXP_UNICODE_BASE_SHIFT) - 1);
  if (base == REGEXP_UNICODE_BASE_CATEGORIES) {
    unicode_select_ranges(UNICODE_SELECT_CATEGORIES, entry.offset, add_range, &set);
    return;
  }

  CharSet removed;
  CharSet &stored = base ? removed : set;
  Reader reader(entry.offset);
  uint32_t previous = 0;
  for (uint32_t i = 0; i < count; i++) {
    uint32_t first = previous + reader.next();
    uint32_t last = first + reader.next();
    stored.add(first, last);
    previous = last + 1;
  }
  if (!base) return;

  unicode_select_ranges(base == REGEXP_UNICODE_BASE_ID_START ? UNICODE_SELECT_ID_START : UNICODE_SELECT_ID_CONTINUE, 0, add_range, &set);
  if (!removed.empty()) set.subtract(removed);
}

struct Loaded {
  uint32_t offset;
  uint32_t count;
  CharSet set;
};

static bool load(CharSet &set, const regexp_unicode_entry_t *entry) {
  if (!entry) return false;
  static thread_local Vec<Loaded> loaded;
  const CharSet *found = nullptr;
  for (uint32_t i = 0; i < loaded.size() && !found; i++)
    if (loaded[i].offset == entry->offset && loaded[i].count == entry->count) found = &loaded[i].set;
  if (!found) {
    Loaded fresh{entry->offset, entry->count, CharSet()};
    build(fresh.set, *entry);
    loaded.push(std::move(fresh));
    found = &loaded[loaded.size() - 1].set;
  }
  if (set.empty()) set = *found;
  else set.unite(*found);
  return true;
}

bool CharSet::general_category(const char *name) {
  return load(*this, lookup(regexp_unicode_categories, name));
}

bool CharSet::script(const char *name, bool extensions) {
  return load(*this, extensions ? lookup(regexp_unicode_extensions, name) : lookup(regexp_unicode_scripts, name));
}

bool CharSet::binary(const char *name) {
  return load(*this, lookup(regexp_unicode_binary, name));
}

void ClassValue::add_string(const uint32_t *units, uint32_t length) {
  if (length == 1) {
    set.add(units[0], units[0]);
    return;
  }
  if (has_string(units, length)) return;
  Text text;
  for (uint32_t i = 0; i < length; i++) text.units.push(units[i]);
  strings.push(std::move(text));
}

bool ClassValue::has_string(const uint32_t *units, uint32_t length) const {
  for (const Text &text : strings) {
    if (text.units.size() != length) continue;
    if (!length || !memcmp(text.units.data(), units, sizeof(uint32_t) * length)) return true;
  }
  return false;
}

void ClassValue::unite(ClassValue &other) {
  set.unite(other.set);
  for (Text &text : other.strings) add_string(text.units.data(), text.units.size());
}

void ClassValue::intersect(const ClassValue &other) {
  set.intersect(other.set);
  Vec<Text> kept;
  for (Text &text : strings)
    if (other.has_string(text.units.data(), text.units.size())) kept.push(std::move(text));
  strings = std::move(kept);
}

void ClassValue::subtract(const ClassValue &other) {
  set.subtract(other.set);
  Vec<Text> kept;
  for (Text &text : strings)
    if (!other.has_string(text.units.data(), text.units.size())) kept.push(std::move(text));
  strings = std::move(kept);
}

static const Vec<uint32_t> &sequence_tokens() {
  static const Vec<uint32_t> tokens = [] {
    Vec<uint32_t> list;
    Reader reader(regexp_unicode_tokens.offset);
    for (uint32_t i = 0; i < regexp_unicode_tokens.count; i++) list.push(static_cast<uint32_t>(0x1F300 + reader.next_signed()));
    return list;
  }();
  return tokens;
}

static void load_sequences(ClassValue &value, size_t index) {
  const regexp_unicode_entry_t &entry = regexp_unicode_strings[index];
  const Vec<uint32_t> &tokens = sequence_tokens();
  load(value.set, &regexp_unicode_string_sets[index]);

  Reader reader(entry.offset);
  Vec<uint32_t> units;
  for (uint32_t i = 0; i < entry.count; i++) {
    uint32_t shared = reader.byte(), fresh = reader.byte();
    while (units.size() > shared) units.pop();
    for (uint32_t k = 0; k < fresh; k++) {
      uint32_t code = reader.byte();
      if (code >= 0xF0) code = ((code - 0xF0) << 8) | reader.byte();
      units.push(tokens[code]);
    }
    Text text;
    for (uint32_t unit : units) text.units.push(unit);
    value.strings.push(std::move(text));
  }
}

bool ClassValue::sequences(const char *name) {
  const regexp_unicode_entry_t *entry = lookup(regexp_unicode_strings, name);
  if (!entry) return false;
  if (entry->count) {
    load_sequences(*this, static_cast<size_t>(entry - regexp_unicode_strings));
    return true;
  }
  for (size_t i = 0; i < sizeof(regexp_unicode_strings) / sizeof(regexp_unicode_strings[0]); i++)
    if (regexp_unicode_strings[i].count) load_sequences(*this, i);
  return true;
}

}
