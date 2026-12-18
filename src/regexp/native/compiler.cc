#include <algorithm>

#include "../regexp.hh"

namespace ant::regexp {

namespace {

constexpr uint32_t NoRegister = 0xFFFF;

struct First {
  bool bytes[256] = {};
  uint64_t second = 0;
  bool wide = false;
  bool unknown = false;

  void add(uint32_t cp) {
    uint8_t encoded[4];
    encode(cp, encoded);
    bytes[encoded[0]] = true;
    if (cp < 0x80) return;
    second |= static_cast<uint64_t>(1) << (encoded[1] & 0x3F);
    wide = true;
  }

  void add_leads(uint32_t first, uint32_t last) {
    uint8_t low[4], high[4];
    encode(first, low);
    encode(last, high);
    for (uint32_t lead = low[0]; lead <= high[0]; lead++) bytes[lead] = true;
    second = ~static_cast<uint64_t>(0);
  }

  static uint16_t encode(uint32_t cp, uint8_t *out) {
    if (cp < 0x80) {
      out[0] = static_cast<uint8_t>(cp);
      return 1;
    }
    if (cp < 0x800) {
      out[0] = static_cast<uint8_t>(0xC0 | (cp >> 6));
      out[1] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
      return 2;
    }
    if (cp < 0x10000) {
      out[0] = static_cast<uint8_t>(0xE0 | (cp >> 12));
      out[1] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
      out[2] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
      return 3;
    }
    out[0] = static_cast<uint8_t>(0xF0 | (cp >> 18));
    out[1] = static_cast<uint8_t>(0x80 | ((cp >> 12) & 0x3F));
    out[2] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
    out[3] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
    return 4;
  }
};

struct Prefix {
  uint8_t length = 0;
  bool exact = true;
  char bytes[ANT_REGEXP_LITERAL_MAX];

  void append(const char *more, uint8_t count) {
    uint8_t room = static_cast<uint8_t>(sizeof(bytes) - length);
    if (count > room) {
      count = room;
      exact = false;
    }
    memcpy(bytes + length, more, count);
    length = static_cast<uint8_t>(length + count);
  }
};

class Compiler {
public:
  explicit Compiler(Native &program) : program(program), pattern(program.pattern) {
    unicode = (pattern.flags & (FlagUnicode | FlagUnicodeSets)) != 0;
  }

  bool run() {
    emit(Op::Save, 0, 0, 0);
    node(pattern.root, false);
    emit(Op::Save, 0, 0, 1);
    emit(Op::Match);
    if (registers > NoRegister) return false;

    program.registers = registers;
    program.unicode = unicode;
    program.anchored = anchored(pattern.root);

    First start;
    if (!first(pattern.root, start) && !start.unknown) {
      program.filtered = true;
      Prefix literal = prefix(pattern.root);
      if (literal.length > 1) {
        program.prefix_length = literal.length;
        memcpy(program.prefix, literal.bytes, literal.length);
        return true;
      }

      if (start.wide) program.second = start.second;
      for (int i = 0; i < 256; i++) {
        program.first[i] = start.bytes[i];
        if (start.bytes[i]) {
          program.first_byte = static_cast<uint8_t>(i);
          if (program.first_count < 2) program.first_count++;
        }
      }
    }
    return true;
  }

private:
  Native &program;
  Pattern &pattern;
  bool unicode = false;
  uint32_t registers = 0;

  uint32_t here() const { return program.code.size(); }

  uint32_t emit(Op op, uint8_t flags = 0, uint16_t x = 0, uint32_t a = 0, uint32_t b = 0) {
    program.code.push(Inst{ op, flags, x, a, b });
    return here() - 1;
  }

  static bool nullable(const Node *n) {
    switch (n->kind) {
      case NodeKind::Char:
      case NodeKind::Any:
      case NodeKind::Set:
        return false;
      case NodeKind::Group:
        return nullable(n->child);
      case NodeKind::Repeat:
        return n->min == 0 || nullable(n->child);
      case NodeKind::Sequence:
        for (uint32_t i = 0; i < n->count; i++)
          if (!nullable(n->children[i])) return false;
        return true;
      case NodeKind::Alternation:
        for (uint32_t i = 0; i < n->count; i++)
          if (nullable(n->children[i])) return true;
        return false;
      default:
        return true;
    }
  }

