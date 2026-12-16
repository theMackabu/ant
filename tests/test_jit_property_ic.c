// meson test -C build jit-property-ic
#include "../src/jit/jit_internal.h"
#include "gc/roots.h"
#include <assert.h>

// Inject registration failure only into this translation unit's IC helpers.
static int registrations_until_failure = -1;
static int registration_attempts;
static bool test_shape_ref_register(ant_t *js, ant_shape_t **slot) {
  registration_attempts++;
  // Invalid context and allocation failure share the registry's fail path.
  if (registrations_until_failure == 0) return sv_ic_shape_ref_register(NULL, slot);
  if (registrations_until_failure > 0) registrations_until_failure--;
  return sv_ic_shape_ref_register(js, slot);
}
#define sv_ic_shape_ref_register test_shape_ref_register
#include "../src/silver/ops/property.h"
#undef sv_ic_shape_ref_register

static void check_field_codegen(
    ant_shape_t *shape, ant_value_t proto, sv_get_field_ic_kind_t kind, bool specialized, bool hot) {
  sv_ic_entry_t ic = {
    .cached_shape = shape,
    .cached_aux = SV_GF_IC_AUX_ACTIVE_BIT,
    .get_kind = kind,
    .guard.receiver_proto = proto,
  };
  sv_func_t callee = {.ic_slots = &ic, .ic_count = 1};
  sv_atom_t atom = {.str = "absent", .len = 6};
  MIR_context_t ctx = MIR_init();
  MIR_new_module(ctx, "property_ic");
  MIR_type_t ret_type = MIR_JSVAL;
  MIR_item_t fn = MIR_new_func(ctx, "missing", 1, &ret_type, 0);
  MIR_new_func_reg(ctx, fn->u.func, MIR_T_I64, "cage_base");
  MIR_reg_t obj = MIR_new_func_reg(ctx, fn->u.func, MIR_JSVAL, "obj");
  MIR_reg_t dst = MIR_new_func_reg(ctx, fn->u.func, MIR_JSVAL, "dst");
  MIR_reg_t epoch = MIR_new_func_reg(ctx, fn->u.func, MIR_T_I64, "epoch");
  MIR_label_t slow = MIR_new_label(ctx);
  sv_jit_ctx_t jc = {.ctx_hot = hot ? ctx : NULL};
  ant_t emitter_js = {.jit_ctx = &jc};
  assert(mir_emit_get_field_ic_fastpath(ctx, fn, &emitter_js, &callee, 0, 0, &atom, obj, dst, slow, epoch, NULL, false));
  MIR_append_insn(ctx, fn, slow);
  MIR_append_insn(ctx, fn, MIR_new_ret_insn(ctx, 1, MIR_new_reg_op(ctx, dst)));
  MIR_finish_func(ctx);
  MIR_finish_module(ctx);

  int guards = 0, prototype_loads = 0;
  MIR_reg_t callable_ptr = 0;
  bool callable_null_guard = false, callable_identity = false;
  for (MIR_insn_t insn = DLIST_HEAD(MIR_insn_t, fn->u.func->insns); insn;
       insn = DLIST_NEXT(MIR_insn_t, insn)) {
    if (insn->code == MIR_MOV && insn->ops[0].mode == MIR_OP_REG &&
        insn->ops[1].mode == MIR_OP_MEM) {
      const char *name = MIR_reg_name(ctx, insn->ops[0].u.reg, fn->u.func);
      if (specialized && vtype(proto) == kTypeFunction &&
          strncmp(name, "gf_miss_obj_", sizeof("gf_miss_obj_") - 1) == 0 &&
          insn->ops[1].u.mem.disp == offsetof(sv_closure_t, func_obj)) {
        callable_ptr = insn->ops[0].u.reg;
      }
      if (specialized && vtype(proto) == kTypeFunction &&
          insn->ops[1].u.mem.disp == offsetof(ant_object_t, ic_identity)) {
        assert(callable_ptr && callable_null_guard);
        assert(insn->ops[1].u.mem.base == callable_ptr);
        callable_identity = true;
      }
      if (strncmp(name, "gf_icp_", sizeof("gf_icp_") - 1) == 0) {
        assert(insn->ops[1].u.mem.disp == offsetof(sv_ic_entry_t, guard.receiver_proto));
        prototype_loads++;
      }
    }
    if (callable_ptr && insn->code == MIR_BEQ &&
        insn->ops[1].mode == MIR_OP_REG && insn->ops[1].u.reg == callable_ptr &&
        insn->ops[2].mode == MIR_OP_INT && insn->ops[2].u.i == 0) {
      assert(insn->ops[0].u.label == slow);
      callable_null_guard = true;
    }
    if (insn->code != MIR_BNE || insn->ops[1].mode != MIR_OP_REG) continue;
    const char *name = MIR_reg_name(ctx, insn->ops[1].u.reg, fn->u.func);
    assert(strncmp(name, "gf_own_", sizeof("gf_own_") - 1) != 0);
    if (strncmp(name, "gf_miss_kind_", sizeof("gf_miss_kind_") - 1) != 0) continue;
    assert(insn->ops[2].mode == MIR_OP_INT || insn->ops[2].mode == MIR_OP_UINT);
    uint64_t emitted_kind = insn->ops[2].mode == MIR_OP_INT ? (uint64_t)insn->ops[2].u.i : insn->ops[2].u.u;
    assert(emitted_kind == SV_GF_IC_MISSING);
    guards++;
  }
  assert(guards == (specialized ? 1 : 0));
  if (specialized && vtype(proto) == kTypeFunction) assert(callable_identity);
  // Trained positive sites keep the original single prototype-guard load.
  if (kind == SV_GF_IC_PROTOTYPE) assert(prototype_loads == 1);
  if (!shape) assert(prototype_loads == (hot ? 2 : 1));
  MIR_finish(ctx);
}

