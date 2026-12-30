#pragma once

#include <stdatomic.h>
#include <errors.h>

#include "string_window.h"
#include "arena.h"
#include "shapes.h"
#include "pool.h"
#include "object.h"
#include "runtime.h"
#include "handles.h"
#include "primordials.h"
#include "descriptors.h"
#include "gc/objects.h"
#include "silver/code_unit.h"

#include "esm/loader.h"
#include "esm/library.h"
#include "modules/json.h"
#include "modules/math.h"
#include "modules/timer.h"
#include "modules/buffer.h"
#include "modules/regex.h"

typedef struct ant_iterator_registry {
  struct ant_iterator_entry *entries;
  size_t len;
  size_t cap;
} ant_iterator_registry_t;

typedef struct {
  ant_object_t *base;
  ant_object_t *proto;
  ant_shape_t *base_shape;
  ant_shape_t *proto_shape;
  uint32_t object_epoch;
} ant_with_unscopables_cache_t;

typedef struct {
  ant_object_t *object;
  ant_shape_t *shape;
  ant_value_t proto;
  uint32_t own_valueof_data_slot;
  uint32_t ic_epoch;
} ant_to_primitive_cache_t;

typedef struct {
  ant_shape_t *shape;
  ant_value_t keys;
  uint32_t ic_epoch;
  uint32_t names;
  bool own_only;
} ant_for_in_cache_t;

typedef struct {
  const char *name;
  uint32_t len;
  bool is_const;
  bool abandoned;
  ant_value_t value;
} ant_global_lexical_t;

typedef struct ant_array_join_frame {
  struct ant_array_join_frame *prev;
  ant_value_t receiver;
} ant_array_join_frame_t;

static constexpr int MAX_STRINGIFY_DEPTH   = 64;
static constexpr int MAX_PROTO_CHAIN_DEPTH = 256;
static constexpr int MAX_MULTIREF_OBJS     = 128;
static constexpr int MAX_DENSE_INITIAL_CAP = 8;

// new Array(n) allocates dense storage for the whole length up to this
// many elements, so filling it stays on the fast path
static constexpr uint32_t MAX_DENSE_PREALLOC_LEN = 65536;

static constexpr uint32_t INTERN_INDEX_CACHE_SIZE = 1024;
static constexpr uint32_t ANT_FOR_IN_CACHE_SIZE = 64;

static constexpr uint32_t INTERN_MEMO_SIZE = 64;
static constexpr uint32_t CJS_BUILTIN_CACHE_SIZE = 8;
static constexpr uint32_t ANT_RUNTIME_WEB_COMPAT = 1u << 0;

static_assert(
  (INTERN_MEMO_SIZE & (INTERN_MEMO_SIZE - 1)) == 0, 
  "the intern memo is indexed by a mask"
);

typedef struct {
  const char *bytes;
  const char *interned;
} ant_intern_memo_entry_t;

typedef enum {
  ANT_INSPECT_SHOW_HIDDEN = 1 << 0,
  ANT_INSPECT_EXPAND      = 1 << 1,
  ANT_INSPECT_SORTED      = 1 << 2,
  ANT_INSPECT_SHOW_PROXY  = 1 << 3,
} ant_inspect_flags_t;

typedef enum: uint8_t {
  ANT_CODEGEN_NO_STRINGS = 1 << 0,
  ANT_CODEGEN_NO_WASM    = 1 << 1,
} ant_codegen_flags_t;

typedef struct ant_stringify_ctx {
  struct ant_stringify_ctx *next;
  struct ant_stringify_ctx **pprev;

  int depth;
  int indent;
  int max_depth;
  int multiref_count;
  int multiref_next_id;
  uint8_t flags;

  ant_value_t stack[MAX_STRINGIFY_DEPTH];
  ant_value_t multiref_objs[MAX_MULTIREF_OBJS];
  int multiref_ids[MAX_MULTIREF_OBJS];
} ant_stringify_ctx_t;

typedef struct {
  uintptr_t key_a;
  uintptr_t key_b;
  ant_value_t value;
} ant_ptr_pair_entry_t;

typedef struct {
  ant_ptr_pair_entry_t *entries;
  uint32_t len;
  uint32_t mask;
} ant_ptr_pair_map_t;

