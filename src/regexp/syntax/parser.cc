#include "../regexp.hh"

#include <algorithm>

namespace ant::regexp {

namespace {

constexpr uint32_t End = 0x200000;
constexpr uint32_t MaxDepth = 2000;
constexpr uint32_t Lookahead = 3;
constexpr uint32_t MaxCaptures = (1 << 15) - 1;
constexpr uint32_t MaxCount = INT32_MAX;

bool is_digit(uint32_t c) { return c >= '0' && c <= '9'; }
bool is_octal(uint32_t c) { return c >= '0' && c <= '7'; }
bool is_lead(uint32_t c) { return c >= 0xD800 && c <= 0xDBFF; }
bool is_trail(uint32_t c) { return c >= 0xDC00 && c <= 0xDFFF; }
bool is_letter(uint32_t c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
uint32_t join(uint32_t lead, uint32_t trail) { return 0x10000 + ((lead - 0xD800) << 10) + (trail - 0xDC00); }

int hex_value(uint32_t c) {
  if (is_digit(c)) return static_cast<int>(c - '0');
  if ((c | 32) >= 'a' && (c | 32) <= 'f') return static_cast<int>((c | 32) - 'a' + 10);
  return -1;
}

struct Frame {
  uint32_t id = 0;
  uint32_t alternative = 0;
};

struct Span {
  uint32_t start = 0;
  uint32_t length = 0;
};

struct PendingName {
  Span text;
  Span path;
  uint32_t group = 0;
};

bool in_set(uint32_t c, const char *set) {
  return c && c < 0x80 && strchr(set, static_cast<int>(c)) != nullptr;
}

enum class Quantify : uint8_t { Atom, Lookahead, Lookbehind };
enum class Operand : uint8_t { Char, Escape, Strings, Nested, Range };

struct SetOperand {
  Operand type = Operand::Char;
  uint32_t cp = 0;
  bool strings = false;
  ClassValue value;
};

struct PendingReference {
  Span text;
  uint32_t number = 0;
};

struct Atom {
  bool is_set = false;
  uint32_t cp = 0;
  ClassValue value;
};

class Parser {
public:
  Parser(Pattern &pattern, uint32_t flags, bool build) : out(pattern), build(build) {
    unicode = (flags & (FlagUnicode | FlagUnicodeSets)) != 0;
    sets = (flags & FlagUnicodeSets) != 0;
    modifiers = static_cast<uint8_t>(flags & (FlagIgnoreCase | FlagMultiline | FlagDotAll));
    out.folds = (modifiers & FlagIgnoreCase) != 0;
  }

  Error run(const char *source, size_t length) {
    decode(source, length);
    frames.push(Frame{});
    Node *root = disjunction(0);
    if (!failed && pos != total) fail(Error::UNMATCHED_PAREN);
    if (!failed) resolve_references();
    if (failed) return error;
    out.root = root;
    out.groups = group_count + 1;
    if (build) finish_names();
    return Error::None;
  }

private:
  Pattern &out;
  Inline<uint32_t, 256> units;
  const uint32_t *at = nullptr;
  uint32_t total = 0;
  Inline<Node *, 64> pending;
  uint32_t pos = 0;
  bool unicode = false;
  bool sets = false;
  bool build = true;
  bool failed = false;
  bool named = false;
  bool scanned = false;
  Node scratch;
  Error error = Error::None;
  uint32_t next_frame = 0;
  Inline<Frame, 32> frames;
  uint8_t modifiers = 0;
  uint32_t group_count = 0;
  uint32_t group_total = 0;
  Inline<PendingName, 8> names;
  Inline<PendingReference, 8> references;
  Inline<uint32_t, 64> texts;
  Inline<Frame, 32> paths;

  uint32_t cur() const { return at[pos]; }
  uint32_t peek(uint32_t ahead) const { return at[pos + ahead]; }
  void advance(uint32_t count = 1) { pos = pos + count < total ? pos + count : total; }
  bool fold() const { return (modifiers & FlagIgnoreCase) != 0; }

  Node *fail(Error code) {
    if (!failed) {
      failed = true;
      error = code;
    }
    return node(NodeKind::Empty);
  }

  bool reject(Error code) {
    fail(code);
    return false;
  }

  bool eat(uint32_t c) {
    if (cur() != c) return false;
    advance();
    return true;
  }

  void decode(const char *source, size_t length) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(source);
    bool pending_lead = false;
    size_t plain = 0;
    units.reserve(static_cast<uint32_t>(length) + Lookahead);
    uint32_t *plain_units = units.data();
    while (plain < length && bytes[plain] < 0x80) {
      plain_units[plain] = bytes[plain];
      plain++;
    }
    units.extend(static_cast<uint32_t>(plain));
    for (size_t i = plain; i < length;) {
      uint32_t c = bytes[i];
      size_t width = 1;
      if (c >= 0x80) {
        size_t need = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        bool valid = need && i + need <= length;
        for (size_t k = 1; valid && k < need; k++) valid = (bytes[i + k] & 0xC0) == 0x80;
        if (valid) {
          c = need == 2 ? c & 0x1F : need == 3 ? c & 0x0F : c & 0x07;
          for (size_t k = 1; k < need; k++) c = (c << 6) | (bytes[i + k] & 0x3F);
          width = need;
        } else c = 0xFFFD;
      }
      i += width;
      if (c >= 0x10000 && !unicode) {
        units.push(0xD800 + ((c - 0x10000) >> 10));
        units.push(0xDC00 + ((c - 0x10000) & 0x3FF));
        pending_lead = false;
        continue;
      }
      if (unicode && pending_lead && is_trail(c)) {
        units.back() = join(units.back(), c);
        pending_lead = false;
        continue;
      }
      pending_lead = is_lead(c);
      units.push(c);
    }
    total = units.size();
    for (uint32_t i = 0; i < Lookahead; i++) units.push(End);
    at = units.data();
  }

  uint32_t total_groups() {
    if (!scanned) scan_groups();
    return group_total;
  }

  bool has_named() {
    if (!scanned) scan_groups();
    return named;
  }

  void scan_groups() {
    scanned = true;
    uint32_t depth = 0;
    for (uint32_t i = 0; i < total; i++) {
      uint32_t c = units[i];
      if (c == '\\') {
        i++;
      } else if (depth) {
        if (c == '[' && sets) depth++;
        else if (c == ']') depth--;
      } else if (c == '[') {
        depth = 1;
      } else if (c == '(') {
        if (units[i + 1] != '?') {
          group_total++;
        } else if (units[i + 2] == '<') {
          uint32_t after = units[i + 3];
          if (after == '=' || after == '!') continue;
          group_total++;
          named = true;
        }
      }
    }
  }

  Node *node(NodeKind kind) {
    if (!build) return &scratch;
    Node *made = out.arena.make<Node>();
    made->kind = kind;
    made->flags = modifiers;
    return made;
  }

  Node *any() {
    Node *made = node(NodeKind::Any);
    made->nullable = false;
    out.units = true;
    return made;
  }

  Node *character(uint32_t cp) {
    Node *made = node(NodeKind::Char);
    made->value = cp;
    made->nullable = false;
    if (cp >= 0xD800) out.units |= cp <= 0xDFFF;
    return made;
  }

  Node *list(NodeKind kind, Vec<Node *> &items) {
    if (kind == NodeKind::Sequence && items.size() == 1) return items[0];
    if (items.empty()) return node(NodeKind::Empty);
    Node *made = node(kind);
    made->count = items.size();
    made->children = out.arena.array<Node *>(items.size());
    memcpy(made->children, items.data(), sizeof(Node *) * items.size());
    bool sequence = kind == NodeKind::Sequence, nullable = sequence, captures = false;
    for (Node *item : items) {
      nullable = sequence ? nullable && item->nullable : nullable || item->nullable;
      captures |= item->captures;
    }
    made->nullable = nullable;
    made->captures = captures;
    return made;
  }

  static bool plain(uint32_t c) {
    static constexpr auto special = [] {
      struct { bool at[128] = {}; } table;
      for (char c : { '^', '$', '\\', '.', '*', '+', '?', '(', ')', '[', ']', '{', '}', '|' }) table.at[static_cast<int>(c)] = true;
      return table;
    }();
    return c < 128 ? !special.at[c] : c != End;
  }

  static bool quantifier(uint32_t c) {
    return c == '*' || c == '+' || c == '?' || c == '{';
  }

  Node *collect(NodeKind kind, uint32_t base) {
    uint32_t count = pending.size() - base;
    Node *made;
    if (!build) {
      made = &scratch;
    } else if (count == 1) {
      made = pending[base];
    } else if (count == 0) {
      made = node(NodeKind::Empty);
    } else {
      made = node(kind);
      made->count = count;
      made->children = out.arena.array<Node *>(count);
      memcpy(made->children, pending.data() + base, sizeof(Node *) * count);
      bool sequence = kind == NodeKind::Sequence, nullable = sequence, captures = false;
      for (uint32_t i = 0; i < count; i++) {
        const Node *item = made->children[i];
        nullable = sequence ? nullable && item->nullable : nullable || item->nullable;
        captures |= item->captures;
      }
      made->nullable = nullable;
      made->captures = captures;
    }
    pending.truncate(base);
    return made;
  }

  Node *disjunction(uint32_t depth) {
    if (depth > MaxDepth) return fail(Error::TOO_LARGE);
    uint32_t base = pending.size();
    for (;;) {
      Node *branch = alternative(depth);
      if (build) pending.push(branch);
      if (failed || !eat('|')) break;
      frames.back().alternative++;
    }
    return collect(NodeKind::Alternation, base);
  }

  Node *alternative(uint32_t depth) {
    uint32_t base = pending.size();
    while (!failed) {
      uint32_t c = cur();
      if (plain(c) && !quantifier(peek(1))) {
        advance();
        if (build) pending.push(character(c));
        continue;
      }
      if (c == End || c == '|' || c == ')') break;
      Node *made = term(depth);
      if (build) pending.push(made);
    }
    return collect(NodeKind::Sequence, base);
  }

  bool interval(uint32_t *min, uint32_t *max) {
    uint32_t saved = pos;
    advance();
    if (!is_digit(cur())) {
      pos = saved;
      return false;
    }
    uint32_t low = decimal(), high;
    if (eat('}')) {
      high = low;
    } else if (eat(',')) {
      if (eat('}')) {
        high = Infinite;
      } else if (is_digit(cur())) {
        high = decimal();
        if (!eat('}')) {
          pos = saved;
          return false;
        }
      } else {
        pos = saved;
        return false;
      }
    } else {
      pos = saved;
      return false;
    }
    *min = low;
    *max = high;
    return true;
  }

  uint32_t decimal() {
    uint64_t value = 0;
    while (is_digit(cur())) {
      value = value * 10 + (cur() - '0');
      if (value > MaxCount) value = MaxCount;
      advance();
    }
    return static_cast<uint32_t>(value);
  }

  Node *quantified(Node *atom, uint32_t first_group, Quantify kind = Quantify::Atom) {
    uint32_t min, max;
    switch (cur()) {
      case '*': min = 0, max = Infinite; advance(); break;
      case '+': min = 1, max = Infinite; advance(); break;
      case '?': min = 0, max = 1; advance(); break;
      case '{':
        if (interval(&min, &max)) break;
        if (unicode) return fail(Error::INCOMPLETE_QUANTIFIER);
        return atom;
      default:
        return atom;
    }
    if (max < min) return fail(Error::RANGE_OUT_OF_ORDER);
    bool greedy = !eat('?');
    if (kind == Quantify::Lookbehind || (kind == Quantify::Lookahead && unicode)) return fail(Error::INVALID_QUANTIFIER);
    Node *repeat = node(NodeKind::Repeat);
    repeat->nullable = min == 0 || atom->nullable;
    repeat->captures = atom->captures;
    bool single = atom->kind == NodeKind::Char || atom->kind == NodeKind::Any || atom->kind == NodeKind::Set;
    out.routed |= !single && (atom->nullable || (max > 1 && atom->captures));
    repeat->greedy = greedy;
    repeat->min = min;
    repeat->max = max;
    repeat->child = atom;
    repeat->group_first = first_group + 1;
    repeat->group_last = group_count + 1;
    return repeat;
  }

  Node *term(uint32_t depth) {
    uint32_t first_group = group_count;
    uint32_t c = cur();
    switch (c) {
      case '^':
        advance();
        return node(NodeKind::LineStart);
      case '$':
        advance();
        return node(NodeKind::LineEnd);
      case '(':
        return group(depth, first_group);
      case '.':
        advance();
        return quantified(any(), first_group);
      case '[':
        return quantified(sets ? class_sets(depth) : class_ranges(), first_group);
      case '\\':
        if (peek(1) == 'b' || peek(1) == 'B') {
          advance(2);
          return node(units[pos - 1] == 'b' ? NodeKind::WordBoundary : NodeKind::NotWordBoundary);
        }
        return quantified(escape(), first_group);
      case '*': case '+': case '?':
        return fail(Error::NOTHING_TO_REPEAT);
      case '{': {
        uint32_t min, max;
        if (interval(&min, &max)) return fail(Error::NOTHING_TO_REPEAT);
        if (unicode) return fail(Error::LONE_QUANTIFIER_BRACKETS);
        advance();
        return quantified(character('{'), first_group);
      }
      case '}': case ']':
        if (unicode) return fail(Error::LONE_QUANTIFIER_BRACKETS);
        advance();
        return quantified(character(c), first_group);
      default:
        advance();
        return quantified(character(c), first_group);
    }
  }

  Node *group(uint32_t depth, uint32_t first_group) {
    enum { Capture, Plain, Lookahead, Lookbehind } type = Capture;
    bool is_named = false, negate = false;
    uint8_t changed = modifiers;
    advance();
    if (cur() == '?') {
      bool pending = false, positive = true;
      uint8_t seen = 0;
      do {
        uint32_t c = peek(1);
        uint8_t bit = c == 'i' ? FlagIgnoreCase : c == 'm' ? FlagMultiline : c == 's' ? FlagDotAll : 0;
        if (c == '-') {
          advance();
          pending = true;
          if (!positive) return fail(Error::MULTIPLE_FLAG_DASHES);
          positive = false;
        } else if (bit) {
          advance();
          pending = true;
          if (seen & bit) return fail(Error::REPEATED_FLAG);
          seen |= bit;
          changed = positive ? changed | bit : changed & static_cast<uint8_t>(~bit);
        } else if (c == ':') {
          advance(2);
          pending = false;
          type = Plain;
        } else if (!pending && (c == '=' || c == '!')) {
          advance(2);
          type = Lookahead;
          negate = c == '!';
        } else if (!pending && c == '<') {
          advance();
          if (peek(1) == '=' || peek(1) == '!') {
            negate = peek(1) == '!';
            advance(2);
            type = Lookbehind;
          } else {
            is_named = true;
            advance();
          }
        } else return fail(Error::INVALID_GROUP);
      } while (pending);
      if (!positive && !seen) return fail(Error::INVALID_FLAG_GROUP);
    }

    uint32_t index = 0, slot = 0;
    if (type == Capture) {
      if (group_count >= MaxCaptures) return fail(Error::TOO_MANY_CAPTURES);
      index = ++group_count;
      if (is_named) {
        PendingName name;
        name.group = index;
        if (!group_name(&name.text)) return node(NodeKind::Empty);
        name.path = Span{ paths.size(), frames.size() };
        for (const Frame &frame : frames) paths.push(frame);
        slot = names.size();
        names.push(name);
      }
    }

    uint8_t saved = modifiers;
    if (type == Plain) modifiers = changed;
    out.folds |= (modifiers & FlagIgnoreCase) != 0;
    frames.push(Frame{ ++next_frame, 0 });
    Node *inner = disjunction(depth + 1);
    frames.pop();
    modifiers = saved;
    if (failed) return inner;
    if (!eat(')')) return fail(Error::UNTERMINATED_GROUP);
    if (is_named && !unique_name(slot)) return fail(Error::DUPLICATE_CAPTURE_GROUP_NAME);

    Node *made = node(type == Lookahead || type == Lookbehind ? NodeKind::Look : NodeKind::Group);
    made->nullable = type == Lookahead || type == Lookbehind || inner->nullable;
    out.routed |= type == Lookbehind || is_named;
    made->child = inner;
    made->value = index;
    made->captures = index != 0 || inner->captures;
    made->negate = negate;
    made->behind = type == Lookbehind;
    Quantify kind = type == Lookahead ? Quantify::Lookahead : type == Lookbehind ? Quantify::Lookbehind : Quantify::Atom;
    return quantified(made, first_group, kind);
  }

  bool exclusive(const PendingName &a, const PendingName &b) const {
    uint32_t shared = a.path.length < b.path.length ? a.path.length : b.path.length;
    for (uint32_t i = 0; i < shared; i++) {
      const Frame &left = paths[a.path.start + i], &right = paths[b.path.start + i];
      if (left.id != right.id) return false;
      if (left.alternative != right.alternative) return true;
    }
    return false;
  }

  bool unique_name(uint32_t slot) const {
    const PendingName &name = names[slot];
    for (uint32_t i = 0; i < names.size(); i++) {
      if (i == slot || !same(names[i].text, name.text)) continue;
      if (!exclusive(names[i], name)) return false;
    }
    return true;
  }

  void resolve_references() {
    for (const PendingReference &reference : references) {
      if (!reference.text.length) continue;
      bool found = false;
      for (uint32_t i = 0; i < names.size() && !found; i++) found = same(names[i].text, reference.text);
      if (!found) {
        fail(Error::INVALID_NAMED_CAPTURE_REFERENCED);
        return;
      }
    }
  }

  bool unicode_escape(uint32_t *out_cp) {
    uint32_t saved = pos;
    if (unicode && cur() == '{') {
      advance();
      uint32_t value = 0, digits = 0;
      while (hex_value(cur()) >= 0) {
        value = value * 16 + static_cast<uint32_t>(hex_value(cur()));
        if (value > MaxCodePoint) break;
        digits++;
        advance();
      }
      if (!digits || !eat('}')) {
        pos = saved;
        return false;
      }
      *out_cp = value;
      return true;
    }
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
      int digit = hex_value(cur());
      if (digit < 0) {
        pos = saved;
        return false;
      }
      value = value * 16 + static_cast<uint32_t>(digit);
      advance();
    }
    if (unicode && is_lead(value) && cur() == '\\' && peek(1) == 'u') {
      uint32_t after = pos;
      advance(2);
      uint32_t low = 0;
      bool ok = true;
      for (int i = 0; ok && i < 4; i++) {
        int digit = hex_value(cur());
        ok = digit >= 0;
        if (ok) {
          low = low * 16 + static_cast<uint32_t>(digit);
          advance();
        }
      }
      if (ok && is_trail(low)) value = join(value, low);
      else pos = after;
    }
    *out_cp = value;
    return true;
  }

