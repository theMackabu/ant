#include "../regexp.hh"

namespace ant::regexp {

namespace {

enum : uint32_t {
  EntryChoice,
  EntrySlot,
  EntryRegister,
  EntryGreedy,
  EntryGreedyBack,
  EntryLazy,
  EntryLook,
};

constexpr size_t StackLimit = static_cast<size_t>(256) * 1024 * 1024 / sizeof(Entry);
constexpr size_t StackKeep = static_cast<size_t>(1024) * 1024 / sizeof(Entry);
constexpr size_t NoLook = ~static_cast<size_t>(0);

inline bool line_terminator(uint32_t cp) {
  return cp == '\n' || cp == '\r' || cp == 0x2028 || cp == 0x2029;
}

class Matcher {
public:
  Matcher(Native &program, Stack &stack, const uint8_t *subject, size_t length)
    : program(program), stack(stack), code(program.code.data()), sets(program.pattern.sets.data()),
      begin(subject), end(subject + length), unicode(program.unicode) {}

  int run(size_t start, bool sticky, size_t *captures) {
    uint32_t count = program.pattern.groups * 2;
    if (!program.slots) program.slots = count <= 8 ? program.local_slots : static_cast<size_t *>(allocate(nullptr, sizeof(size_t) * count));
    if (!program.values && program.registers)
      program.values = static_cast<size_t *>(allocate(nullptr, sizeof(size_t) * program.registers));
    slots = program.slots;
    values = program.values;

    const uint8_t *at = begin + start;
    for (;;) {
      if (!sticky && program.filtered) {
        at = scan(at);
        if (!at) return 0;
      }
      for (uint32_t i = 0; i < count; i++) slots[i] = ANT_REGEXP_UNSET;
      int status = attempt(at);
      if (status == 1) {
        memcpy(captures, slots, sizeof(size_t) * count);
        return status;
      }
      if (status < 0) return status;
      if (sticky || program.anchored || at >= end) return 0;
      at += width(at);
    }
  }

private:
  Native &program;
  Stack &stack;
  const Inst *code;
  const ClassSet *sets;
  const uint8_t *begin;
  const uint8_t *end;
  bool unicode;
  size_t *slots = nullptr;
  size_t *values = nullptr;
  size_t depth = 0;
  size_t look = NoLook;

  const uint8_t *scan(const uint8_t *at) const {
    if (at >= end) return nullptr;
    size_t room = static_cast<size_t>(end - at);
    if (program.prefix_length) return reinterpret_cast<const uint8_t *>(
      Ant_RegExp_Find(reinterpret_cast<const char *>(at), room, program.prefix, program.prefix_length)
    );

    uint64_t second = program.second;
    bool open = second == ~static_cast<uint64_t>(0);
    if (program.first_count == 1 && open) return static_cast<const uint8_t *>(memchr(at, program.first_byte, room));

    const bool *first = program.first;
    if (open) {
      while (at < end && !first[*at]) at++;
      return at < end ? at : nullptr;
    }

    for (; at < end; at++) {
      uint8_t lead = *at;
      if (!first[lead]) continue;
      if (lead < 0x80 || end - at < 2) return at;
      uint8_t next = at[1];
      if ((next & 0xC0) != 0x80 || ((second >> (next & 0x3F)) & 1)) return at;
    }
    return nullptr;
  }

  size_t width(const uint8_t *at) const {
    uint8_t lead = *at;
    size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    size_t room = static_cast<size_t>(end - at);
    return size < room ? size : room;
  }

  const uint8_t *decode(const uint8_t *at, uint32_t *cp) const {
    uint8_t lead = *at;
    if (lead < 0x80) {
      *cp = lead;
      return at + 1;
    }
    size_t size = width(at);
    uint32_t value = size == 2 ? lead & 0x1F : size == 3 ? lead & 0x0F : lead & 0x07;
    for (size_t i = 1; i < size; i++) value = (value << 6) | (at[i] & 0x3F);
    *cp = size == 1 ? lead : value;
    return at + size;
  }

  const uint8_t *before(const uint8_t *at) const {
    const uint8_t *previous = at - 1;
    while (previous > begin && (*previous & 0xC0) == 0x80 && at - previous < 4) previous--;
    return previous;
  }

  uint32_t fold(uint32_t cp) const { return canonicalize(cp, unicode); }

  bool word(uint32_t cp, bool folding) const {
    if (cp < 128) return (cp | 32) - 'a' < 26 || cp - '0' < 10 || cp == '_';
    return folding && (cp == 0x17F || cp == 0x212A);
  }