struct ant_isolate_t {
  // silver virtual machine for this isolate
  sv_vm_t *vm;
  
  // JIT compiler state and compiled code registry
  void *jit_ctx;
  
  // event loop driving asynchronous operations
  struct uv_loop_s *loop;
  
  // active VM stack segments used by GC and stack walks
  gc_vm_seg_t *vm_segs;
  
  // saved Ant frames across calls into foreign code
  struct ant_foreign_call *foreign_calls;
  
  // stack pointer saved before entering libuv
  uintptr_t uv_run_sp;
  
  // libuv stack segments skipped by conservative GC
  struct gc_uv_seg *uv_segs;

  ant_object_t *objects;
  ant_object_t *permanent_objects;
  
  ant_worker_t *worker;
  ant_worker_t *workers;
  ant_thread_mailbox_t *thread_mailbox;
  
  ant_guest_t *guest;
  ant_guest_t *guests;
  ant_watch_t *watch;
  
  // TODO: registry struct
  descriptor_entry_t *desc_registry;
  ant_process_state_t *process_state;
  ant_event_list_t *global_events;
  ant_value_t emit_plain_key;
  ant_regex_state_t *regex_state;
  json_layout_cache_t *json_layout_cache;
  ant_shape_t *index_layout_shape;
  server_runtime_t *server_runtimes;
  abort_timeout_entry_t *abort_timeouts;
  eventsource_state_t *active_eventsources;
  websocket_state_t *active_websockets;
  child_process_t *active_children;
  ant_ipc_channel_t *ipc_channels;
  ant_ipc_sent_t *ipc_orphans;
  dns_channel_t *dns_channels;
  dns_channel_t *dns_default_channel;
  dns_request_t *dns_requests;
  uint8_t dns_result_order;
  ant_regexp_realm_t regexp;
  ant_iterator_registry_t iterators;
  net_server_t *net_servers;
  net_socket_t *net_sockets;
  ant_tls_socket_t *tls_sockets;
  ant_tls_server_t *tls_servers;
  sandbox_state_t *sandboxes;
  ant_napi_state_t *napi;
  ant_embed_state_t *embed;
  ant_port_binding_t *port_bindings;
  broadcast_member_t *broadcast_members;
  perf_eld_monitor_t *eld_monitors;
  ant_http_pool_t *http_pool;
  navigator_locks_t *navigator_locks;
  fetch_request_t *fetch_requests;
  fs_request_t *fs_requests;
  crypto_random_job_t *crypto_random_jobs;
  fs_watcher_t *fs_watchers;
  rl_interface_t *rl_interfaces;
  uint64_t rl_next_interface_id;
  // END TODO
  
  sf_store_t *wasm_store;
  wasm_extern_handle_t *wasm_memory_views;
  size_t wasm_view_epoch;
  ant_ptr_pair_map_t wasm_instance_owners;
  bool wasm_pending_import_throw;
  bool wasm_traced_all;
  
  struct {
    double stream_high_water_mark;
    double stream_object_high_water_mark;
    double net_auto_select_family_timeout;
    bool net_auto_select_family;
  } defaults;

  ant_fixed_arena_t obj_arena;
  ant_fixed_arena_t obj_wide_arena;
  ant_fixed_arena_t obj_large_arena;
  ant_fixed_arena_t closure_arena;
  ant_fixed_arena_t upvalue_arena;
  ant_fixed_arena_t promise_arena;
  uint32_t last_promise_id;
  
  uint32_t prototype_write_epoch;
  uint32_t array_chain_plain_epoch;
  uint32_t json_chain_plain_epoch;
  uint32_t proxy_proto_plain_epoch;
  uint32_t absence_epoch;
  uint32_t protectors_invalid;

  struct {
    uint32_t epoch;
    uint32_t obj_epoch;
    uint32_t next_object_identity;
    
    ant_shape_t ***shape_ref_slots;
    size_t shape_ref_len;
    size_t shape_ref_cap;
    
    sv_gf_mega_cache_t *gf_mega;
    sv_gf_mega_cache_t *gf_mega_keyed;
    struct sv_keyed_put_cache *keyed_put;
    