  bool group_name(Span *text) {
    bool at_start = true;
    text->start = texts.size();
    for (;;) {
      uint32_t c = cur();
      advance();
      if (!unicode && is_lead(c) && is_trail(cur())) {
        c = join(c, cur());
        advance();
      }
      if (c == '\\' && cur() == 'u') {
        advance();
        bool saved = unicode;
        unicode = true;
        bool ok = unicode_escape(&c);
        unicode = saved;
        if (!ok) return reject(Error::INVALID_UNICODE_ESCAPE);
      }
      if (c == '\\') return reject(Error::INVALID_CAPTURE_GROUP_NAME);
      if (at_start) {
        if (!id_start(c)) return reject(Error::INVALID_CAPTURE_GROUP_NAME);
        at_start = false;
      } else if (c == '>') {
        text->length = texts.size() - text->start;
        return true;
      } else if (!id_continue(c)) {
        return reject(Error::INVALID_CAPTURE_GROUP_NAME);
      }
      texts.push(c);
    }
  }

  uint32_t legacy_octal() {
    uint32_t first = cur() - '0';
    uint32_t value = first;
    advance();
    if (is_octal(cur())) {
      value = value * 8 + (cur() - '0');
      advance();
      if (first <= 3 && is_octal(cur())) {
        value = value * 8 + (cur() - '0');
        advance();
      }
    }
    return value;
  }

