#include "../regexp.hh"

namespace ant::regexp {

namespace {

constexpr uint32_t NoRegister = 0xFFFF;

struct First {
  bool bytes[256] = {};
  bool nullable = true;
  bool unknown = false;

  void merge(const First &other) {
    for (int i = 0; i < 256; i++) bytes[i] |= other.bytes[i];
    unknown |= other.unknown;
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

    First start = first(pattern.root);
    if (!start.nullable && !start.unknown) {
      program.filtered = true;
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

  static uint8_t lead_byte(uint32_t cp) {
    if (cp < 0x80) return static_cast<uint8_t>(cp);
    if (cp < 0x800) return static_cast<uint8_t>(0xC0 | (cp >> 6));
    if (cp < 0x10000) return static_cast<uint8_t>(0xE0 | (cp >> 12));
    return static_cast<uint8_t>(0xF0 | (cp >> 18));
  }

  First first(const Node *n) const {
    First result;
    switch (n->kind) {
      case NodeKind::Char: {
        result.nullable = false;
        uint32_t cp = n->value;
        if (!(n->flags & FlagIgnoreCase)) {
          result.bytes[lead_byte(cp)] = true;
        } else if (cp < 128) {
          result.bytes[cp] = true;
          if ((cp | 32) >= 'a' && (cp | 32) <= 'z') {
            result.bytes[cp ^ 32] = true;
            if (unicode && (cp | 32) == 'k') result.bytes[0xE2] = true;
            if (unicode && (cp | 32) == 's') result.bytes[0xC5] = true;
          }
        } else result.unknown = true;
        break;
      }
      case NodeKind::Any:
        result.nullable = false;
        result.unknown = true;
        break;
      case NodeKind::Set: {
        result.nullable = false;
        const ClassSet &set = pattern.sets[n->value];
        for (int c = 0; c < 128; c++) result.bytes[c] = set.ascii[c];
        if (set.beyond_ascii)
          for (int c = 0xC2; c <= 0xF4; c++) result.bytes[c] = true;
        break;
      }
      case NodeKind::Backref:
        result.unknown = true;
        break;
      case NodeKind::Group:
        return first(n->child);
      case NodeKind::Repeat:
        result = first(n->child);
        if (n->min == 0) result.nullable = true;
        break;
      case NodeKind::Sequence:
        for (uint32_t i = 0; i < n->count && result.nullable; i++) {
          First item = first(n->children[i]);
          result.merge(item);
          result.nullable = item.nullable;
        }
        break;
      case NodeKind::Alternation:
        result.nullable = false;
        for (uint32_t i = 0; i < n->count; i++) {
          First item = first(n->children[i]);
          result.merge(item);
          result.nullable |= item.nullable;
        }
        break;
      default:
        break;
    }
    return result;
  }

  void character(const Node *n, bool back) {
    uint32_t cp = n->value;
    uint8_t direction = back ? InstBackward : 0;
    if (n->flags & FlagIgnoreCase) {
      bool letter = cp < 128 && (cp | 32) >= 'a' && (cp | 32) <= 'z';
      bool shared = unicode && ((cp | 32) == 'k' || (cp | 32) == 's');
      if (letter && !shared) {
        emit(Op::CharEither, direction, 0, cp | 32, cp & ~32u);
        return;
      }
      if (cp >= 128 || shared) {
        emit(Op::CharFold, direction, 0, canonicalize(cp, unicode));
        return;
      }
    }

    uint8_t bytes[4];
    uint16_t length;
    if (cp < 0x80) {
      bytes[0] = static_cast<uint8_t>(cp);
      length = 1;
    } else if (cp < 0x800) {
      bytes[0] = static_cast<uint8_t>(0xC0 | (cp >> 6));
      bytes[1] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
      length = 2;
    } else if (cp < 0x10000) {
      bytes[0] = static_cast<uint8_t>(0xE0 | (cp >> 12));
      bytes[1] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
      bytes[2] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
      length = 3;
    } else {
      bytes[0] = static_cast<uint8_t>(0xF0 | (cp >> 18));
      bytes[1] = static_cast<uint8_t>(0x80 | ((cp >> 12) & 0x3F));
      bytes[2] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
      bytes[3] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
      length = 4;
    }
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
    set.ascii = pattern.arena.array<bool>(128);
    if (set.fold) {
      for (uint32_t c = 0; c < 128; c++) set.ascii[c] = set.test(c);
      continue;
    }
    memset(set.ascii, set.invert, 128);
    for (uint32_t r = 0; r + 1 < set.length && set.points[r] < 128; r += 2)
      for (uint32_t c = set.points[r]; c < set.points[r + 1] && c < 128; c++) set.ascii[c] = !set.invert;
  }
  Compiler compiler(*this);
  return compiler.run();
}

}