    sv_gf_poly_t *gf_polys;
    sv_pf_poly_t *pf_polys;
  } ic;

  ant_value_t **c_roots;
  size_t c_root_count;
  size_t c_root_cap;

  ant_library_ns_t libraries[ANT_LIBRARY_COUNT];
  ant_host_module_t *host_modules;

  struct {
    ant_shape_t *roots[ANT_INOBJ_MAX_SLOTS + 1];
    ant_shape_roots_t *proto_roots;
    ant_shape_roots_t null_roots;
    ant_value_t cached_protos[8];
    ant_shape_t *cached_roots[8];
    ant_shape_heap_t heap;
    uint16_t gc_epoch;
  } shapes;

  const char *code;
  const char *filename;

  // globalThis.Ant
  ant_value_t Ant;
  
  ant_realm_t *realm;
  ant_realm_t *realms;
  
  ant_realm_t *main_realm;
  ant_realm_t *builtin_realm;
  ant_realm_t *error_realm;
  
  ant_value_t global;
  ant_value_t global_this;
  ant_value_t global_sandbox;
  ant_value_t eval_closure_env;
  ant_value_t eval_closure_root;
  uint32_t proxy_descriptor_depth;
  uint32_t proxy_descriptor_checks;
  ant_realm_t *microtask_realm;
  
  ant_codegen_flags_t codegen_blocked;
  _Atomic uint8_t interrupt_pending;
  
  bool interrupts_armed;
  bool uncloneable_marked;
  bool preparing_stack;
  bool terminating;
  bool quiet_errors;
  bool web_realms;
  vm_interrupt_t *interrupt_run;
  
  ant_value_t length_str;
  ant_value_t empty_str;
  ant_value_t ascii_chars[128];

  // TODO: struct
  ant_global_lexical_t *global_lexicals;
  uint32_t global_lexical_count;
  uint32_t global_lexical_cap;
  uint32_t *global_lexical_index;
  uint32_t global_lexical_index_cap;

  struct {
    ant_value_t hooks;
    ant_value_t import_meta;
    
    struct {
      ant_value_t cache;
      ant_value_t parent;
      ant_value_t main;
      ant_value_t constructor;
      uint64_t generation;
      
      struct {
        ant_value_t specifier;
        ant_value_t exports;
        bool bare;
      } builtins[CJS_BUILTIN_CACHE_SIZE];
    } cjs;
    
    ant_esm_state_t *state;
    ant_module_t *module_stack;
    const char *main_path;
    ant_value_t entry;
    ant_module_loader_t loader;
    bool sealed;
  } modules;

  struct {
    ant_intern_table_t *table;
    const char *length;
    const char *buffer;
    const char *prototype;
    const char *exec;
    const char *replace;
    const char *constructor;
    const char *promise;
    const char *eval;
    const char *resolve;
    const char *then;
    const char *to_json;
    const char *name;
    const char *message;
    const char *stack_trace_limit;
    const char *prepare_stack_trace;
    const char *done;
    const char *value;
    const char *get;
    const char *set;
    const char *enumerable;
    const char *configurable;
    const char *writable;
    const char *arguments;
    const char *callee;
    const char *next;
    const char *ret;
    const char *define_property;
    const char *get_own_property_descriptor;
    const char *module_cache;
    const char *idx[INTERN_INDEX_CACHE_SIZE];
    const char *proxy_traps[13];
  } intern;

  ant_value_t exception;
  ant_value_t exception_oom;

  ant_stringify_ctx_t *stringify;
  ant_array_join_frame_t *array_join_stack;
  ant_stringify_ctx_t stringify_root;

  struct {
    void *base;
    size_t limit;
    void *floor;
  } cstk;

  struct {
    struct sym_registry_entry *registry;