  bool character_escape(uint32_t *out_cp, bool in_class) {
    uint32_t c = cur();
    switch (c) {
      case End:
        return reject(Error::ESCAPE_AT_END);
      case 'f': advance(); *out_cp = '\f'; return true;
      case 'n': advance(); *out_cp = '\n'; return true;
      case 'r': advance(); *out_cp = '\r'; return true;
      case 't': advance(); *out_cp = '\t'; return true;
      case 'v': advance(); *out_cp = '\v'; return true;
      case 'c': {
        uint32_t control = peek(1);
        if (is_letter(control) || (in_class && !unicode && (is_digit(control) || control == '_'))) {
          advance(2);
          *out_cp = control & 0x1F;
          return true;
        }
        if (unicode) return reject(Error::INVALID_UNICODE_ESCAPE);
        *out_cp = '\\';
        return true;
      }
      case '0':
        if (!is_digit(peek(1))) {
          advance();
          *out_cp = 0;
          return true;
        }
        [[fallthrough]];
      case '1': case '2': case '3': case '4': case '5': case '6': case '7':
        if (unicode) return reject(Error::INVALID_DECIMAL_ESCAPE);
        *out_cp = legacy_octal();
        return true;
      case 'x': {
        int high = hex_value(peek(1)), low = hex_value(peek(2));
        if (high >= 0 && low >= 0) {
          advance(3);
          *out_cp = static_cast<uint32_t>(high * 16 + low);
          return true;
        }
        if (unicode) return reject(Error::INVALID_ESCAPE);
        advance();
        *out_cp = 'x';
        return true;
      }
      case 'u': {
        advance();
        if (unicode_escape(out_cp)) return true;
        if (unicode) return reject(Error::INVALID_UNICODE_ESCAPE);
        *out_cp = 'u';
        return true;
      }
      default:
        break;
    }
    if (unicode) {
      bool allowed = in_set(c, "^$\\.*+?()[]{}|/") || (sets && in_class && in_set(c, "&-!#%,:;<=>@`~"));
      if (!allowed) return reject(Error::INVALID_ESCAPE);
    } else if (c == 'k' && in_class && has_named()) {
      return reject(Error::INVALID_ESCAPE);
    }
    advance();
    *out_cp = c;
    return true;
  }