  static bool single(const Node *n) {
    return n->kind == NodeKind::Char || n->kind == NodeKind::Any || n->kind == NodeKind::Set;
  }

  static bool anchored(const Node *n) {
    switch (n->kind) {
      case NodeKind::LineStart:
        return !(n->flags & FlagMultiline);
      case NodeKind::Group:
        return anchored(n->child);
      case NodeKind::Sequence:
        return n->count && anchored(n->children[0]);
      case NodeKind::Alternation:
        for (uint32_t i = 0; i < n->count; i++)
          if (!anchored(n->children[i])) return false;
        return n->count != 0;
      default:
        return false;
    }
  }

  uint32_t variants(const Node *n, uint32_t *out) const {
    if (n->flags & FlagIgnoreCase) return case_variants(n->value, unicode, out);
    out[0] = n->value;
    return 1;
  }

  Prefix prefix(const Node *n) const {
    Prefix result;
    switch (n->kind) {
      case NodeKind::Empty:
      case NodeKind::LineStart:
      case NodeKind::LineEnd:
      case NodeKind::WordBoundary:
      case NodeKind::NotWordBoundary:
      case NodeKind::Look:
        break;
      case NodeKind::Char: {
        uint32_t forms[MaxCaseVariants];
        if (variants(n, forms) != 1) {
          result.exact = false;
          break;
        }
        uint8_t encoded[4];
        result.length = static_cast<uint8_t>(First::encode(forms[0], encoded));
        memcpy(result.bytes, encoded, result.length);
        break;
      }
      case NodeKind::Group:
        return prefix(n->child);
      case NodeKind::Repeat:
        if (n->min == 0) {
          result.exact = false;
          break;
        }
        result = prefix(n->child);
        if (n->min != 1 || n->max != 1) result.exact = false;
        break;
      case NodeKind::Sequence:
        for (uint32_t i = 0; i < n->count && result.exact; i++) {
          Prefix item = prefix(n->children[i]);
          result.append(item.bytes, item.length);
          result.exact &= item.exact;
        }
        break;
      case NodeKind::Alternation:
        for (uint32_t i = 0; i < n->count; i++) {
          Prefix item = prefix(n->children[i]);
          if (i == 0) result = item;
          uint8_t shared = 0;
          while (shared < result.length && shared < item.length && result.bytes[shared] == item.bytes[shared]) shared++;
          result.length = shared;
        }
        result.exact = false;
        break;
      default:
        result.exact = false;
        break;
    }
    return result;
  }

  bool first(const Node *n, First &out) const {
    switch (n->kind) {
      case NodeKind::Char: {
        uint32_t forms[MaxCaseVariants];
        uint32_t count = variants(n, forms);
        if (count > MaxCaseVariants) out.unknown = true;
        else for (uint32_t i = 0; i < count; i++) out.add(forms[i]);
        return false;
      }
      case NodeKind::Any:
      case NodeKind::Backref:
        out.unknown = true;
        return n->kind == NodeKind::Backref;
      case NodeKind::Set: {
        const ClassMatch &match = *pattern.sets[n->value].match;
        for (int c = 0; c < 128; c++) out.bytes[c] |= match.ascii[c];
        if (match.invert || match.length > TwoByteMapEdges) out.add_leads(0x80, MaxCodePoint);
        else for (uint32_t r = 0; r + 1 < match.length; r += 2)
          if (match.points[r + 1] > 0x80) out.add_leads(match.points[r] > 0x80 ? match.points[r] : 0x80, match.points[r + 1] - 1);
        return false;
      }
      case NodeKind::Group:
        return first(n->child, out);
      case NodeKind::Repeat:
        return first(n->child, out) || n->min == 0;
      case NodeKind::Sequence:
        for (uint32_t i = 0; i < n->count; i++)
          if (!first(n->children[i], out)) return false;
        return true;
      case NodeKind::Alternation: {
        bool nullable = false;
        for (uint32_t i = 0; i < n->count; i++) nullable |= first(n->children[i], out);
        return nullable;
      }
      default:
        return true;
    }
  }

