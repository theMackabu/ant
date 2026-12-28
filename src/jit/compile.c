#include "realm.h"
#include "compile.h"
#include "debug.h"
#include "opt/tier.h"
#include <time.h>

static void jit_emit_deferred_bails(jit_compile_t *c) {
  for (int i = 0; i < c->deferred_bail_count; i++) {
    jit_deferred_bail_t *site = &c->deferred_bails[i];
    MIR_append_insn(c->ctx, c->jit_func, site->label);
    mir_emit_bailout_boxed_exit(c->ctx, c->jit_func, site->bc_off, site->sp, &c->bailout_ctx);
  }
}

static void jit_emit_await_park_block(jit_compile_t *c) {
  MIR_append_insn(c->ctx, c->jit_func, c->await_park_block);
  if (c->writes_params) {
    MIR_reg_t r_param = MIR_new_func_reg(c->ctx, c->jit_func->u.func, MIR_JSVAL, "park_param");
    for (int i = 0; i < c->param_count; i++) {
      MIR_reg_t value = r_param;
      if (i < JIT_PARAM_HOIST_CAP && c->param_cache[i]) {
        value = c->param_cache[i];
        if (c->param_d_cache[i]) mir_d_to_i64(c->ctx, c->jit_func, value, c->param_d_cache[i], c->r_d_slot);
      } else MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_MOV, MIR_new_reg_op(c->ctx, r_param),
        MIR_new_mem_op(c->ctx, MIR_JSVAL, (MIR_disp_t)(i * (int)sizeof(ant_value_t)), c->r_slotbuf, 0, 1)));
      MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_MOV,
        MIR_new_mem_op(c->ctx, MIR_JSVAL, (MIR_disp_t)(i * (int)sizeof(ant_value_t)), c->r_args, 0, 1),
        MIR_new_reg_op(c->ctx, value)));
    }
  }
  MIR_reg_t r_res = MIR_new_func_reg(c->ctx, c->jit_func->u.func, MIR_JSVAL, "park_res");
  MIR_append_insn(c->ctx, c->jit_func, MIR_new_call_insn(c->ctx, 7,
    MIR_new_ref_op(c->ctx, c->await_park_proto),
    MIR_new_ref_op(c->ctx, c->imp_await_park),
    MIR_new_reg_op(c->ctx, r_res),
    MIR_new_reg_op(c->ctx, c->r_vm),
    MIR_new_uint_op(c->ctx, (uint64_t)(uintptr_t)c->func),
    MIR_new_reg_op(c->ctx, c->r_park_site),
    MIR_new_reg_op(c->ctx, c->r_park_sp)));
  MIR_append_insn(c->ctx, c->jit_func, MIR_new_ret_insn(c->ctx, 1, MIR_new_reg_op(c->ctx, r_res)));
}

static bool jit_resume_keeps_new_target(const jit_compile_t *c) {
  const sv_func_t *f = c->func;
  if (c->feat.needs_new_target || f->is_class_ctor) return true;
  return !(f->is_arrow || f->is_method || f->is_async || f->is_generator || f->is_eval || f->is_tla);
}