    ant_value_t object_proto;
    ant_value_t array_proto;
    ant_value_t function_proto;
    ant_value_t string_proto;
    ant_value_t number_proto;
    ant_value_t boolean_proto;
    ant_value_t promise_ctor;
    ant_value_t promise_proto;
    ant_value_t promise_resolve;
    ant_value_t promise_then;
    ant_value_t bigint_proto;
    ant_value_t symbol_proto;
    ant_value_t array_values_fn;
    ant_value_t array_push_fn;
    ant_value_t array_ctor;
    ant_value_t array_iterator_next;
    ant_value_t string_ctor;
    ant_value_t number_to_string_fn;
    ant_value_t eval_fn;
    ant_value_t math_fns[ANT_MATH_INTRINSIC_COUNT];
    ant_value_t iterator_proto;
    ant_value_t array_iterator_proto;
    ant_value_t string_iterator_proto;
    ant_value_t generator_proto;
    ant_value_t async_generator_proto;
    ant_value_t async_iterator_proto;

    #define ANT_SYMBOL(name, _desc) ant_value_t name##_sym;
    #include "symbol_list.h"
  } sym;

  struct {
    #define ANT_BUILTIN(name) ant_value_t name;
    #define ANT_BUILTIN_ARR(name, n) ant_value_t name[n];
    #include "isolate_values.h"
  } builtins;

  struct {
    #define ANT_MUTABLE_ROOT(name) ant_value_t name;
    #define ANT_MUTABLE_ROOT_ARR(name, n) ant_value_t name[n];
    #include "isolate_values.h"
  } mutable_roots;

  struct {
    ArrayBufferData **entries;
    uint32_t count;
    uint32_t cap;
    size_t bytes;
    size_t meta_bytes;
    struct buffer_view_set *views;
    void (*external_released)(ant_t *js);
    bool external_dirty;
  } buffers;

  ant_offset_t max_size;
  double perf_time_origin_ms;
  double perf_loop_start_ms;
  double perf_elu_start_ms;

  struct {
    ant_pool_t rope;
    ant_pool_t symbol;
    ant_pool_t permanent;
    ant_class_pool_t bigint;
    ant_string_pool_t string;
  } pool;

  struct {
    size_t closures;
    size_t upvalues;
    size_t arrays;
  } alloc_bytes;
  
  gc_array_storage_cache_t array_storage;
  
  struct {
    size_t last_live;
    size_t pool_alloc;
    size_t offheap_alloc;
    size_t overflow_live;
    size_t offheap_last_live;
    size_t code_alloc;
    size_t closure_alloc;
    size_t closure_at_minor;
    size_t closure_wm_at_major;
    size_t closure_wm_minor_tried;
    size_t pool_last_live;
    uint64_t alloc_since_major;
    size_t arrays_at_collect;
    size_t alloc_limit;
    size_t pool_limit;
    size_t array_limit;
    size_t array_major_limit;
    size_t idle_retry_at;
    size_t heap_limit;

    size_t tick;
    size_t nursery_threshold;
    uint32_t major_every_n;
    uint32_t major_live_growth_x256;
    uint32_t major_pool_growth_x256;
    uint32_t minor_surv_ewma;
    uint32_t major_recl_ewma;
    uint32_t major_time_share_ewma;
    uint32_t major_work_share_ewma;
    uint64_t last_major_end_ns;
    uint64_t minor_cost_ns;
    uint64_t major_cost_ns;
  
    uint64_t epoch;
    uint8_t obj_epoch;
    
    bool minor;
    bool skip_minors;
    bool skip_probe;
    bool realm_reach;
    bool parallel_mark;
    bool heap_limit_hit;
    
    uint8_t heap_limit_strikes;
    uint64_t parallel_cpu_ns;

    gc_major_tally_t marked;
    size_t shared_array_bytes;

    struct {
      bool pending;
      bool sweeping;
      uint8_t epoch;
      uint32_t chunk;
      uint32_t end_chunk;
      size_t off;
      size_t end_off;
      size_t expected;
      size_t freed;
      size_t array_debt;
      size_t overflow_debt;
      size_t stat_demand;
      size_t stat_forced;
      size_t last_demand;
      size_t last_forced;
      uint64_t stat_demand_ns;
      uint64_t stat_forced_ns;
      uint64_t last_demand_ns;
      uint64_t last_forced_ns;
      uint8_t *prompt;
      uint32_t prompt_cap;
      uint32_t *chunk_live;
      uint32_t chunk_live_len;
      uint32_t chunk_live_cap;
    } lazy;
    