  void character(const Node *n, bool back) {
    uint8_t direction = back ? InstBackward : 0;
    uint32_t forms[MaxCaseVariants];
    uint32_t count = variants(n, forms);

    if (count > 2) {
      emit(Op::CharFold, direction, 0, canonicalize(n->value, unicode));
      return;
    }
    if (count == 2) {
      emit(forms[1] < 0x80 ? Op::CharEither : Op::CharPair, direction, 0, forms[1], forms[0]);
      return;
    }

    uint8_t bytes[4];
    uint16_t length = First::encode(forms[0], bytes);
    uint32_t packed = 0;
    for (uint16_t i = 0; i < length; i++) packed |= static_cast<uint32_t>(bytes[i]) << (8 * i);
    emit(Op::Char, direction, length, packed);
  }

  void atom(const Node *n, bool back) {
    uint8_t direction = back ? InstBackward : 0;
    switch (n->kind) {
      case NodeKind::Char:
        character(n, back);
        break;
      case NodeKind::Any:
        emit(Op::Any, direction | ((n->flags & FlagDotAll) ? InstDotAll : 0));
        break;
      default:
        emit(Op::Set, direction, 0, n->value);
        break;
    }
  }

  void reset(const Node *n) {
    if (n->group_last > n->group_first) emit(Op::Reset, 0, 0, n->group_first * 2, n->group_last * 2);
  }

  void repeat(const Node *n, bool back) {
    const Node *body = n->child;
    uint32_t min = n->min, max = n->max;
    if (max == 0) return;

    if (single(body)) {
      if (min == 1 && max == 1) {
        atom(body, back);
        return;
      }
      emit(Op::Run, (back ? InstBackward : 0) | (n->greedy ? 0 : InstLazy), 0, min, max);
      atom(body, back);
      return;
    }

    bool empty = nullable(body);
    uint8_t lazy = n->greedy ? 0 : InstLazy;

    if (min == 0 && max == 1) {
      uint32_t split = emit(Op::Split, lazy);
      reset(n);
      uint32_t mark = empty ? registers++ : NoRegister;
      if (empty) emit(Op::Mark, 0, static_cast<uint16_t>(mark));
      node(body, back);
      if (empty) emit(Op::Progress, 0, static_cast<uint16_t>(mark));
      program.code[split].a = split + 1;
      program.code[split].b = here();
      return;
    }

    if (max == Infinite && min <= 1 && !(min == 1 && empty)) {
      if (min == 1) {
        uint32_t start = here();
        reset(n);
        node(body, back);
        emit(Op::Split, lazy, 0, start, here() + 1);
        return;
      }
      uint32_t split = emit(Op::Split, lazy);
      reset(n);
      uint32_t mark = empty ? registers++ : NoRegister;
      if (empty) emit(Op::Mark, 0, static_cast<uint16_t>(mark));
      node(body, back);
      if (empty) emit(Op::Progress, 0, static_cast<uint16_t>(mark));
      emit(Op::Jump, 0, 0, split);
      program.code[split].a = split + 1;
      program.code[split].b = here();
      return;
    }

    uint16_t counter = static_cast<uint16_t>(registers++);
    uint32_t mark = empty ? registers++ : NoRegister;
    emit(Op::RegisterSet, 0, counter, 0);
    uint32_t loop = here();
    uint32_t below = min ? emit(Op::BranchBelow, 0, counter, min) : 0;
    uint32_t reached = max != Infinite ? emit(Op::BranchReached, 0, counter, max) : 0;
    uint32_t split = emit(Op::Split, lazy);
    uint32_t start = here();
    reset(n);
    if (empty) emit(Op::Mark, 0, static_cast<uint16_t>(mark));
    node(body, back);
    if (empty) emit(Op::Progress, InstCounted, static_cast<uint16_t>(mark), counter, min);
    emit(Op::RegisterAdd, 0, counter);
    emit(Op::Jump, 0, 0, loop);
    uint32_t exit = here();
    if (min) program.code[below].b = start;
    if (max != Infinite) program.code[reached].b = exit;
    program.code[split].a = start;
    program.code[split].b = exit;
  }