static void jit_emit_resume_tramp(jit_compile_t *c, const jit_bailout_emit_t *bail, MIR_item_t imp, const char *res_name) {
  mir_emit_bailout_spill_block(c->ctx, c->jit_func, bail);
  MIR_append_insn(c->ctx, c->jit_func, bail->tramp);

  if (c->r_jit_open_upvalues) {
    MIR_append_insn(c->ctx, c->jit_func,
                    MIR_new_call_insn(c->ctx, 4,
                                      MIR_new_ref_op(c->ctx, c->adopt_open_upvalues_proto),
                                      MIR_new_ref_op(c->ctx, c->imp_adopt_open_upvalues),
                                      MIR_new_reg_op(c->ctx, c->r_vm),
                                      MIR_new_reg_op(c->ctx, c->r_jit_open_upvalues)));
  }

  MIR_reg_t r_resume_res = MIR_new_func_reg(c->ctx, c->jit_func->u.func,
                                            MIR_JSVAL, res_name);
  if (c->has_captured_params && !c->writes_params) {
    mir_emit_fill_uncaptured_param_slots_from_args(
        c->ctx, c->jit_func, c->r_slotbuf, c->r_args, c->r_argc, c->captured_params, c->param_count);
  }
  if (c->writes_params) {
    for (int i = 0; i < c->param_count && i < JIT_PARAM_HOIST_CAP; i++) {
      if (!c->param_cache[i]) continue;
      if (c->param_d_cache[i])
        mir_d_to_i64(c->ctx, c->jit_func, c->param_cache[i], c->param_d_cache[i], c->r_d_slot);
      MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_MOV,
          MIR_new_mem_op(c->ctx, MIR_JSVAL,
              (MIR_disp_t)(i * sizeof(ant_value_t)), c->r_slotbuf, 0, 1),
          MIR_new_reg_op(c->ctx, c->param_cache[i])));
    }
  }
  if (c->r_async_direct) {
    MIR_label_t not_direct = MIR_new_label(c->ctx);
    MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_BEQ,
      MIR_new_label_op(c->ctx, not_direct), MIR_new_reg_op(c->ctx, c->r_async_direct), MIR_new_int_op(c->ctx, 0)));
    MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_OR,
      MIR_new_reg_op(c->ctx, c->r_bailout_off), MIR_new_reg_op(c->ctx, c->r_bailout_off),
      MIR_new_int_op(c->ctx, SV_JIT_RESUME_DIRECT)));
    MIR_append_insn(c->ctx, c->jit_func, not_direct);
  }
  c->call_tagging.resume = true;
  MIR_append_insn(c->ctx, c->jit_func,
                  MIR_new_call_insn(c->ctx, 18,
                                    MIR_new_ref_op(c->ctx, c->resume_proto),
                                    MIR_new_ref_op(c->ctx, imp),
                                    MIR_new_reg_op(c->ctx, r_resume_res),
                                    MIR_new_reg_op(c->ctx, c->r_vm),
                                    MIR_new_reg_op(c->ctx, c->r_closure),
                                    MIR_new_reg_op(c->ctx, c->r_this_curr),
                                    jit_resume_keeps_new_target(c) ? MIR_new_reg_op(c->ctx, c->r_new_target)
                                      : MIR_new_uint_op(c->ctx, mkval(kTypeUndefined, 0)),
                                    c->feat.needs_super ? MIR_new_reg_op(c->ctx, c->r_super_val)
                                      : MIR_new_uint_op(c->ctx, mkval(kTypeUndefined, 0)),
                                    MIR_new_reg_op(c->ctx, c->r_args),
                                    MIR_new_reg_op(c->ctx, c->r_argc),
                                    MIR_new_reg_op(c->ctx, c->r_args_buf),
                                    MIR_new_reg_op(c->ctx, c->r_bailout_sp),
                                    c->params_in_slotbuf ? MIR_new_reg_op(c->ctx, c->r_slotbuf) : MIR_new_uint_op(c->ctx, 0),
                                    MIR_new_int_op(c->ctx, c->params_in_slotbuf ? c->param_count : 0),
                                    MIR_new_reg_op(c->ctx, c->r_lbuf),
                                    MIR_new_int_op(c->ctx, c->n_locals),
                                    MIR_new_reg_op(c->ctx, c->r_bailout_off),
                                    c->finally_count ? MIR_new_reg_op(c->ctx, c->r_finally_area)
                                      : MIR_new_uint_op(c->ctx, 0)));
  c->call_tagging.resume = false;
  MIR_append_insn(c->ctx, c->jit_func,
                MIR_new_ret_insn(c->ctx, 1, MIR_new_reg_op(c->ctx, r_resume_res)));
}

static void jit_emit_stale_exits(jit_compile_t *c) {
  MIR_context_t ctx = c->ctx;
  MIR_item_t fn = c->jit_func;

  for (int s = 0; s < c->stale_site_count; s++) {
    const jit_stale_site_t *site = &c->stale_sites[s];
    MIR_append_insn(ctx, fn, site->label);
    for (int i = 0; i < site->sp; i++) {
      uint8_t type = c->stale_types[site->types_at + i];
      if (type != SLOT_BOXED)
        mir_emit_slot_boxed(ctx, fn, c->vs.regs[i], c->vs.d_regs[i], type, c->r_d_slot);
    }
    MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_MOV, MIR_new_reg_op(ctx, c->r_bailout_off),
        MIR_new_int_op(ctx, (int64_t)site->bc_off | SV_JIT_RESUME_STALE)));
    MIR_label_t *depth_exit = &c->stale_sp_exits[site->sp];
    if (!*depth_exit) *depth_exit = MIR_new_label(ctx);
    MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_JMP, MIR_new_label_op(ctx, *depth_exit)));
  }

  if (!c->needs_bailout) {
    c->bailout_ctx.spill = MIR_new_label(ctx);
    c->bailout_ctx.tramp = MIR_new_label(ctx);
    c->needs_bailout = true;
  }

  MIR_label_t drop = MIR_new_label(ctx);
  for (int sp = 0; sp <= c->vs.max; sp++) {
    if (!c->stale_sp_exits[sp]) continue;
    MIR_append_insn(ctx, fn, c->stale_sp_exits[sp]);
    if (!c->feat.needs_args_buf && sp > 0)
      MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_ALLOCA, MIR_new_reg_op(ctx, c->r_args_buf),
          MIR_new_uint_op(ctx, (uint64_t)sp * sizeof(ant_value_t))));
    for (int i = 0; i < sp; i++)
      MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_MOV,
          MIR_new_mem_op(ctx, MIR_T_I64, (MIR_disp_t)(i * (int)sizeof(ant_value_t)), c->r_args_buf, 0, 1),
          MIR_new_reg_op(ctx, c->vs.regs[i])));
    MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_MOV,
        MIR_new_reg_op(ctx, c->r_bailout_sp), MIR_new_int_op(ctx, sp)));
    MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_JMP, MIR_new_label_op(ctx, drop)));
  }

  MIR_append_insn(ctx, fn, drop);
  mir_emit_drop_owner_code_once(ctx, fn, c->js, "stale", 0, NULL, 0, true);
  if (!c->needs_lbuf && !c->use_unified_slotbuf && c->n_locals > 0)
    MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_ALLOCA, MIR_new_reg_op(ctx, c->r_lbuf),
        MIR_new_uint_op(ctx, (uint64_t)c->n_locals * sizeof(ant_value_t))));
  MIR_append_insn(ctx, fn, MIR_new_insn(ctx, MIR_JMP, MIR_new_label_op(ctx, c->bailout_ctx.spill)));
}

