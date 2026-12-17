#include "../regexp.hh"

namespace ant::regexp {

namespace {

constexpr const char *NotTerminator = "[^\\n\\r\\x{2028}\\x{2029}]";
constexpr const char *FoldedWord = "[\\w\\x{17f}\\x{212a}]";

class Translator {
public:
  Translator(const Pattern &pattern, bool plain_lines, Translation &out)
    : pattern(pattern), plain_lines(plain_lines), out(out) {
    unicode = (pattern.flags & (FlagUnicode | FlagUnicodeSets)) != 0;
    escapes = ascii_fold_escapes(unicode);
  }

  void run() {
    Folding folding;
    if (pattern.folds) survey(pattern.root, folding);
    global = folding.folded && !folding.exact && !folding.mixed;
    out.caseless = global;
    disjunction(pattern.root);
  }

private:
  const Pattern &pattern;
  struct Folding {
    bool folded = false;
    bool exact = false;
    bool mixed = false;
  };

  bool plain_lines;
  bool unicode;
  bool global = false;
  const bool *escapes = nullptr;
  Translation &out;

  bool simple_set(const Node *n) const {
    const ClassSet &source = pattern.sets[n->value];
    if (!source.fold || !source.length || source.points[source.length - 1] > 128) return false;
    for (uint32_t i = 0; i + 1 < source.length; i += 2)
      for (uint32_t cp = source.points[i]; cp < source.points[i + 1]; cp++)
        if (escapes[cp]) return false;
    return true;
  }

  void survey(const Node *n, Folding &folding) const {
    bool fold = (n->flags & FlagIgnoreCase) != 0;
    switch (n->kind) {
      case NodeKind::Char:
        if (!fold) folding.mixed |= n->value >= 128 || ((n->value | 32) >= 'a' && (n->value | 32) <= 'z');
        else if (simple_fold(n)) folding.folded = true;
        else folding.exact = true;
        break;
      case NodeKind::Set:
        if (n->shorthand) break;
        if (!fold) folding.mixed = true;
        else if (simple_set(n)) folding.folded = true;
        else folding.exact = true;
        break;
      case NodeKind::Backref:
        if (fold) folding.exact = true;
        else folding.mixed = true;
        break;
      case NodeKind::WordBoundary:
      case NodeKind::NotWordBoundary:
        if (fold && unicode) folding.exact = true;
        break;
      case NodeKind::Group:
      case NodeKind::Look:
      case NodeKind::Repeat:
        survey(n->child, folding);
        break;
      case NodeKind::Sequence:
      case NodeKind::Alternation:
        for (uint32_t i = 0; i < n->count; i++) survey(n->children[i], folding);
        break;
      default:
        break;
    }
  }

  void put(char c) { out.text.push(c); }

  void put(const char *text) {
    for (; *text; text++) put(*text);
  }

  void number(uint32_t value) {
    char digits[12];
    int at = sizeof(digits);
    do digits[--at] = static_cast<char>('0' + value % 10); while ((value /= 10) != 0);
    while (at < static_cast<int>(sizeof(digits))) put(digits[at++]);
  }

  void code_point(uint32_t cp) {
    if (cp >= 0x80 && (cp < 0xD800 || cp > 0xDFFF)) {
      if (cp >= 0x10000) put(static_cast<char>(0xF0 | (cp >> 18)));
      if (cp >= 0x800) put(static_cast<char>((cp >= 0x10000 ? 0x80 : 0xE0) | ((cp >> 12) & (cp >= 0x10000 ? 0x3F : 0x0F))));
      put(static_cast<char>((cp >= 0x800 ? 0x80 : 0xC0) | ((cp >> 6) & (cp >= 0x800 ? 0x3F : 0x1F))));
      put(static_cast<char>(0x80 | (cp & 0x3F)));
      return;
    }
    if (cp > 0x20 && cp < 0x7F) {
      if (!is_word(cp)) put('\\');
      put(static_cast<char>(cp));
      return;
    }
    static constexpr char hex[] = "0123456789abcdef";
    put("\\x{");
    for (int shift = cp > 0xFFF ? 12 : cp > 0xFF ? 8 : 4; shift >= 0; shift -= 4) put(hex[(cp >> shift) & 0xF]);
    put('}');
  }

  void ranges(const uint32_t *points, uint32_t count, bool invert) {
    if (!count) {
      put(invert ? "(?s:.)" : "(?!)");
      return;
    }
    put(invert ? "[^" : "[");
    for (uint32_t i = 0; i + 1 < count; i += 2) {
      uint32_t first = points[i], last = points[i + 1] - 1;
      code_point(first);
      if (last == first) continue;
      put('-');
      code_point(last);
    }
    put(']');
  }

  void ranges(const CharSet &set, bool invert) { ranges(set.points(), set.size(), invert); }

  void literal(uint32_t cp) {
    if (is_word(cp)) put(static_cast<char>(cp));
    else code_point(cp);
  }

