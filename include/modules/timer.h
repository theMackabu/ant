#pragma once

#include "types.h"
#include "modules/microtasks.h"

struct timer_entry;
struct immediate_entry;

typedef struct {
  struct timer_entry *timers;
  
  microtask_queue_t next_ticks;
  microtask_queue_t microtasks;
  
  struct immediate_entry *immediates;
  struct immediate_entry *immediates_tail;
  struct immediate_entry *immediates_scanned;
  
  uintptr_t immediates_batch_scanned;
  struct immediate_entry *immediates_processing;
  
  uint64_t last_job_id;
  int next_timer_id;
  int next_immediate_id;
  int active_timer_count;
  int active_refed_timer_count;
} ant_timer_state_t;

__attribute__((cold, minsize)) ant_value_t timers_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t timers_promises_library(ant_t *js);

__attribute__((cold, minsize)) 
void init_timer_module(ant_t *js);
void cleanup_timer_module(ant_t *js);
void process_immediates(ant_t *js);

int has_pending_timers(ant_t *js);
int has_pending_immediates(ant_t *js);
int has_active_immediates(ant_t *js);

ant_value_t queue_immediate_with_args(ant_t *js, ant_value_t callback, ant_args_t);