static void jit_unroll_numeric_loops(jit_compile_t *c) {
  for (MIR_insn_t jump = DLIST_HEAD(MIR_insn_t, c->jit_func->u.func->insns); jump;
       jump = DLIST_NEXT(MIR_insn_t, jump)) {
    if (jump->code != MIR_JMP || jump->ops[0].mode != MIR_OP_LABEL) continue;
    MIR_insn_t header = jump->ops[0].u.label;
    MIR_insn_t body[32];
    size_t count = 0;
    bool multiply = false, exit_check = false, valid = true;
    MIR_insn_t insn = DLIST_NEXT(MIR_insn_t, header);
    for (; insn && insn != jump; insn = DLIST_NEXT(MIR_insn_t, insn)) {
      if (count == sizeof(body) / sizeof(*body)) { valid = false; break; }
      switch (insn->code) {
        case MIR_MOV: case MIR_DMOV: case MIR_I2D:
        case MIR_DADD: case MIR_DSUB: case MIR_DMUL:
        case MIR_DLT: case MIR_DLE: case MIR_DGT: case MIR_DGE:
        case MIR_OR:
          break;
        case MIR_BEQ: case MIR_BNE:
          if (insn->ops[0].u.label == header) valid = false;
          exit_check = true;
          break;
        default: valid = false; break;
      }
      for (size_t i = 0; i < insn->nops; i++)
        if (insn->ops[i].mode == MIR_OP_MEM) valid = false;
      if (!valid) break;
      multiply |= insn->code == MIR_DMUL;
      body[count++] = insn;
    }
    if (!valid || insn != jump || !multiply || !exit_check) continue;
    for (size_t i = 0; i < count; i++)
      MIR_insert_insn_before(c->ctx, c->jit_func, jump, MIR_copy_insn(c->ctx, body[i]));
  }
}

static bool jit_insn_ends_flow(MIR_insn_t insn) {
  switch (insn->code) {
    case MIR_JMP: case MIR_JMPI: case MIR_SWITCH: case MIR_RET: case MIR_JRET:
      return true;
    default:
      return false;
  }
}

static void jit_sink_cold_blocks(jit_compile_t *c, MIR_insn_t body_tail) {
  enum { SCAN_LIMIT = 512 };
  DLIST(MIR_insn_t) *insns = &c->jit_func->u.func->insns;
  MIR_insn_t tail = DLIST_TAIL(MIR_insn_t, *insns);
  if (!tail || !jit_insn_ends_flow(tail) || !body_tail) return;
  MIR_insn_t last = body_tail;

  for (MIR_insn_t jump = DLIST_HEAD(MIR_insn_t, *insns); jump && jump != last;) {
    MIR_insn_t first = DLIST_NEXT(MIR_insn_t, jump);
    if (jump->code != MIR_JMP || jump->ops[0].mode != MIR_OP_LABEL ||
        !first || first->code != MIR_LABEL) {
      jump = first;
      continue;
    }
    MIR_insn_t target = jump->ops[0].u.label, end = first;
    int n = 0;
    while (end && end != target && end != last && n++ < SCAN_LIMIT)
      end = DLIST_NEXT(MIR_insn_t, end);
    MIR_insn_t block_last = end == target ? DLIST_PREV(MIR_insn_t, target) : NULL;
    while (block_last && block_last != jump && block_last->code == MIR_LABEL)
      block_last = DLIST_PREV(MIR_insn_t, block_last);
    MIR_insn_t branch = DLIST_PREV(MIR_insn_t, jump);
    bool inverted = branch && MIR_branch_code_p(branch->code) && branch->ops[0].u.label == first;
    bool bail_stub = block_last && block_last->code == MIR_JMP &&
                     block_last->ops[0].u.label == c->bailout_ctx.spill;
    if (!block_last || block_last == jump || (inverted && !bail_stub) || !jit_insn_ends_flow(block_last)) {
      jump = first;
      continue;
    }
    for (MIR_insn_t insn = first, next; ; insn = next) {
      next = DLIST_NEXT(MIR_insn_t, insn);
      DLIST_REMOVE(MIR_insn_t, *insns, insn);
      DLIST_APPEND(MIR_insn_t, *insns, insn);
      if (insn == block_last) break;
    }
    MIR_remove_insn(c->ctx, c->jit_func, jump);
    jump = target;
  }
}

static MIR_label_t jit_finally_landing(jit_compile_t *c, int push, MIR_label_t handler, MIR_reg_t value) {
  for (int i = 0; i < c->finally_landing_count; i++)
    if (c->finally_landings[i].push_off == push) return c->finally_landings[i].landing;

  if (c->finally_landing_count == c->finally_landing_cap) {
    int cap = c->finally_landing_cap ? c->finally_landing_cap * 2 : 4;
    jit_finally_landing_t *grown = realloc(c->finally_landings, (size_t)cap * sizeof(*grown));
    if (!grown) {
      c->ok = false;
      return handler;
    }
    c->finally_landings = grown;
    c->finally_landing_cap = cap;
  }

  MIR_label_t landing = MIR_new_label(c->ctx);
  c->finally_landings[c->finally_landing_count++] = (jit_finally_landing_t){
    .push_off = push, .landing = landing, .handler = handler, .value = value,
  };
  return landing;
}