  static CharSet digits() {
    CharSet set;
    set.add('0', '9');
    return set;
  }

  static CharSet spaces() {
    CharSet set;
    set.add(0x09, 0x0D);
    set.add(0x20, 0x20);
    set.add(0xA0, 0xA0);
    set.add(0x1680, 0x1680);
    set.add(0x2000, 0x200A);
    set.add(0x2028, 0x2029);
    set.add(0x202F, 0x202F);
    set.add(0x205F, 0x205F);
    set.add(0x3000, 0x3000);
    set.add(0xFEFF, 0xFEFF);
    return set;
  }

  CharSet words() const {
    CharSet set;
    set.add('0', '9');
    set.add('A', 'Z');
    set.add('_', '_');
    set.add('a', 'z');
    if (unicode && fold()) {
      set.add(0x17F, 0x17F);
      set.add(0x212A, 0x212A);
    }
    return set;
  }

  CharSet complement(const CharSet &set) const {
    if (!build) return CharSet();
    if (sets && fold()) {
      CharSet result = CharSet::folded();
      result.subtract(set);
      return result;
    }
    CharSet result = set;
    result.invert();
    return result;
  }

  void folded(CharSet &set) const {
    if (sets && fold()) set.canonicalize(true);
  }

  CharSet class_escape(uint32_t c) const {
    if (!build) return CharSet();
    CharSet set = (c | 32) == 'd' ? digits() : (c | 32) == 's' ? spaces() : words();
    if (c < 'a') return complement(set);
    folded(set);
    return set;
  }

