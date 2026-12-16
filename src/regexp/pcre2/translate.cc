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

void translate(const Pattern &pattern, bool plain_lines, Translation &out) {
  Translator translator(pattern, plain_lines, out);
  translator.run();
}

}
