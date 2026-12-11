#ifdef ISOLATE_ARENA
ISOLATE_ARENA(obj_arena,       ANT_OBJECT_SIZE,             ANT_ARENA_OBJECT_CELLS, 1, true)
ISOLATE_ARENA(obj_wide_arena,  ANT_OBJECT_WIDE_SIZE,        ANT_ARENA_OBJECT_CELLS, 4, false)
ISOLATE_ARENA(obj_large_arena, ANT_OBJECT_LARGE_SIZE,       ANT_ARENA_OBJECT_CELLS, 8, false)
ISOLATE_ARENA(closure_arena,   sizeof(sv_closure_t),        offsetof(sv_closure_t, gc_epoch),   ANT_ARENA_MAX / ANT_CLOSURE_ARENA_MAX, true)
ISOLATE_ARENA(upvalue_arena,   sizeof(sv_upvalue_t),        offsetof(sv_upvalue_t, gc_epoch),   ANT_ARENA_MAX / ANT_UPVALUE_ARENA_MAX, true)
ISOLATE_ARENA(promise_arena,   sizeof(ant_promise_state_t), 0,                                  ANT_ARENA_MAX / ANT_PROMISE_ARENA_MAX, true)
ISOLATE_ARENA(obj_medium_arena, ANT_OBJECT_MEDIUM_SIZE,     ANT_ARENA_OBJECT_CELLS, 8, true)
#undef ISOLATE_ARENA
#endif