  bool property(bool negate, ClassValue &value, bool *strings) {
    char name[64], text[64];
    size_t name_len = 0, text_len = 0;
    bool has_value = false;
    *strings = false;
    auto word = [](uint32_t c) { return c == '_' || is_digit(c) || is_letter(c); };
    if (!eat('{')) return false;
    for (; cur() != '}' && cur() != '='; advance()) {
      if (!word(cur()) || peek(1) == End || name_len + 1 >= sizeof(name)) return false;
      name[name_len++] = static_cast<char>(cur());
    }
    if (eat('=')) {
      has_value = true;
      for (; cur() != '}'; advance()) {
        if (!word(cur()) || peek(1) == End || text_len + 1 >= sizeof(text)) return false;
        text[text_len++] = static_cast<char>(cur());
      }
    }
    advance();
    name[name_len] = text[text_len] = '\0';

    Property kind;
    const char *key = name;
    bool extensions = false;
    if (has_value) {
      key = text;
      extensions = !strcmp(name, "Script_Extensions") || !strcmp(name, "scx");
      if (!strcmp(name, "General_Category") || !strcmp(name, "gc")) kind = Property::Category;
      else if (extensions || !strcmp(name, "Script") || !strcmp(name, "sc")) kind = Property::Script;
      else return false;
    } else if (known_property(Property::Category, name)) {
      kind = Property::Category;
    } else if (known_property(Property::Binary, name)) {
      kind = Property::Binary;
    } else if (sets && !negate && known_property(Property::Strings, name)) {
      *strings = true;
      if (!build) return true;
      value.sequences(name);
      if (fold()) fold_strings(value);
      return true;
    } else return false;

    if (!known_property(kind, key)) return false;
    if (!build) return true;

    bool direct = negate && !(sets && fold());
    CharSet set;
    if (kind == Property::Category) set.general_category(key, direct);
    else if (kind == Property::Binary) set.binary(key, direct);
    else set.script(key, extensions, direct);
    folded(set);
    value.set = negate && !direct ? complement(set) : std::move(set);
    return true;
  }