typedef struct { size_t len, cap; } shape_ref_room_t;

static constexpr size_t FULL_SHAPE_REFS = SIZE_MAX / (4 * sizeof(ant_shape_t **)) + 1;

static shape_ref_room_t exhaust_shape_refs(ant_t *js) {
  shape_ref_room_t room = {js->ic.shape_ref_len, js->ic.shape_ref_cap};
  js->ic.shape_ref_len = js->ic.shape_ref_cap = FULL_SHAPE_REFS;
  return room;
}

static void restore_shape_refs(ant_t *js, shape_ref_room_t room) {
  assert(js->ic.shape_ref_len == FULL_SHAPE_REFS && js->ic.shape_ref_cap == FULL_SHAPE_REFS);
  js->ic.shape_ref_len = room.len;
  js->ic.shape_ref_cap = room.cap;
}

static void check_failed_fills(ant_t *js, ant_value_t object, ant_shape_t *old_shape) {
  registrations_until_failure = 0;
  const char *keys[] = {"target", "absent"};
  for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
    sv_atom_t atom = {.str = intern_string(js, keys[i], strlen(keys[i])), .len = (uint32_t)strlen(keys[i])};
    sv_ic_entry_t ic = {.cached_shape = old_shape, .cached_index = 123, .get_kind = SV_GF_IC_PROTOTYPE};
    sv_func_t callee = {.ic_slots = &ic, .ic_count = 1};
    uint8_t code[] = {OP_GET_FIELD, 0, 0, 0, 0, 0, 0};
    ant_value_t out = Ant_Value_Undefined;
    shape_ref_room_t room = exhaust_shape_refs(js);
    assert(sv_try_prop_get_field_ic_no_effect(js, object, &atom, &callee, code, &out));
    restore_shape_refs(js, room);
    assert(ic.cached_shape == NULL && !(ic.shape_ref_mask & SV_IC_SHAPE_REF_CACHED));
    ant_value_t ignored;
    assert(!sv_ic_try_get_hit(js, &ic, object, js_obj_ptr(object), &atom, &ignored, NULL));
    if (i == 0) assert(Ant_Value_AsNumberUnchecked(out) == 41);
    else assert(vtype(out) == kTypeUndefined);
  }

  sv_atom_t atom = {.str = intern_string(js, "target", 6), .len = 6};
  sv_ic_entry_t ic = {.cached_shape = old_shape, .cached_index = 123};
  shape_ref_room_t room = exhaust_shape_refs(js);
  assert(Ant_Value_AsNumberUnchecked(sv_put_field_cached(js, object, Ant_Value_FromNumber(42), &atom, &ic)) == 42);
  restore_shape_refs(js, room);
  assert(Ant_Value_AsNumberUnchecked(js_get(js, object, "target")) == 42);
  assert(ic.cached_shape == NULL && !(ic.shape_ref_mask & SV_IC_SHAPE_REF_CACHED));

  // A first fill stays unusable even after the index and epoch are written.
  memset(&ic, 0, sizeof(ic));
  room = exhaust_shape_refs(js);
  assert(Ant_Value_AsNumberUnchecked(sv_put_field_cached(js, object, Ant_Value_FromNumber(43), &atom, &ic)) == 43);
  restore_shape_refs(js, room);
  assert(ic.cached_shape == NULL && !(ic.shape_ref_mask & SV_IC_SHAPE_REF_CACHED));
}