  void node(const Node *n, bool back) {
    uint8_t direction = back ? InstBackward : 0;
    switch (n->kind) {
      case NodeKind::Empty:
        break;
      case NodeKind::Char:
      case NodeKind::Any:
      case NodeKind::Set:
        atom(n, back);
        break;
      case NodeKind::LineStart:
        emit(Op::LineStart, (n->flags & FlagMultiline) ? InstMultiline : 0);
        break;
      case NodeKind::LineEnd:
        emit(Op::LineEnd, (n->flags & FlagMultiline) ? InstMultiline : 0);
        break;
      case NodeKind::WordBoundary:
      case NodeKind::NotWordBoundary:
        emit(
          n->kind == NodeKind::WordBoundary ? Op::WordBoundary : Op::NotWordBoundary,
          (unicode && (n->flags & FlagIgnoreCase)) ? InstFold : 0
        );
        break;
      case NodeKind::Backref:
        emit(Op::Backref, direction | ((n->flags & FlagIgnoreCase) ? InstFold : 0), 0, n->value);
        break;
      case NodeKind::Group:
        if (!n->value) {
          node(n->child, back);
          break;
        }
        emit(Op::Save, 0, 0, n->value * 2 + (back ? 1 : 0));
        node(n->child, back);
        emit(Op::Save, 0, 0, n->value * 2 + (back ? 0 : 1));
        break;
      case NodeKind::Look: {
        uint32_t begin = emit(Op::LookBegin, n->negate ? InstNegate : 0);
        node(n->child, n->behind);
        emit(Op::LookEnd, n->negate ? InstNegate : 0);
        program.code[begin].a = here();
        break;
      }
      case NodeKind::Repeat:
        repeat(n, back);
        break;
      case NodeKind::Sequence:
        for (uint32_t i = 0; i < n->count; i++) node(n->children[back ? n->count - 1 - i : i], back);
        break;
      case NodeKind::Alternation: {
        Vec<uint32_t> exits;
        for (uint32_t i = 0; i < n->count; i++) {
          bool last = i + 1 == n->count;
          uint32_t split = last ? 0 : emit(Op::Split);
          node(n->children[i], back);
          if (!last) {
            exits.push(emit(Op::Jump));
            program.code[split].a = split + 1;
            program.code[split].b = here();
          }
        }
        for (uint32_t jump : exits) program.code[jump].a = here();
        break;
      }
    }
  }
};

}

bool Native::compile() {
  for (uint32_t i = 0; i < pattern.sets.size(); i++) {
    ClassSet &set = pattern.sets[i];
    const uint32_t *points = set.points;
    uint32_t length = set.length;

    if (set.fold) {
      CharSet closed = CharSet::from(points, length);
      closed.add_case_sources(set.unicode);
      length = closed.size();
      uint32_t *copy = pattern.arena.array<uint32_t>(length);
      memcpy(copy, closed.points(), sizeof(uint32_t) * length);
      points = copy;
    }

    uint32_t below = static_cast<uint32_t>(std::lower_bound(points, points + length, TwoByteFirst) - points);
    uint32_t within = static_cast<uint32_t>(std::lower_bound(points + below, points + length, TwoByteEnd) - points);

    bool mapped = within - below <= TwoByteMapEdges;
    uint32_t low = (below & 1) ? TwoByteFirst : below < within ? points[below] & ~7u : TwoByteEnd;
    uint32_t high = (within & 1) ? TwoByteEnd : within > below ? points[within - 1] : TwoByteFirst;
    uint32_t bits = mapped && high > low ? (high - low + 7) & ~7u : 0;

    ClassMatch *match = static_cast<ClassMatch *>(pattern.arena.take(sizeof(ClassMatch) + bits / 8));
    match->points = points;
    match->length = length;
    match->two_first = low;
    match->two_count = bits;
    match->invert = set.invert;
    match->two_mapped = mapped;
    memset(match->ascii, set.invert, sizeof(match->ascii));
    memset(match->two, set.invert ? 0xFF : 0, bits / 8);

    for (uint32_t r = 0; r + 1 < length && points[r] < TwoByteFirst; r += 2)
      for (uint32_t cp = points[r]; cp < points[r + 1] && cp < TwoByteFirst; cp++) match->ascii[cp] = !set.invert;

    for (uint32_t r = below & ~1u; bits && r + 1 < length && points[r] < low + bits; r += 2) {
      uint32_t from = points[r] > low ? points[r] : low, to = points[r + 1] < low + bits ? points[r + 1] : low + bits;
      for (uint32_t cp = from; cp < to; cp++) match->two[(cp - low) >> 3] ^= static_cast<uint8_t>(1u << ((cp - low) & 7));
    }
    set.match = match;
  }
  Compiler compiler(*this);
  return compiler.run();
}

}