  bool accepts(const Inst &inst, uint32_t cp) const {
    switch (inst.op) {
      case Op::CharPair:
        return cp == inst.a || cp == inst.b;
      case Op::CharFold:
        return fold(cp) == inst.a;
      case Op::Any:
        return (inst.flags & InstDotAll) || !line_terminator(cp);
      default:
        return sets[inst.a].match->test(cp);
    }
  }

  [[gnu::always_inline]] const uint8_t *forward(const Inst &inst, const uint8_t *at) const {
    switch (inst.op) {
      case Op::Char: {
        if (static_cast<size_t>(end - at) < inst.x) return nullptr;
        uint32_t packed = inst.a;
        for (uint16_t i = 0; i < inst.x; i++, packed >>= 8)
          if (at[i] != (packed & 0xFF)) return nullptr;
        return at + inst.x;
      }
      case Op::CharEither:
        return at < end && (*at == inst.a || *at == inst.b) ? at + 1 : nullptr;
      case Op::Set:
        if (at >= end) return nullptr;
        if (*at < 0x80) return sets[inst.a].match->ascii[*at] ? at + 1 : nullptr;
        [[fallthrough]];
      default: {
        if (at >= end) return nullptr;
        uint32_t cp;
        const uint8_t *next = decode(at, &cp);
        return accepts(inst, cp) ? next : nullptr;
      }
    }
  }

  [[gnu::always_inline]] const uint8_t *backward(const Inst &inst, const uint8_t *at) const {
    switch (inst.op) {
      case Op::Char: {
        if (static_cast<size_t>(at - begin) < inst.x) return nullptr;
        const uint8_t *from = at - inst.x;
        uint32_t packed = inst.a;
        for (uint16_t i = 0; i < inst.x; i++, packed >>= 8)
          if (from[i] != (packed & 0xFF)) return nullptr;
        return from;
      }
      case Op::CharEither:
        return at > begin && (at[-1] == inst.a || at[-1] == inst.b) ? at - 1 : nullptr;
      default: {
        if (at <= begin) return nullptr;
        const uint8_t *previous = before(at);
        uint32_t cp;
        decode(previous, &cp);
        return accepts(inst, cp) ? previous : nullptr;
      }
    }
  }

  bool push(uint32_t kind, uint32_t pc, size_t a, size_t b) {
    if (depth == stack.capacity) {
      if (stack.capacity >= StackLimit) return false;
      size_t grown = stack.capacity < 256 ? 256 : stack.capacity * 2;
      if (grown > StackLimit) grown = StackLimit;
      Entry *moved = static_cast<Entry *>(realloc(stack.entries, sizeof(Entry) * grown));
      if (!moved) return false;
      stack.entries = moved;
      stack.capacity = grown;
    }
    stack.entries[depth++] = Entry{ kind, pc, a, b };
    return true;
  }

  bool reference(const Inst &inst, const uint8_t **cursor) const {
    const Reference &list = program.pattern.references[inst.a];
    size_t from = ANT_REGEXP_UNSET, to = ANT_REGEXP_UNSET;
    for (uint32_t i = 0; i < list.count; i++) {
      uint32_t group = list.groups[i];
      if (group >= program.pattern.groups) continue;
      if (slots[group * 2] == ANT_REGEXP_UNSET || slots[group * 2 + 1] == ANT_REGEXP_UNSET) continue;
      from = slots[group * 2];
      to = slots[group * 2 + 1];
      break;
    }
    if (from == ANT_REGEXP_UNSET || to <= from) return true;

    const uint8_t *at = *cursor;
    size_t length = to - from;
    bool back = inst.flags & InstBackward;
    if (!(inst.flags & InstFold)) {
      if (back) {
        if (static_cast<size_t>(at - begin) < length || memcmp(at - length, begin + from, length)) return false;
        *cursor = at - length;
      } else {
        if (static_cast<size_t>(end - at) < length || memcmp(at, begin + from, length)) return false;
        *cursor = at + length;
      }
      return true;
    }

    if (back) {
      const uint8_t *source = begin + to;
      while (source > begin + from) {
        if (at <= begin) return false;
        const uint8_t *left = before(source), *right = before(at);
        uint32_t a, b;
        decode(left, &a);
        decode(right, &b);
        if (fold(a) != fold(b)) return false;
        source = left;
        at = right;
      }
    } else {
      const uint8_t *source = begin + from;
      while (source < begin + to) {
        if (at >= end) return false;
        uint32_t a, b;
        source = decode(source, &a);
        at = decode(at, &b);
        if (fold(a) != fold(b)) return false;
      }
    }
    *cursor = at;
    return true;
  }