static void jit_sync_try_stack(jit_compile_t *c) {
  if (!c->try_at) return;
  int *parent = c->try_at + c->func->code_len;
  int chain[JIT_TRY_MAX];
  int n = 0;

  for (int state = c->try_at[c->bc_off]; state >= 0; state = parent[state]) {
    if (c->func->code[state] == OP_FINALLY) continue;
    if (n == JIT_TRY_MAX) {
      c->ok = false;
      return;
    }
    chain[n++] = state;
  }

  for (int i = 0; i < n; i++) {
    int push = chain[n - 1 - i];
    int catch_off = push + sv_op_size[OP_TRY_PUSH] + sv_get_i32(c->func->code + push + 1);
    MIR_label_t handler = label_for_offset(c->ctx, &c->lm, catch_off);
    bool has_finally = c->func->code[push] == OP_TRY_PUSH_FINALLY;
    c->jit_try_stack[i] = (jit_try_entry_t){
      .catch_label = has_finally
        ? jit_finally_landing(c, push, handler, c->vs.regs[c->depth[push]])
        : handler,
      .finally_label = has_finally ? handler : NULL,
      .catch_bc_off = catch_off,
      .saved_sp = c->depth[push],
    };
  }

  c->jit_try_depth = n;
}

static bool jit_in_finally_body(const jit_compile_t *c) {
  if (!c->try_at) return false;
  const int *parent = c->try_at + c->func->code_len;
  for (int state = c->try_at[c->bc_off]; state >= 0; state = parent[state])
    if (c->func->code[state] == OP_FINALLY) return true;
  return false;
}

sv_jit_func_t sv_jit_compile(ant_t *js, sv_func_t *func, sv_closure_t *hint_closure) {
  return sv_jit_compile_tier(js, func, hint_closure, SV_JIT_TIER_AUTO);
}

_Thread_local sv_func_t *jit_compile_owner;
static sv_jit_func_t jit_compile_tier(ant_t *js, sv_func_t *func, sv_closure_t *hint_closure, sv_jit_tier_t tier);

sv_jit_func_t sv_jit_compile_tier(ant_t *js, sv_func_t *func, sv_closure_t *hint_closure, sv_jit_tier_t tier) {
  sv_func_prepare_ic_slots(js, func);
  sv_func_t *outer = jit_compile_owner;
  jit_call_tagging_t *outer_tagging = jit_call_tagging;
  jit_compile_owner = func;
  ant_realm_t *prev_realm = ant_realm_switch(js, func->realm);
  sv_jit_func_t code = jit_compile_tier(js, func, hint_closure, tier);
  ant_realm_restore(js, prev_realm);
  jit_compile_owner = outer;
  jit_call_tagging = outer_tagging;
  return code;
}

static void jit_note_module(sv_func_t *func, MIR_context_t ctx, MIR_module_t mod) {
  sv_func_sidecar_t *sidecar = func->unit ? sv_func_ensure_sidecar(func) : NULL;
  if (!sidecar) return;
  if (sidecar->jit_module_count == sidecar->jit_module_cap) {
    uint32_t cap = sidecar->jit_module_cap ? sidecar->jit_module_cap * 2 : 2;
    sv_jit_module_t *modules = realloc(sidecar->jit_modules, cap * sizeof(*modules));
    if (!modules) return;
    sidecar->jit_modules = modules;
    sidecar->jit_module_cap = cap;
  }
  sidecar->jit_modules[sidecar->jit_module_count++] = (sv_jit_module_t){ctx, mod};
}

static bool jit_fallback_warm(sv_func_t *func, bool crossed) {
  sv_func_sidecar_t *sidecar = sv_func_ensure_sidecar(func);
  if (!sidecar) return true;
  if (crossed && sidecar->jit_fallback_windows < JIT_FALLBACK_WARM_WINDOWS) sidecar->jit_fallback_windows++;
  return sidecar->jit_fallback_windows >= JIT_FALLBACK_WARM_WINDOWS;
}