  void fold_strings(ClassValue &value) const {
    ClassValue result;
    result.set = value.set;
    result.set.canonicalize(true);
    for (Text &text : value.strings) {
      for (uint32_t &unit : text.units) unit = canonicalize(unit, true);
      result.add_string(text.units.data(), text.units.size());
    }
    value = std::move(result);
  }

  Node *set_node(CharSet &&set, bool invert) {
    if (!build) return node(NodeKind::Set);
    ClassSet made{};
    made.fold = fold();
    made.unicode = unicode;
    made.invert = invert;
    if (made.fold) set.canonicalize(unicode);
    made.length = set.size();
    made.beyond_ascii = invert || made.fold || (made.length && set.last() >= 128);

    const uint32_t *points = set.points();
    out.set_points += made.length - static_cast<uint32_t>(std::lower_bound(points, points + made.length, 256u) - points);
    uint32_t below = 0, above = made.length;
    while (below < above) {
      uint32_t middle = (below + above) / 2;
      if (points[middle] <= 0xD800) below = middle + 1;
      else above = middle;
    }
    out.units |= invert || (below & 1) || (below < made.length && points[below] <= 0xDFFF);

    Node *result = node(NodeKind::Set);
    result->nullable = false;
    result->value = set_index(made, set);
    return result;
  }

  uint32_t set_index(ClassSet &made, const CharSet &set) {
    const uint32_t *points = set.points();
    for (uint32_t i = 0; i < out.sets.size(); i++) {
      const ClassSet &known = out.sets[i];
      if (known.length != made.length || known.invert != made.invert || known.fold != made.fold) continue;
      if (known.points == points || !memcmp(known.points, points, sizeof(uint32_t) * made.length)) return i;
    }

    if (set.shared()) made.points = const_cast<uint32_t *>(points);
    else {
      made.points = out.arena.array<uint32_t>(made.length);
      if (made.length) memcpy(made.points, points, sizeof(uint32_t) * made.length);
    }
    out.sets.push(made);
    return out.sets.size() - 1;
  }

  Node *value_node(ClassValue &value, bool invert) {
    if (!build || value.strings.empty()) return set_node(std::move(value.set), invert);

    Vec<Node *> branches;
    Vec<uint32_t> order;
    for (uint32_t i = 0; i < value.strings.size(); i++) order.push(i);
    for (uint32_t i = 1; i < order.size(); i++) {
      uint32_t moving = order[i], j = i;
      while (j > 0 && value.strings[order[j - 1]].units.size() < value.strings[moving].units.size()) {
        order[j] = order[j - 1];
        j--;
      }
      order[j] = moving;
    }

    bool placed = value.set.empty();
    for (uint32_t i = 0; i < order.size(); i++) {
      Text &text = value.strings[order[i]];
      if (!placed && text.units.empty()) {
        branches.push(set_node(CharSet(value.set), false));
        placed = true;
      }
      Vec<Node *> chars;
      for (uint32_t unit : text.units) chars.push(character(unit));
      branches.push(list(NodeKind::Sequence, chars));
    }
    if (!placed) branches.push(set_node(std::move(value.set), false));
    if (branches.size() == 1) return branches[0];
    return list(NodeKind::Alternation, branches);
  }

  Node *escape() {
    advance();
    uint32_t c = cur();
    switch (c) {
      case End:
        return fail(Error::ESCAPE_AT_END);
      case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': {
        uint32_t saved = pos;
        uint32_t value = decimal();
        if (value <= group_count || value <= total_groups()) {
          PendingReference reference;
          reference.number = value;
          return reference_node(reference);
        }
        pos = saved;
        if (unicode) return fail(Error::INVALID_ESCAPE);
        if (c >= '8') {
          advance();
          return character(c);
        }
        return character(legacy_octal());
      }
      case 'd': case 'D': case 's': case 'S': case 'w': case 'W': {
        advance();
        if (fold() && (sets || (unicode && (c | 32) == 'w'))) return set_node(class_escape(c), false);
        Node *made = set_node(class_escape(c | 32), c < 'a');
        made->shorthand = static_cast<char>(c);
        return made;
      }
      case 'p': case 'P':
        if (!unicode) break;
        {
          advance();
          ClassValue value;
          bool strings;
          if (!property(c == 'P', value, &strings)) return fail(Error::INVALID_PROPERTY_NAME);
          return value_node(value, false);
        }
      case 'k':
        if (!unicode && !has_named()) break;
        {
          advance();
          if (!eat('<')) return fail(Error::INVALID_NAMED_REFERENCE);
          PendingReference reference;
          if (!group_name(&reference.text)) return node(NodeKind::Empty);
          return reference_node(reference);
        }
      default:
        break;
    }
    uint32_t cp;
    if (!character_escape(&cp, false)) return node(NodeKind::Empty);
    return character(cp);
  }