    ant_object_t **mark_stack;
    size_t mark_sp;
    size_t mark_cap;
    
    struct sv_closure **deferred_closures;
    size_t deferred_closure_count;
    size_t deferred_closure_cap;
  
    gc_func_mark_profile_t func_profile;
    sv_func_t **func_stack;
    size_t func_sp;
    size_t func_cap;
    bool func_draining;
  
    sv_func_t **fb_funcs;
    size_t fb_len;
    size_t fb_cap;
  
    struct gc_string_block_mark *string_marks;
    size_t string_mark_len, string_mark_cap;
  
    struct gc_large_string_mark *large_string_marks;
    size_t large_string_mark_len, large_string_mark_cap;
  
    struct gc_bigint_block *bigint_blocks;
    size_t bigint_block_len, bigint_block_cap;
  } gc;

  ant_object_t *objects_old;
  ant_object_t *pending_promises_old;
  
  ant_object_t *pending_promises_young;
  ant_object_t *pending_promises_young_tail;

  coroutine_t *coro_free;
  uint32_t coro_free_count;
  struct sv_activation *act_free;
  uint32_t act_free_count;

  size_t old_live_count;
  size_t minor_gc_count;

  ant_object_t **remember_set;
  size_t remember_set_len;
  size_t remember_set_cap;

  ant_object_t **permanent_roots;
  size_t permanent_root_len;
  size_t permanent_root_cap;
  size_t permanent_root_traced;

  sv_code_units_t code_units;

  struct {
    ant_code_arena_t code;
    ant_code_arena_t parse;
    struct code_intern *interns;
  } arenas;

  size_t remembered_upvalue_len;
  size_t remembered_upvalue_cap;
  struct sv_upvalue **remembered_upvalues;

  size_t remembered_closure_len;
  size_t remembered_closure_cap;
  struct sv_closure **remembered_closures;
  
  size_t remembered_coroutine_len;
  size_t remembered_coroutine_cap;
  struct coroutine **remembered_coroutines;

  struct sv_closure **young_closures;
  size_t young_closure_len;
  size_t young_closure_cap;

  struct sv_upvalue **young_upvalues;
  size_t young_upvalue_len;
  size_t young_upvalue_cap;

  size_t young_closure_trigger;
  size_t gc_closure_promoted_since_major;

  bool gc_running;
  bool gc_remember_overflow;
  bool gc_objects_running;
  bool gc_use_nursery_major_floor;

  struct {
    ant_object_t **collections;
    size_t collection_len;
    size_t collection_cap;
    size_t collection_old;

    ant_value_t *kept_alive;
    size_t kept_alive_len;
    size_t kept_alive_traced;
    size_t kept_alive_cap;

    struct {
      ant_object_t *owner;
      ant_value_t key;
      ant_value_t value;
      uint8_t kind;
    } *minor_edges;

    size_t minor_edge_len;
    size_t minor_edge_cap;

    void *pending;
    void (*mark)(ant_t *js, ant_value_t value);
    bool (*key_alive)(ant_t *js, ant_value_t key);

    bool registry_overflow;
    bool minor_edge_overflow;
    bool pending_active;
    bool pending_oom;
    bool kept_alive_overflow;
    bool finalization_pending;
  } weak_gc;

  uint32_t jit_active_depth;
  uint32_t vm_exec_depth;

#ifdef ANT_WASM_EMBED
  uint32_t wasm_interrupt_ticks;
  bool wasm_interrupt_enabled;
#endif

  ant_timer_state_t timers;
  union {
    struct {
      bool microtasks_draining;
      bool async_context_dirty;
    };
    uint16_t checkpoint_gate;
  };

  uint16_t async_scopes;
  uint16_t async_loops;
  bool async_resources;

  ant_value_t async_context;
  ant_value_t async_root;
  ant_value_t uncaught_context;
  ant_value_t uncaught_error;
  
  uint32_t microtask_siblings;
  bool destroying;
  bool process_exiting;
  bool loop_yield;
  
  struct coroutine *active_async_coro;
  struct gc_temp_root_scope *temp_roots;

  struct {
    ant_value_t *items;
    size_t len;
    size_t traced;
    size_t cap;
    bool contextual;
    bool late_handled;
  } pending_rejections;