static void check_partial_transition(ant_t *js, ant_shape_t *from, ant_shape_t *to) {
  sv_ic_entry_t ic = {0};
  ic.guard.add.epoch = js->ic.epoch;
  registrations_until_failure = 1;
  int attempts = registration_attempts;
  sv_ic_set_add_transition(js, &ic, from, to, 1, js->ic.epoch, 0);
  assert(registration_attempts == attempts + 2);
  assert(ic.guard.add.epoch == js->ic.epoch);
  assert(ic.guard.add.from_shape == from && ic.guard.add.to_shape == NULL);
  assert(ic.shape_ref_mask == SV_IC_SHAPE_REF_ADD_FROM);
  registrations_until_failure = -1;
  sv_ic_set_add_transition(js, &ic, from, to, 1, js->ic.epoch, 0);
  assert(ic.guard.add.epoch == js->ic.epoch && ic.guard.add.slot == 1);
  assert(ic.guard.add.to_shape == to);
  // Registered slots must remain alive until the shape-root list is cleared.
  sv_ic_shape_refs_cleanup(js);
  assert(ic.guard.add.from_shape == NULL && ic.guard.add.to_shape == NULL);
}

// Compiled shape snapshots retain their shape and check only the shape
// pointer, so a shape's property metadata may be edited in place only while
// it has one owner (shape_prepare_metadata_write); a retained shape is shared,
// and an edit goes to a copy, leaving the snapshotted shape as it was.
static void check_shape_metadata_writes_need_one_owner(ant_t *js) {
  const char *key = intern_string(js, "snapshot", 8);
  const char *extra = intern_string(js, "extra", 5);
  for (unsigned operation = 0; operation < 4; operation++) {
    ant_shape_t *root = ant_shape_new(js);
    ant_shape_t *shape = ant_shape_clone(root);
    ant_shape_release(root);
    uint32_t slot;
    assert(shape && ant_shape_add_interned(js, shape, key, ANT_PROP_ATTR_DEFAULT, &slot));
    assert(ant_shape_add_interned(js, shape, extra, ANT_PROP_ATTR_DEFAULT, &slot));

    // a snapshot's reference makes the shape shared
    ant_shape_retain(shape);
    assert(ant_shape_is_shared(shape));
    ant_shape_t *copy = ant_shape_clone(shape);
    assert(copy && !ant_shape_is_shared(copy));

    if (operation == 0) assert(ant_shape_set_attrs_interned(js, copy, key, 0));
    if (operation == 1) assert(ant_shape_prop_mut_at(copy, 0));
    if (operation == 2) assert(ant_shape_remove_slot(js, copy, 0));
    if (operation == 3) assert(ant_shape_set_data_slot(js, copy, 0, ANT_PROP_ATTR_WRITABLE));

    // the retained shape keeps the metadata compiled code saw
    const ant_shape_prop_t *prop = ant_shape_prop_at(shape, 0);
    assert(prop && prop->key.interned == key && prop->attrs == ANT_PROP_ATTR_DEFAULT);
    assert(ant_shape_lookup_interned(shape, key) == 0);

    ant_shape_release(copy);
    ant_shape_release(shape);
    ant_shape_release(shape);
  }
}