  Node *reference_node(PendingReference reference) {
    Node *made = node(NodeKind::Backref);
    made->value = references.size();
    references.push(reference);
    return made;
  }

  bool class_atom(Atom &atom) {
    uint32_t c = cur();
    if (c != '\\') {
      advance();
      atom.cp = c;
      return true;
    }
    advance();
    c = cur();
    switch (c) {
      case End:
        return reject(Error::ESCAPE_AT_END);
      case 'b':
        advance();
        atom.cp = '\b';
        return true;
      case '-':
        if (!unicode) break;
        advance();
        atom.cp = '-';
        return true;
      case 'd': case 'D': case 's': case 'S': case 'w': case 'W':
        advance();
        atom.is_set = true;
        atom.value.set = class_escape(c);
        return true;
      case 'p': case 'P': {
        if (!unicode) break;
        advance();
        atom.is_set = true;
        bool strings;
        if (!property(c == 'P', atom.value, &strings)) return reject(Error::INVALID_CLASS_PROPERTY_NAME);
        return true;
      }
      default:
        break;
    }
    return character_escape(&atom.cp, true);
  }

  void add_atom(CharSet &set, Atom &atom) const {
    if (!build) return;
    if (atom.is_set) set.unite(atom.value.set);
    else set.add(atom.cp, atom.cp);
  }

  Node *class_ranges() {
    advance();
    bool invert = eat('^');
    CharSet set;
    while (cur() != End && cur() != ']') {
      Atom first;
      if (!class_atom(first)) return node(NodeKind::Empty);
      if (cur() != '-') {
        add_atom(set, first);
        continue;
      }
      advance();
      if (cur() == End || cur() == ']') {
        add_atom(set, first);
        if (build) set.add('-', '-');
        break;
      }
      Atom second;
      if (!class_atom(second)) return node(NodeKind::Empty);
      if (first.is_set || second.is_set) {
        if (unicode) return fail(Error::INVALID_CHARACTER_CLASS);
        add_atom(set, first);
        add_atom(set, second);
        if (build) set.add('-', '-');
        continue;
      }
      if (first.cp > second.cp) return fail(Error::OUT_OF_ORDER_CHARACTER_CLASS);
      if (build) set.add(first.cp, second.cp);
    }
    if (cur() == End) return fail(Error::UNTERMINATED_CHARACTER_CLASS);
    advance();
    return set_node(std::move(set), invert);
  }

  bool set_character(uint32_t *out_cp) {
    uint32_t c = cur();
    if (c == '\\') {
      if (peek(1) == 'b') {
        advance(2);
        *out_cp = '\b';
        return true;
      }
      advance();
      return character_escape(out_cp, true);
    }
    if (in_set(c, "()[]{}/-\\|")) return reject(Error::INVALID_CHARACTER_IN_CLASS);
    if (in_set(c, "&!#$%*+,.:;<=>?@^`~") && peek(1) == c) return reject(Error::INVALID_CLASS_SET_OPERATION);
    advance();
    *out_cp = c;
    return true;
  }

  bool class_strings(ClassValue &value, bool *strings) {
    if (!eat('{')) return reject(Error::INVALID_ESCAPE);
    Vec<uint32_t> text;
    *strings = false;
    while (cur() != End && cur() != '}') {
      if (eat('|')) {
        if (text.size() != 1) *strings = true;
        if (build) value.add_string(text.data(), text.size());
        text.clear();
        continue;
      }
      uint32_t cp;
      if (!set_character(&cp)) return false;
      text.push(fold() ? canonicalize(cp, true) : cp);
    }
    if (text.size() != 1) *strings = true;
    if (build) value.add_string(text.data(), text.size());
    advance();
    return true;
  }

  bool set_operand(SetOperand &operand) {
    if (cur() == '\\') {
      uint32_t next = peek(1);
      if (next == 'q') {
        advance(2);
        operand.type = Operand::Strings;
        return class_strings(operand.value, &operand.strings);
      }
      if (in_set(next, "dDsSwW")) {
        advance(2);
        operand.type = Operand::Escape;
        operand.value.set = class_escape(next);
        return true;
      }
      if (next == 'p' || next == 'P') {
        advance(2);
        operand.type = Operand::Escape;
        if (!property(next == 'P', operand.value, &operand.strings)) return reject(Error::INVALID_CLASS_PROPERTY_NAME);
        return true;
      }
    }
    if (!set_character(&operand.cp)) return false;
    add_folded(operand.value, operand.cp, operand.cp);
    return true;
  }