  ant_ptr_pair_map_t cfunc_promoted;
  ant_value_t construct_proxy_target;
  ant_value_t construct_proxy_proto;
  ant_value_t construct_seed;
  ant_value_t construct_dirty_seed;
  bool construct_pending_used;
  ant_ptr_pair_map_t cfunc_named;

  struct {
    struct ant_cfunc_slab *slabs;
    ant_ptr_pair_map_t free;
  } cfunc_records;

  struct {
    ant_with_unscopables_cache_t with_unscopables_absent;
    ant_to_primitive_cache_t to_primitive_absent;
    ant_for_in_cache_t for_in[ANT_FOR_IN_CACHE_SIZE];
  } runtime_cache;

  struct {
    char **argv;
    char **exec_argv;
    char **eval_argv;
    const char *ls_fp;
    const char *location;
    int argc;
    int argv_lead;
    int exec_argc;
    int eval_argc;
    int pid;
    uint32_t flags;
  } runtime;

  bool owns_mem;
  bool owns_loop;
  bool fatal_error;
  bool uncaught_nonfatal;
  ant_uncaught_fn uncaught_hook;

  struct {
    ant_pool_t young;
    ant_pool_t old;

    size_t young_alloc;
    struct gc_rope_mark *marks;
    struct gc_rope_mark *last_mark;

    size_t mark_count;
    size_t mark_cap;

    uint32_t mark_epoch;
    bool minor_marking;
    bool conservative_marking;
    bool untrusted_marking;

    uint32_t young_blocks_major;
    uint32_t young_blocks_minor;
    uint32_t young_keep_major;
    uint32_t young_keep_minor;

    ant_string_builder_t **remembered_builders;
    size_t remembered_builder_len;
    size_t remembered_builder_cap;
  } rope_gc;
  
  ant_value_t primordials;
  ant_value_t primordial_values[ANT_PRIMORDIAL_COUNT];
  
  ant_intern_memo_entry_t intern_memo[INTERN_MEMO_SIZE];
  ant_string_window_set_t string_windows[ANT_STRING_WINDOW_SETS];
  uint32_t string_window_turn;
  
  struct ant_listen_policy *listen_policy;
  ant_value_t eval_leaf_env;
  uint64_t eval_env_serial;
  uint32_t eval_var_epoch;
};

// TODO: rename
static inline ant_value_t js_glob(ant_t *js) { return js->global; }
static inline void js_set_filename(ant_t *js, const char *filename) { js->filename = filename; }

static inline void ant_ic_epoch_bump(ant_t *js) {
  if (++js->ic.epoch == 0) js->ic.epoch = 1;
}

static inline void ant_ic_obj_epoch_bump(ant_t *js) {
  if (++js->ic.obj_epoch == 0) js->ic.obj_epoch = 1;
}

static inline void js_cstk_refresh_floor(ant_t *js) {
  uintptr_t base = (uintptr_t)js->cstk.base;
  size_t limit = js->cstk.limit;
  js->cstk.floor = NULL;
  if (limit != 0 && base > limit) js->cstk.floor = (void *)(base - limit);
}

static inline void js_setstackbase(ant_t *js, void *base) {
  js->cstk.base = base;
  js_cstk_refresh_floor(js);
}

static inline void js_setstacklimit(ant_t *js, size_t max) {
  js->cstk.limit = max;
  js_cstk_refresh_floor(js);
}

static inline void Ant_Isolate_NestStack(ant_t *host, ant_t *child, void *frame) {
  uintptr_t sp = (uintptr_t)frame;
  uintptr_t base = (uintptr_t)host->cstk.base;
  size_t used = base > sp ? base - sp : 0;
  js_setstackbase(child, frame);
  js_setstacklimit(child, host->cstk.limit > used ? host->cstk.limit - used : 0);
}

static inline ant_realm_t *Ant_Isolate_Enter(ant_t *js) {
  ant_realm_t *outer = ant_cfunc_intern_realm;
  ant_cfunc_intern_realm = js->builtin_realm;
  return outer;
}

static inline void Ant_Isolate_Exit(ant_realm_t *outer) {
  ant_cfunc_intern_realm = outer;
}