  int attempt(const uint8_t *at) {
    uint32_t pc = 0;
    depth = 0;
    look = NoLook;

    for (;;) {
      const Inst &inst = code[pc];
      switch (inst.op) {
        case Op::Char:
        case Op::CharEither:
        case Op::CharPair:
        case Op::CharFold:
        case Op::Any:
        case Op::Set: {
          const uint8_t *next = (inst.flags & InstBackward) ? backward(inst, at) : forward(inst, at);
          if (!next) goto fail;
          at = next;
          pc++;
          continue;
        }

        case Op::LineStart:
          if (at != begin) {
            if (!(inst.flags & InstMultiline)) goto fail;
            uint32_t cp;
            decode(before(at), &cp);
            if (!line_terminator(cp)) goto fail;
          }
          pc++;
          continue;

        case Op::LineEnd:
          if (at != end) {
            if (!(inst.flags & InstMultiline)) goto fail;
            uint32_t cp;
            decode(at, &cp);
            if (!line_terminator(cp)) goto fail;
          }
          pc++;
          continue;

        case Op::WordBoundary:
        case Op::NotWordBoundary: {
          bool folding = inst.flags & InstFold;
          uint32_t cp;
          bool left = false, right = false;
          if (at > begin) {
            decode(before(at), &cp);
            left = word(cp, folding);
          }
          if (at < end) {
            decode(at, &cp);
            right = word(cp, folding);
          }
          if ((left != right) != (inst.op == Op::WordBoundary)) goto fail;
          pc++;
          continue;
        }

        case Op::Backref:
          if (!reference(inst, &at)) goto fail;
          pc++;
          continue;

        case Op::Save:
          if (!push(EntrySlot, inst.a, slots[inst.a], 0)) return -1;
          slots[inst.a] = static_cast<size_t>(at - begin);
          pc++;
          continue;

        case Op::Reset:
          for (uint32_t slot = inst.a; slot < inst.b; slot++) {
            if (slots[slot] == ANT_REGEXP_UNSET) continue;
            if (!push(EntrySlot, slot, slots[slot], 0)) return -1;
            slots[slot] = ANT_REGEXP_UNSET;
          }
          pc++;
          continue;

        case Op::Jump:
          pc = inst.a;
          continue;

        case Op::Split: {
          uint32_t taken = (inst.flags & InstLazy) ? inst.b : inst.a;
          uint32_t other = (inst.flags & InstLazy) ? inst.a : inst.b;
          if (!push(EntryChoice, other, static_cast<size_t>(at - begin), 0)) return -1;
          pc = taken;
          continue;
        }

        case Op::Run: {
          const Inst &body = code[pc + 1];
          bool back = inst.flags & InstBackward;
          uint32_t count = 0;
          const uint8_t *edge = at;

          if (inst.flags & InstLazy) {
            while (count < inst.a) {
              const uint8_t *next = back ? backward(body, at) : forward(body, at);
              if (!next) goto fail;
              at = next;
              count++;
            }
            if (inst.b > inst.a) {
              size_t left = inst.b == Infinite ? ~static_cast<size_t>(0) : inst.b - inst.a;
              if (!push(EntryLazy, pc + 1, static_cast<size_t>(at - begin), left)) return -1;
            }
            pc += 2;
            continue;
          }

          if (!back && body.op == Op::Set) {
            const ClassMatch &match = *sets[body.a].match;
            while (count < inst.b && at < end) {
              uint8_t lead = *at;
              const uint8_t *next;
              if (lead < 0x80) {
                if (!match.ascii[lead]) break;
                next = at + 1;
              } else if (lead >= 0xC2 && lead < 0xE0 && end - at >= 2) {
                if (!match.two_byte(((lead & 0x1Fu) << 6) | (at[1] & 0x3Fu))) break;
                next = at + 2;
              } else {
                uint32_t cp;
                next = decode(at, &cp);
                if (!match.test(cp)) break;
              }
              at = next;
              if (++count == inst.a) edge = at;
            }
          } else while (count < inst.b) {
            const uint8_t *next = back ? backward(body, at) : forward(body, at);
            if (!next) break;
            at = next;
            if (++count == inst.a) edge = at;
          }
          if (count < inst.a) goto fail;
          if (at != edge) {
            uint32_t kind = back ? EntryGreedyBack : EntryGreedy;
            if (!push(kind, pc + 2, static_cast<size_t>(edge - begin), static_cast<size_t>(at - begin))) return -1;
          }
          pc += 2;
          continue;
        }

        case Op::RegisterSet:
          if (!push(EntryRegister, inst.x, values[inst.x], 0)) return -1;
          values[inst.x] = inst.a;
          pc++;
          continue;

        case Op::RegisterAdd:
          if (!push(EntryRegister, inst.x, values[inst.x], 0)) return -1;
          values[inst.x]++;
          pc++;
          continue;

        case Op::BranchBelow:
          pc = values[inst.x] < inst.a ? inst.b : pc + 1;
          continue;

        case Op::BranchReached:
          pc = values[inst.x] >= inst.a ? inst.b : pc + 1;
          continue;

        case Op::Mark:
          if (!push(EntryRegister, inst.x, values[inst.x], 0)) return -1;
          values[inst.x] = static_cast<size_t>(at - begin);
          pc++;
          continue;

        case Op::Progress:
          if (values[inst.x] == static_cast<size_t>(at - begin)) {
            if (!(inst.flags & InstCounted) || values[inst.a] >= inst.b) goto fail;
          }
          pc++;
          continue;

        case Op::LookBegin:
          if (!push(EntryLook | ((inst.flags & InstNegate) ? 0x100u : 0), inst.a, static_cast<size_t>(at - begin), look)) return -1;
          look = depth - 1;
          pc++;
          continue;

        case Op::LookEnd: {
          Entry *stack = this->stack.entries;
          size_t frame = look;
          Entry marker = stack[frame];
          if (inst.flags & InstNegate) {
            while (depth - 1 > frame) undo(stack[--depth]);
            depth = frame;
            look = marker.b;
            goto fail;
          }
          size_t kept = frame;
          for (size_t i = frame + 1; i < depth; i++) {
            uint32_t kind = stack[i].kind;
            if (kind == EntrySlot || kind == EntryRegister) stack[kept++] = stack[i];
          }
          depth = kept;
          look = marker.b;
          at = begin + marker.a;
          pc++;
          continue;
        }

        case Op::Match:
          return 1;
      }

    fail:
      for (;;) {
        if (depth == 0) return 0;
        Entry &entry = stack.entries[depth - 1];
        switch (entry.kind & 0xFF) {
          case EntryChoice:
            pc = entry.pc;
            at = begin + entry.a;
            depth--;
            break;

          case EntrySlot:
          case EntryRegister:
            undo(entry);
            depth--;
            continue;

          case EntryGreedy: {
            const uint8_t *current = before(begin + entry.b);
            pc = entry.pc;
            at = current;
            entry.b = static_cast<size_t>(current - begin);
            if (entry.b <= entry.a) depth--;
            break;
          }

          case EntryGreedyBack: {
            const uint8_t *current = begin + entry.b;
            current += width(current);
            pc = entry.pc;
            at = current;
            entry.b = static_cast<size_t>(current - begin);
            if (entry.b >= entry.a) depth--;
            break;
          }

          case EntryLazy: {
            const Inst &body = code[entry.pc];
            const uint8_t *from = begin + entry.a;
            const uint8_t *next = (body.flags & InstBackward) ? backward(body, from) : forward(body, from);
            if (!next) {
              depth--;
              continue;
            }
            pc = entry.pc + 1;
            at = next;
            entry.a = static_cast<size_t>(next - begin);
            if (entry.b != ~static_cast<size_t>(0) && --entry.b == 0) depth--;
            break;
          }

          default: {
            bool negate = entry.kind & 0x100;
            look = entry.b;
            if (!negate) {
              depth--;
              continue;
            }
            pc = entry.pc;
            at = begin + entry.a;
            depth--;
            break;
          }
        }
        break;
      }
    }
  }

  void undo(const Entry &entry) {
    if ((entry.kind & 0xFF) == EntrySlot) slots[entry.pc] = entry.a;
    else if ((entry.kind & 0xFF) == EntryRegister) values[entry.pc] = entry.a;
  }
};

}

void Stack::release() {
  free(entries);
  entries = nullptr;
  capacity = 0;
}

void Stack::trim() {
  if (!used && capacity > StackKeep) release();
  used = false;
}

int Native::match(Stack &stack, const uint8_t *subject, size_t length, size_t start, bool sticky, size_t *captures) {
  stack.used = true;
  Matcher matcher(*this, stack, subject, length);
  return matcher.run(start, sticky, captures);
}

}