  static bool is_word(uint32_t cp) {
    return cp == '_' || (cp >= '0' && cp <= '9') || ((cp | 32) >= 'a' && (cp | 32) <= 'z');
  }

  bool simple_fold(const Node *n) const {
    return n->kind == NodeKind::Char && (n->flags & FlagIgnoreCase) && n->value < 128 && !escapes[n->value];
  }

  void character(const Node *n) {
    if (!(n->flags & FlagIgnoreCase)) {
      literal(n->value);
      return;
    }
    if (simple_fold(n)) {
      bool cased = !global && (n->value | 32) >= 'a' && (n->value | 32) <= 'z';
      if (cased) put("(?ir:");
      literal(n->value);
      if (cased) put(')');
      return;
    }
    CharSet set;
    set.add(n->value, n->value);
    set.close_over_case(unicode);
    if (set.size() == 2 && set.points()[1] - set.points()[0] == 1) code_point(n->value);
    else ranges(set, false);
  }

  void set(const Node *n) {
    if (n->shorthand && (n->shorthand | 32) != 's') {
      put('\\');
      put(n->shorthand);
      return;
    }
    const ClassSet &source = pattern.sets[n->value];
    if (!source.fold) {
      ranges(source.points, source.length, source.invert);
      return;
    }
    if (simple_set(n)) {
      if (!global) put("(?ir:");
      ranges(source.points, source.length, source.invert);
      if (!global) put(')');
      return;
    }
    CharSet members;
    for (uint32_t i = 0; i + 1 < source.length; i += 2) members.add(source.points[i], source.points[i + 1] - 1);
    members.close_over_case(unicode);
    ranges(members, source.invert);
  }

  static bool atomic(const Node *n) {
    switch (n->kind) {
      case NodeKind::Char:
      case NodeKind::Any:
      case NodeKind::Set:
      case NodeKind::Backref:
        return true;
      case NodeKind::Group:
        return n->value != 0;
      default:
        return false;
    }
  }

  void boundary(bool positive) {
    const char *word = FoldedWord;
    put("(?:(?<=");
    put(word);
    put(positive ? ")(?!" : ")(?=");
    put(word);
    put(")|(?<!");
    put(word);
    put(positive ? ")(?=" : ")(?!");
    put(word);
    put("))");
  }

  void disjunction(const Node *n) {
    if (n->kind != NodeKind::Alternation) {
      sequence(n);
      return;
    }
    for (uint32_t i = 0; i < n->count; i++) {
      if (i) put('|');
      sequence(n->children[i]);
    }
  }

  void sequence(const Node *n) {
    if (n->kind != NodeKind::Sequence) {
      term(n);
      return;
    }
    for (uint32_t i = 0; i < n->count;) {
      uint32_t end = i;
      while (pattern.folds && !global && end < n->count && simple_fold(n->children[end])) end++;
      if (end - i < 2) {
        term(n->children[i++]);
        continue;
      }
      put("(?ir:");
      for (; i < end; i++) literal(n->children[i]->value);
      put(')');
    }
  }

  void grouped(const Node *n) {
    put("(?:");
    disjunction(n);
    put(')');
  }