static sv_jit_func_t jit_compile_tier(ant_t *js, sv_func_t *func, sv_closure_t *hint_closure, sv_jit_tier_t tier) {
  if (sv_debug_unlikely(SV_DEBUG_JITLESS)) {
    func->jit_compile_failed = true;
    return NULL;
  }
  
  bool crossed = tier != SV_JIT_TIER_CALLEE;
  if (!crossed) tier = SV_JIT_TIER_AUTO;

  struct timespec compile_t0;
  clock_gettime(CLOCK_MONOTONIC, &compile_t0);
  jit_compile_t compile = {
    .js = js,
    .func = func,
    .hint_closure = hint_closure,
    .cold_tier = tier == SV_JIT_TIER_COLD,
  };
  
  jit_compile_t *c = &compile;
  if (c->func->jit_compile_failed || c->func->jit_compiling) return NULL;
  
  if (tier != SV_JIT_TIER_HOT &&
      c->func->jit_code == NULL && c->func->jit_compiled_tfb_ver != 0 &&
      c->func->tfb_version == c->func->jit_compiled_tfb_ver) {
    c->func->jit_compile_failed = true;
    return NULL;
  }

  bool eligible = jit_is_eligible(c->func);
  
  bool opt_only = 
    !eligible && opt_tier_enabled() && 
    !c->func->is_generator && !c->func->is_tla && 
    c->func->code_len <= SV_OPT_MAX_CODE_BYTES;
  
  if (!eligible && !opt_only) {
    c->func->jit_compile_failed = true;
    return NULL;
  }

  c->func->jit_compiling = true;
  c->jc = c->js->jit_ctx;

  if (!c->jc) {
    sv_jit_init(c->js);
    c->jc = c->js->jit_ctx;
  }

  if (!c->jc) {
    c->func->jit_compiling = false;
    return NULL;
  }

  jit_load_externals_once(c->jc);
  
  if (opt_tier_enabled() && !ant_realm_multiple(c->js) && !c->js->interrupts_armed) {
    sv_jit_func_t opt = opt_tier_compile(c->js, c->func, c->hint_closure, opt_only);
    if (opt) {
      c->func->jit_compiling = false;
      c->func->jit_code_cold = false;
      c->func->jit_code_retier = false;
      return opt;
    }
  }
  
  if (opt_only) {
    c->func->jit_compiling = false;
    c->func->jit_compile_failed = true;
    return NULL;
  }

  if (tier != SV_JIT_TIER_HOT && opt_tier_enabled() && !jit_fallback_warm(func, crossed)) {
    if (crossed) c->func->back_edge_count = 0;
    c->func->jit_compiling = false;
    return NULL;
  }

  bool jit_compile_hot =
    tier == SV_JIT_TIER_HOT ||
    (tier == SV_JIT_TIER_AUTO &&
    (c->func->jit_loop_hot ||
    c->func->back_edge_count >= JIT_HOT_COMPILE_BACKEDGE_THRESHOLD));
  c->ctx = jit_compile_hot ? c->jc->ctx_hot : c->jc->ctx;

  c->forward_arguments = jit_can_forward_arguments(func);
  if (!jit_setup_frame(c)) {
    free(c->call_tagging.sites);
    return NULL;
  }
  
  if (c->func->has_try) {
    c->try_at = sv_func_try_map(c->func);
    if (!c->try_at) c->ok = false;
  }

  while (c->ip < c->end) {
    c->bc_off = (int)(c->ip - c->func->code);
    c->op = (sv_op_t)*c->ip;
    c->sz = sv_op_size[c->op];
    if (c->sz == 0) {
      c->ok = false;
      break;
    }

    if (c->depth[c->bc_off] < 0) {
      c->previous_ip = NULL;
      c->ip += c->sz;
      continue;
    }
    
    jit_sync_try_stack(c);
    if (!c->ok) break;
    if (jit_op_exits_to_interpreter(c->op) && jit_in_finally_body(c)) {
      c->ok = false;
      break;
    }

    int i = jit_label_at(&c->lm, c->bc_off);
    if (i >= 0) {
      vstack_flush_to_boxed(&c->vs, c->ctx, c->jit_func, c->r_d_slot);
      c->cmp_value = 0;
      memset(c->param_shadow, 0, sizeof(c->param_shadow));
      c->element_available = false;
      c->previous_ip = NULL;
      if (c->integer_locals) {
        for (int li = 0; li < c->n_locals; li++)
          if (!c->entry_integer_regs || !c->entry_integer_regs[li]) c->integer_locals[li] = 0;
      }
      MIR_append_insn(c->ctx, c->jit_func, c->lm.entries[i].label);
      c->vs.sp = c->depth[c->bc_off];
      vstack_forget_facts(&c->vs);
      if (c->known_func_locals)
        memset(c->known_func_locals, 0,
               (size_t)c->n_locals * sizeof(sv_func_t *));
      if (c->known_type_locals && c->local_d_regs) {
        for (int li = 0; li < c->n_locals; li++)
          if (c->known_type_locals[li] == SV_TI_NUM && c->has_captures && c->captured_locals && c->captured_locals[li])
            mir_i64_to_d(c->ctx, c->jit_func, c->local_d_regs[li],
                         c->local_regs[li], c->r_d_slot);
      }
    }

    c->previous_insn = DLIST_TAIL(MIR_insn_t, c->jit_func->u.func->insns);
    c->integer_store = -1;
    c->integer_value = 0;
    c->integer_range = (jit_integer_range_t){0};
    if (c->integer_locals && c->integer_local_ranges && (c->op == OP_PUT_LOCAL || c->op == OP_PUT_LOCAL8 || c->op == OP_SET_LOCAL || c->op == OP_SET_LOCAL8) && c->vs.sp > 0 &&
        c->vs.slot_type[c->vs.sp - 1] == SLOT_I32) {
      int idx = (c->op == OP_PUT_LOCAL8 || c->op == OP_SET_LOCAL8)
                    ? sv_get_u8(c->ip + 1)
                    : sv_get_u16(c->ip + 1);
      if (idx < c->n_locals && c->dnum_locals && c->dnum_locals[idx]) {
        char name[48];
        snprintf(name, sizeof(name), "integer_local_%d", c->integer_local_site++);
        c->integer_value = c->entry_integer_regs && c->entry_integer_regs[idx]
                               ? c->entry_integer_regs[idx]
                               : MIR_new_func_reg(c->ctx, c->jit_func->u.func, MIR_T_I64, name);
        MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_MOV, MIR_new_reg_op(c->ctx, c->integer_value), MIR_new_reg_op(c->ctx, vstack_top(&c->vs))));
        c->integer_store = idx;
        c->integer_range = c->entry_integer_regs && c->entry_integer_regs[idx]
                               ? c->entry_integer_ranges[idx]
                               : c->vs.integer_range[c->vs.sp - 1];
      }
    }

    switch (c->op) {
      case OP_CONST_I8:
      case OP_CONST:
      case OP_CONST8:
      case OP_UNDEF:
      case OP_MODULE_PAUSE:
      case OP_NULL:
      case OP_TRUE:
      case OP_FALSE:
      case OP_THIS:
      case OP_GLOBAL:
      case OP_EVAL_INTACT:
      case OP_SPECIAL_OBJ:
      case OP_OBJECT:
      case OP_ARRAY:
      case OP_ARRAY_LITERAL:
      case OP_ARRAY_INIT:
      case OP_EMPTY:
      case OP_REGEXP:
        jit_emit_literals(c);
        break;
      case OP_POP:
      case OP_DUP:
      case OP_DUP2:
      case OP_NIP:
      case OP_INSERT2:
      case OP_INSERT3:
      case OP_SWAP:
      case OP_SWAP_UNDER:
      case OP_ROT4_UNDER:
      case OP_ROT3L:
        jit_emit_stack(c);
        break;
      case OP_GET_ARG:
      case OP_PUT_ARG:
      case OP_SET_ARG:
      case OP_REST:
      case OP_GET_LOCAL:
      case OP_GET_LOCAL8:
      case OP_GET_SLOT_RAW:
      case OP_PUT_LOCAL:
      case OP_PUT_LOCAL8:
      case OP_SET_LOCAL:
      case OP_SET_LOCAL8:
      case OP_SET_LOCAL_UNDEF:
      case OP_INC_LOCAL:
      case OP_DEC_LOCAL:
      case OP_ADD_LOCAL:
        jit_emit_locals(c);
        break;
      case OP_ADD:
      case OP_ADD_NUM:
      case OP_SUB:
      case OP_SUB_NUM:
      case OP_MUL:
      case OP_MUL_NUM:
      case OP_DIV:
      case OP_DIV_NUM:
      case OP_MOD:
      case OP_EXP:
      case OP_NEG:
      case OP_UPLUS:
      case OP_INC:
      case OP_DEC:
      case OP_POST_INC:
      case OP_POST_DEC:
        jit_emit_arithmetic(c);
        break;
      case OP_LT:
      case OP_LE:
      case OP_GT:
      case OP_GE:
      case OP_SEQ:
      case OP_EQ:
      case OP_NE:
      case OP_SNE:
      case OP_IN:
      case OP_INSTANCEOF:
      case OP_CALL_IS_PROTO:
        jit_emit_compare(c);
        break;
      case OP_BAND:
      case OP_BOR:
      case OP_BXOR:
      case OP_SHL:
      case OP_SHR:
      case OP_USHR:
      case OP_BNOT:
      case OP_NOT:
      case OP_IS_UNDEF:
      case OP_IS_PRIMITIVE_TYPE:
      case OP_TYPEOF:
      case OP_VOID:
        jit_emit_bitwise(c);
        break;
      case OP_JMP:
      case OP_JMP_NOT_NULLISH:
      case OP_JMP_FALSE_PEEK:
      case OP_JMP_TRUE_PEEK:
      case OP_JMP_FALSE:
      case OP_JMP_TRUE:
      case OP_RETURN:
      case OP_RETURN_UNDEF:
#define JIT_EXIT_OP(name) case OP_##name:
#include "jit/exit_ops.h"
      case OP_TRY_PUSH:
      case OP_TRY_POP:
      case OP_THROW:
      case OP_THROW_ERROR:
      case OP_CATCH:
      case OP_TRY_PUSH_FINALLY:
      case OP_FINALLY:
      case OP_FINALLY_RET:
      case OP_FINALLY_DISCARD:
      case OP_UNWIND_JMP:
      case OP_LINE_NUM:
      case OP_COL_NUM:
      case OP_LABEL:
        jit_emit_control(c);
        break;
      case OP_CALL:
      case OP_TAIL_CALL:
      case OP_NEW:
      case OP_CHECK_CTOR:
        jit_emit_calls(c);
        break;
      case OP_CALL_CALL:
      case OP_CALL_CALL_SLOT:
      case OP_APPLY:
      case OP_CALL_SPREAD:
      case OP_CALL_SUPER:
      case OP_SUPER_APPLY:
      case OP_SUPER_SPREAD:
      case OP_SUPER_FORWARD:
      case OP_TAIL_CALL_METHOD:
      case OP_CALL_METHOD:
        jit_emit_methods(c);
        break;
      case OP_CALL_CHAR_CODE_AT:
      case OP_CALL_ARRAY_INCLUDES:
      case OP_CALL_STRING_INTRINSIC:
      case OP_CALL_MAP_TEMPLATE:
      case OP_TAIL_MAP_TEMPLATE:
      case OP_RE_EXEC_TRUTHY:
      case OP_RE_EXEC_DISCARD:
      case OP_LOAD_STABLE_BUILTIN:
      case OP_CALL_STABLE_BUILTIN:
        jit_emit_intrinsics(c);
        break;
      case OP_STR_APPEND_LOCAL:
      case OP_STR_ALC_SNAPSHOT:
      case OP_TO_STRING:
      case OP_TO_STRING_DEFER_NUMBER:
        jit_emit_strings(c);
        break;
      case OP_TO_PROPKEY:
      case OP_GET_FIELD:
      case OP_GET_FIELD2:
      case OP_GET_FIELD_OPT:
      case OP_IN_FIELD:
      case OP_PUT_FIELD:
      case OP_DEFINE_FIELD:
      case OP_DEFINE_SLOT:
      case OP_INIT_FIELD:
      case OP_DEFINE_METHOD_COMP:
      case OP_GET_ELEM:
      case OP_GET_ELEM_OPT:
      case OP_PUT_ELEM:
      case OP_GET_PRIVATE:
      case OP_GET_PRIVATE_OPT:
      case OP_HAS_PRIVATE:
      case OP_PUT_PRIVATE:
      case OP_DEF_PRIVATE:
      case OP_GET_LENGTH:
      case OP_DELETE:
      case OP_SET_PROTO:
      case OP_COPY_DATA_PROPS:
      case OP_SPREAD:
      case OP_APPEND:
      case OP_GET_SUPER_VAL:
      case OP_PUT_SUPER_VAL:
      case OP_GET_SUPER_FIELD:
      case OP_PUT_SUPER_FIELD:
        jit_emit_properties(c);
        break;
      case OP_GET_UPVAL:
      case OP_GET_UPVAL_VAL:
      case OP_PUT_UPVAL:
      case OP_SET_UPVAL:
      case OP_CLOSE_UPVAL:
      case OP_GET_GLOBAL:
      case OP_GET_GLOBAL_UNDEF:
      case OP_GET_EVAL_GLOBAL:
      case OP_GET_EVAL_GLOBAL_UNDEF:
      case OP_PUT_GLOBAL:
      case OP_PUT_EVAL_GLOBAL:
      case OP_DELETE_EVAL_VAR:
      case OP_IMPORT_DEFAULT:
      case OP_IMPORT_NAMED:
      case OP_EXPORT:
      case OP_CLOSURE:
      case OP_SET_NAME:
      case OP_SET_HOME_OBJ:
        jit_emit_bindings(c);
        break;
      case OP_FOR_IN:
      case OP_FOR_OF:
      case OP_DESTRUCTURE_INIT:
      case OP_ITER_NEXT:
      case OP_ITER_CLOSE:
      case OP_DESTRUCTURE_NEXT:
      case OP_DESTRUCTURE_CLOSE:
        jit_emit_iteration(c);
        break;
      default:
        c->ok = false;
        break;
    }

    for (MIR_insn_t insn = DLIST_NEXT(MIR_insn_t, c->previous_insn); insn;
         insn = DLIST_NEXT(MIR_insn_t, insn)) {
      if (c->op != OP_GET_ELEM && MIR_call_code_p(insn->code)) c->element_available = false;
      for (size_t oi = 0; oi < MIR_insn_nops(c->ctx, insn); oi++) {
        int output = 0;
        (void)MIR_insn_op_mode(c->ctx, insn, oi, &output);
        if (!output) continue;
        if (insn->ops[oi].mode == MIR_OP_MEM && c->op != OP_GET_ELEM) {
          MIR_reg_t base = insn->ops[oi].u.mem.base;
          if (base != c->r_slotbuf && base != c->r_lbuf && base != c->r_args_buf && base != c->r_iter_roots)
            c->element_available = false;
        }
        if (!c->integer_locals || insn->ops[oi].mode != MIR_OP_REG) continue;
        MIR_reg_t reg = insn->ops[oi].u.reg;
        if (reg <= c->local_reg_limit && c->local_by_reg[reg])
          c->integer_locals[c->local_by_reg[reg] - 1] = 0;
      }
    }
    if (c->integer_locals && c->integer_store >= 0) {
      c->integer_locals[c->integer_store] = c->integer_value;
      c->integer_local_ranges[c->integer_store] = c->integer_range;
      if ((c->op == OP_SET_LOCAL || c->op == OP_SET_LOCAL8) && c->vs.sp > 0) {
        int top = c->vs.sp - 1;
        MIR_append_insn(c->ctx, c->jit_func, MIR_new_insn(c->ctx, MIR_MOV,
            MIR_new_reg_op(c->ctx, c->vs.regs[top]), MIR_new_reg_op(c->ctx, c->integer_value)));
        vstack_clear_value_info(&c->vs, top);
        c->vs.slot_type[top] = SLOT_I32;
        c->vs.integer_range[top] = c->integer_range;
      }
    }
    if (c->vs.overflow) c->ok = false;
    if (!c->ok) break;
    c->previous_ip = c->func->code + c->bc_off;
    c->ip += c->sz;
  }

  if (!c->ok || c->vs.sp > 0) {
    jit_emit_exit_ret(c, MIR_new_uint_op(c->ctx, mkval(kTypeUndefined, 0)));
  }

  bool hot_ctx = c->ctx == c->jc->ctx_hot;
  bool retier = c->skipped_inline_paths && !c->cold_tier && c->call_entry;
  if (retier) jit_emit_entry_counter(c, "call", c->call_entry);

  MIR_insn_t body_tail = DLIST_TAIL(MIR_insn_t, c->jit_func->u.func->insns);
  if (c->stale_site_count) jit_emit_stale_exits(c);
  jit_emit_interrupt_exit(c);
  if (c->deferred_bail_count) jit_emit_deferred_bails(c);
  if (c->finally_landing_count) jit_emit_finally_landings(c);
  if (c->await_park_block) jit_emit_await_park_block(c);
  if (c->needs_bailout) jit_emit_resume_tramp(c, &c->bailout_ctx, c->imp_resume, "resume_res");
  if (c->needs_promote) jit_emit_resume_tramp(c, &c->promote_ctx, c->imp_promote_resume, "promote_res");
  jit_call_tagging = NULL;

  if (hot_ctx) jit_unroll_numeric_loops(c);
  
  jit_sink_cold_blocks(c, body_tail);
  MIR_finish_func(c->ctx);
  MIR_finish_module(c->ctx);
  
  if (sv_debug_unlikely(SV_DEBUG_DUMP_JIT)) MIR_output_module(c->ctx, stderr, c->mod);

  vstack_free(&c->vs);
  free(c->local_regs);
  free(c->integer_locals);
  free(c->local_by_reg);
  free(c->integer_local_ranges);
  free(c->entry_integer_ranges);
  free(c->entry_integer_regs);
  free(c->dnum_locals);
  free(c->induction_locals);
  free(c->local_d_regs);
  free(c->known_func_locals);
  free(c->known_type_locals);
  free(c->self_binding_guards);
  free(c->captured_params);
  free(c->captured_locals);
  free(c->tdz_captured_locals);
  free(c->feat.builder_target_slots);
  free(c->promote_sites);
  free(c->osr_loop_body);
  free(c->stale_sites);
  free(c->stale_types);
  free(c->stale_sp_exits);
  free(c->deferred_bails);
  free(c->lm.index);
  free(c->depth);
  free(c->try_at);
  free(c->finally_landings);

  if (!c->ok) {
    if (sv_debug_unlikely(SV_DEBUG_JIT_WARN)) fprintf(
      stderr, "jit: compile-failed func=%s code_len=%d%s\n",
      c->func->name ? c->func->name : "<anonymous>",
      c->func->code_len, c->vs.overflow ? " reason=vstack-overflow" : ""
    );
    
    MIR_remove_module(c->ctx, c->mod);
    free(c->call_tagging.sites);
    c->func->jit_compile_failed = true;
    c->func->jit_compiling = false;
    
    return NULL;
  }

  int insns = 0;
  if (hot_ctx || sv_debug_unlikely(SV_DEBUG_JIT_WARN))
    for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, c->jit_func->u.func->insns); insn; insn = DLIST_NEXT(MIR_insn_t, insn))
      insns++;
  MIR_gen_set_optimize_level(c->ctx, !hot_ctx ? JIT_BASE_OPT_LEVEL
                                     : insns > JIT_BIG_HOT_INSN_LIMIT ? JIT_BIG_HOT_OPT_LEVEL : JIT_HOT_OPT_LEVEL);

  jit_code_info_ctx = (jit_code_info_ctx_t){
    .item = c->jit_func,
    .func = c->func,
    .tagging = &c->call_tagging,
  };
  MIR_load_module(c->ctx, c->mod);
  MIR_link(c->ctx, MIR_set_gen_interface, NULL);

  sv_jit_func_t generated = MIR_gen(c->ctx, c->jit_func);
  bool unregistered = jit_code_info_ctx.failed;
  c->func->jit_compiling = false;
  jit_code_info_ctx = (jit_code_info_ctx_t){0};
  free(c->call_tagging.sites);

  MIR_insn_t insn;
  while ((insn = DLIST_HEAD(MIR_insn_t, c->jit_func->u.func->insns)) != NULL)
    MIR_remove_insn(c->ctx, c->jit_func, insn);

  jit_release_gen_scratch(c->jc, c->ctx);

  struct timespec compile_t1;
  clock_gettime(CLOCK_MONOTONIC, &compile_t1);
  
  int64_t compile_ns = 
    (int64_t)(compile_t1.tv_sec - compile_t0.tv_sec) * 1000000000LL +
    (compile_t1.tv_nsec - compile_t0.tv_nsec);

  if (!generated || unregistered) {
    if (unregistered && sv_debug_unlikely(SV_DEBUG_JIT_WARN)) fprintf(
      stderr, "jit: compile-failed func=%s reason=unregistered\n",
      c->func->name ? c->func->name : "<anonymous>"
    );
    
    c->func->jit_compile_failed = true;
    return NULL;
  }
  
  jit_note_module(c->func, c->ctx, c->mod);

  c->func->jit_compiled_tfb_ver = c->func->tfb_version;
  c->func->jit_code_cold = tier == SV_JIT_TIER_COLD;
  c->func->jit_code_retier = retier;
  c->func->jit_await_park = c->await_park;
  
  if (tier == SV_JIT_TIER_COLD && c->cold_ns_item && c->cold_ns_item->addr) {
    ((int64_t *)c->cold_ns_item->addr)[1] = JIT_COLD_PROMOTE_COMPILE_MULTIPLE * JIT_HOT_COMPILE_COLD_RATIO * compile_ns;
  }
  
  if (sv_debug_unlikely(SV_DEBUG_JIT_WARN)) fprintf(
    stderr, "jit: compiled func=%s code_len=%d max_stack=%d locals=%d insns=%d tier=%s ms=%.1f\n",
    c->func->name ? c->func->name : "<anonymous>",
    c->func->code_len, c->func->max_stack, c->func->max_locals, insns,
    tier == SV_JIT_TIER_COLD ? "cold" : jit_compile_hot ? "hot" : "cheap",
    (double)compile_ns / 1e6
  );
  
  return generated;
}
