// meson test -C build jit-long-label-address
#include "mir.h"
#include "mir-gen.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static constexpr int64_t START = 7;
static constexpr int PADDING = 300000;

static void check_far_label(unsigned level, int padding) {
  MIR_context_t ctx = MIR_init();
  MIR_gen_init(ctx);
  MIR_gen_set_optimize_level(ctx, level);
  MIR_module_t module = MIR_new_module(ctx, "long_label_address");
  MIR_type_t result_type = MIR_T_I64;
  MIR_item_t function = MIR_new_func(ctx, "jump", 1, &result_type, 1, MIR_T_I64, "pad");
  MIR_reg_t pad = MIR_reg(ctx, "pad", function->u.func);
  MIR_reg_t result = MIR_new_func_reg(ctx, function->u.func, MIR_T_I64, "result");
  MIR_reg_t target = MIR_new_func_reg(ctx, function->u.func, MIR_T_I64, "target");
  MIR_insn_t padded = MIR_new_label(ctx);
  MIR_insn_t far = MIR_new_label(ctx);

  MIR_append_insn(ctx, function, MIR_new_insn(ctx, MIR_MOV,
      MIR_new_reg_op(ctx, result), MIR_new_int_op(ctx, START)));
  MIR_append_insn(ctx, function, MIR_new_insn(ctx, MIR_BT,
      MIR_new_label_op(ctx, padded), MIR_new_reg_op(ctx, pad)));
  MIR_append_insn(ctx, function, MIR_new_insn(ctx, MIR_LADDR,
      MIR_new_reg_op(ctx, target), MIR_new_label_op(ctx, far)));
  MIR_append_insn(ctx, function, MIR_new_insn(ctx, MIR_JMPI, MIR_new_reg_op(ctx, target)));
  MIR_append_insn(ctx, function, padded);
  for (int i = 0; i < padding; i++)
    MIR_append_insn(ctx, function, MIR_new_insn(ctx, MIR_ADD,
        MIR_new_reg_op(ctx, result), MIR_new_reg_op(ctx, result), MIR_new_reg_op(ctx, pad)));
  MIR_append_insn(ctx, function, far);
  MIR_append_insn(ctx, function, MIR_new_ret_insn(ctx, 1, MIR_new_reg_op(ctx, result)));
  MIR_finish_func(ctx);
  MIR_finish_module(ctx);
  MIR_load_module(ctx, module);
  MIR_link(ctx, MIR_set_gen_interface, NULL);

  int64_t (*jump)(int64_t) = (int64_t (*)(int64_t))MIR_gen(ctx, function);
  assert(jump);
  assert(jump(0) == START);
  assert(jump(1) == START + padding);
  assert(jump(3) == START + 3 * (int64_t)padding);
  MIR_gen_finish(ctx);
  MIR_finish(ctx);
}

int main(void) {
  for (unsigned level = 0; level <= 1; level++) {
    check_far_label(level, 16);
    check_far_label(level, PADDING);
  }
  puts("PASS JIT label addresses beyond the adr range");
  return 0;
}