static void check_unchanged_metadata(ant_t *js) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t value = Ant_Object_Create(js);
  GC_ROOT_PIN(js, value);
  ant_value_t proto = js_get_proto(js, value);
  const char *key = intern_string(js, "stable", 6);
  assert(!is_err(mkprop_interned_exact(js, value, key, Ant_Value_True, ANT_PROP_ATTR_DEFAULT)));
  ant_shape_t *shape = js_obj_ptr(value)->shape;
  ant_shape_retain(shape);
  uint32_t epoch = js->ic.epoch;
  js_set_proto(js, value, proto);
  assert(!is_err(mkprop_interned_exact(js, value, key, Ant_Value_False, ANT_PROP_ATTR_DEFAULT)));
  js_set_descriptor(js, value, key, 6, JS_DESC_W | JS_DESC_C | JS_DESC_E);
  assert(js_obj_ptr(value)->shape == shape);
  assert(js_get(js, value, key) == Ant_Value_False);
  assert(js->ic.epoch == epoch);
  js_set_descriptor(js, value, key, 6, JS_DESC_C | JS_DESC_E);
  assert(js->ic.epoch != epoch);
  assert(ant_shape_get_attrs(shape, 0) == ANT_PROP_ATTR_DEFAULT);
  assert(!(ant_shape_get_attrs(js_obj_ptr(value)->shape, 0) & ANT_PROP_ATTR_WRITABLE));
  ant_shape_release(shape);
}

int main(void) {
  char stack_base;
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, &stack_base);
  check_shape_metadata_writes_need_one_owner(js);
  check_unchanged_metadata(js);
  GC_ROOT_SAVE(roots, js);
  ant_value_t old = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, old);
  ant_value_t object = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, object);
  js_set_proto(js, object, Ant_Value_Null);
  js_set(js, old, "other", Ant_Value_FromNumber(1));
  js_set(js, object, "padding", Ant_Value_FromNumber(0));
  js_set(js, object, "target", Ant_Value_FromNumber(41));
  ant_shape_t *shape = js_obj_ptr(object)->shape;
  ant_shape_t *old_shape = js_obj_ptr(old)->shape;
  assert(shape && old_shape && shape != old_shape);

  for (int hot = 0; hot <= 1; hot++) {
    check_field_codegen(shape, old, SV_GF_IC_MISSING, true, hot);
    check_field_codegen(shape, Ant_Value_Null, SV_GF_IC_MISSING, true, hot);
    check_field_codegen(shape, mkval(kTypeFunction, 1), SV_GF_IC_MISSING, true, hot);
    check_field_codegen(shape, Ant_Value_FromNumber(1), SV_GF_IC_MISSING, false, hot);
    check_field_codegen(shape, Ant_Value_Undefined, SV_GF_IC_MISSING, false, hot);
    check_field_codegen(NULL, Ant_Value_Null, SV_GF_IC_MISSING, false, hot);
    check_field_codegen(NULL, Ant_Value_Null, SV_GF_IC_OWN, false, hot);
    check_field_codegen(shape, old, SV_GF_IC_PROTOTYPE, false, hot);
  }
  puts("PASS missing handler requires an object/null prototype and guards the C enum value");
  check_failed_fills(js, object, old_shape);
  check_partial_transition(js, old_shape, shape);
  puts("PASS failed shape registration preserves reads/writes without publishing mismatched IC metadata");
  GC_ROOT_RESTORE(js, roots);
  Ant_Destroy(js);
}