  void add_folded(ClassValue &value, uint32_t first, uint32_t last) const {
    if (!build) return;
    CharSet range;
    range.add(first, last);
    if (fold()) range.canonicalize(true);
    value.set.unite(range);
  }

  bool nested_class(ClassValue &value, bool *may_strings, uint32_t depth) {
    enum { First, Union, Range, Intersection, Subtraction } next = First, mode = Union;
    if (depth > MaxDepth) return reject(Error::TOO_LARGE);
    advance();
    bool negated = eat('^');
    bool strings = false;
    Operand last = Operand::Char;
    uint32_t from = 0;
    *may_strings = false;

    if (eat(']')) {
      if (negated) value.set = complement(value.set);
      return true;
    }

    while (cur() != End) {
      SetOperand operand;
      if (cur() == '[') {
        operand.type = Operand::Nested;
        if (!nested_class(operand.value, &operand.strings, depth + 1)) return false;
      } else if (!set_operand(operand)) return false;

      switch (next) {
        case First:
          strings = operand.strings;
          if (cur() == '-' && peek(1) == '-') {
            if (negated && strings) return reject(Error::NEGATED_CLASS_WITH_STRINGS);
            mode = Subtraction;
          } else if (cur() == '&' && peek(1) == '&') {
            mode = Intersection;
          } else mode = Union;
          last = operand.type;
          from = operand.cp;
          if (build) value.unite(operand.value);
          break;
        case Union:
          strings |= operand.strings;
          last = operand.type;
          from = operand.cp;
          if (build) value.unite(operand.value);
          break;
        case Range:
          if (operand.type != Operand::Char) return reject(Error::INVALID_CHARACTER_CLASS);
          if (from > operand.cp) return reject(Error::OUT_OF_ORDER_CHARACTER_CLASS);
          last = Operand::Range;
          add_folded(value, from, operand.cp);
          break;
        case Intersection:
          if (!operand.strings) strings = false;
          if (build) value.intersect(operand.value);
          break;
        case Subtraction:
          if (build) value.subtract(operand.value);
          break;
      }

      if (cur() == End || cur() == ']') break;
      if (mode == Union) {
        if (cur() == '-') {
          if (peek(1) == '-') return reject(Error::INVALID_CLASS_SET_OPERATION);
          advance();
          if (cur() == End) break;
          if (last != Operand::Char) return reject(Error::INVALID_CHARACTER_CLASS);
          next = Range;
          continue;
        }
        if (cur() == '&' && peek(1) == '&') return reject(Error::INVALID_CLASS_SET_OPERATION);
        next = Union;
      } else if (mode == Intersection) {
        if (cur() != '&' || peek(1) != '&') return reject(Error::INVALID_CLASS_SET_OPERATION);
        advance(2);
        if (cur() == '&') return reject(Error::INVALID_CHARACTER_IN_CLASS);
        next = Intersection;
      } else {
        if (cur() != '-' || peek(1) != '-') return reject(Error::INVALID_CLASS_SET_OPERATION);
        advance(2);
        next = Subtraction;
      }
    }

    if (cur() == End) return reject(Error::UNTERMINATED_CHARACTER_CLASS);
    advance();
    if (negated && strings) return reject(Error::NEGATED_CLASS_WITH_STRINGS);
    *may_strings = strings;
    if (negated) value.set = complement(value.set);
    return true;
  }

  Node *class_sets(uint32_t depth) {
    ClassValue value;
    bool strings;
    if (!nested_class(value, &strings, depth)) return node(NodeKind::Empty);
    return value_node(value, false);
  }

  bool same(Span a, Span b) const {
    return a.length == b.length && !memcmp(&texts[a.start], &texts[b.start], sizeof(uint32_t) * a.length);
  }

  static size_t encode(char *out, uint32_t cp) {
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

  void finish_names() {
    for (const PendingName &name : names) {
      GroupName made;
      made.group = name.group;
      made.text = static_cast<char *>(allocate(nullptr, name.text.length * 4 + 1));
      size_t length = 0;
      for (uint32_t i = 0; i < name.text.length; i++) length += encode(made.text + length, texts[name.text.start + i]);
      made.length = static_cast<uint32_t>(length);
      out.names.push(made);
    }

    for (const PendingReference &reference : references) {
      Reference made;
      if (!reference.text.length) {
        made.groups = static_cast<uint32_t *>(allocate(nullptr, sizeof(uint32_t)));
        made.groups[0] = reference.number;
        made.count = 1;
      } else {
        uint32_t matches = 0;
        for (const PendingName &name : names) matches += same(name.text, reference.text);
        made.groups = static_cast<uint32_t *>(allocate(nullptr, sizeof(uint32_t) * (matches ? matches : 1)));
        for (const PendingName &name : names)
          if (same(name.text, reference.text)) made.groups[made.count++] = name.group;
      }
      out.references.push(made);
    }
  }
};

}

Error parse(Pattern &pattern, const char *source, size_t length, uint32_t flags, bool build) {
  pattern.flags = static_cast<uint8_t>(flags);
  Parser parser(pattern, flags, build);
  return parser.run(source, length);
}

}