  void term(const Node *n) {
    switch (n->kind) {
      case NodeKind::Empty:
        break;
      case NodeKind::Char:
        character(n);
        break;
      case NodeKind::Any:
        put((n->flags & FlagDotAll) ? "(?s:.)" : NotTerminator);
        break;
      case NodeKind::Set:
        set(n);
        break;
      case NodeKind::LineStart:
        if (!(n->flags & FlagMultiline)) put('^');
        else {
          out.line_anchors = true;
          if (plain_lines) put("(?m:^)");
          else {
            put("(?<!");
            put(NotTerminator);
            put(')');
          }
        }
        break;
      case NodeKind::LineEnd:
        if (!(n->flags & FlagMultiline)) put('$');
        else {
          out.line_anchors = true;
          if (plain_lines) put("(?m:$)");
          else {
            put("(?!");
            put(NotTerminator);
            put(')');
          }
        }
        break;
      case NodeKind::WordBoundary:
      case NodeKind::NotWordBoundary: {
        bool positive = n->kind == NodeKind::WordBoundary;
        if (unicode && (n->flags & FlagIgnoreCase)) boundary(positive);
        else put(positive ? "\\b" : "\\B");
        break;
      }
      case NodeKind::Backref: {
        uint32_t group = pattern.references[n->value].groups[0];
        if (n->flags & FlagIgnoreCase) {
          out.callouts = true;
          put("(?C");
          number(group);
          put(unicode ? ")(?i:\\g{" : ")(?ir:\\g{");
          number(group);
          put("})");
        } else {
          put("\\g{");
          number(group);
          put('}');
        }
        break;
      }
      case NodeKind::Group:
        if (n->value) {
          put('(');
          disjunction(n->child);
          put(')');
        } else grouped(n->child);
        break;
      case NodeKind::Look:
        put(n->behind ? (n->negate ? "(?<!" : "(?<=") : (n->negate ? "(?!" : "(?="));
        disjunction(n->child);
        put(')');
        break;
      case NodeKind::Repeat:
        if (atomic(n->child)) term(n->child);
        else grouped(n->child);
        if (n->min == 0 && n->max == Infinite) put('*');
        else if (n->min == 1 && n->max == Infinite) put('+');
        else if (n->min == 0 && n->max == 1) put('?');
        else {
          put('{');
          number(n->min);
          if (n->max != n->min) {
            put(',');
            if (n->max != Infinite) number(n->max);
          }
          put('}');
        }
        if (!n->greedy) put('?');
        break;
      case NodeKind::Sequence:
      case NodeKind::Alternation:
        grouped(n);
        break;
    }
  }
};

}

namespace {

constexpr uint8_t Plain = 1, Escapable = 2, InClass = 4, Alnum = 8;

constexpr auto Bytes = [] {
  struct Table {
    uint8_t kind[128] = {};
  } table;
  for (int c = '0'; c <= '9'; c++) table.kind[c] = Plain | InClass | Alnum;
  for (int c = 'a'; c <= 'z'; c++) table.kind[c] = table.kind[c - 32] = Plain | InClass | Alnum;
  for (char c : {'_', ' ', ',', ';', '=', '!', '@', '%', '&', '~', '\'', '"', '<', '>', ':', '/', '#'}) table.kind[static_cast<int>(c)] = Plain | InClass;
  table.kind['-'] = Plain;
  for (char c : {'?', '+', '*', '.', '$', '(', ')', '{', '}', '|'}) table.kind[static_cast<int>(c)] |= InClass;
  for (char c : {'^', '$', '\\', '.', '*', '+', '?', '(', ')', '[', ']', '{', '}', '|', '/', '-'}) table.kind[static_cast<int>(c)] |= Escapable;
  return table;
}();

bool escape_passes(const char *at, const char *end) {
  if (at + 1 >= end) return false;
  uint8_t c = static_cast<uint8_t>(at[1]);
  return c < 128 && ((Bytes.kind[c] & Escapable) || c == 'd' || c == 'D' || c == 'w' || c == 'W');
}

const char *class_passes(const char *at, const char *end) {
  if (at < end && *at == '^') at++;
  const char *first = at;
  while (at < end && *at != ']') {
    uint8_t c = static_cast<uint8_t>(*at);
    if (c >= 128) return nullptr;
    if (c == '\\') {
      if (!escape_passes(at, end)) return nullptr;
      at += 2;
      continue;
    }
    if (!(Bytes.kind[c] & InClass)) return nullptr;
    at++;
    if (at + 1 < end && *at == '-') {
      uint8_t last = static_cast<uint8_t>(at[1]);
      if (!(Bytes.kind[c] & Alnum) || last >= 128 || !(Bytes.kind[last] & Alnum)) return nullptr;
      at += 2;
    }
  }
  return at < end && at > first ? at + 1 : nullptr;
}

const char *bounds_pass(const char *at, const char *end) {
  const char *digits = at;
  while (at < end && *at >= '0' && *at <= '9') at++;
  if (at == digits) return nullptr;
  if (at < end && *at == ',') {
    at++;
    while (at < end && *at >= '0' && *at <= '9') at++;
  }
  return at < end && *at == '}' ? at + 1 : nullptr;
}

}

bool passes_through(const char *source, size_t length, uint32_t flags, Translation &out) {
  if (flags & (FlagMultiline | FlagDotAll | FlagUnicode | FlagUnicodeSets)) return false;
  const char *copied = source;
  for (const char *at = source, *end = source + length; at < end;) {
    uint8_t c = static_cast<uint8_t>(*at);
    if (c >= 128) return false;
    if (Bytes.kind[c] & Plain) {
      at++;
      continue;
    }
    switch (c) {
      case '\\':
        if (!escape_passes(at, end)) return false;
        at += 2;
        break;
      case '[':
        if (!(at = class_passes(at + 1, end))) return false;
        break;
      case '{':
        if (!(at = bounds_pass(at + 1, end))) return false;
        break;
      case '(':
        at++;
        if (at < end && *at == '?') {
          if (at + 1 >= end || at[1] != ':') return false;
          at += 2;
        }
        break;
      case ')': case '|': case '*': case '+': case '?': case '^': case '$':
        at++;
        break;
      case '.':
        for (; copied < at; copied++) out.text.push(*copied);
        for (const char *dot = NotTerminator; *dot; dot++) out.text.push(*dot);
        copied = ++at;
        break;
      default:
        return false;
    }
  }
  if (copied != source)
    for (const char *end = source + length; copied < end; copied++) out.text.push(*copied);
  return true;
}

void translate(const Pattern &pattern, bool plain_lines, Translation &out) {
  Translator translator(pattern, plain_lines, out);
  translator.run();
}

}
