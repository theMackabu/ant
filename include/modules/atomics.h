#pragma once

#include <stdint.h>
#include <pthread.h>

#include "types.h"

__attribute__((cold, minsize)) 
void init_atomics_module(ant_t *js);
void cleanup_atomics_module(ant_t *js);
void atomics_wake_isolate(ant_t *js);

typedef struct WaitQueueEntry {
  ant_t *js;
  pthread_cond_t cond;
  pthread_mutex_t mutex;
  const void *address;
  int notified;
  struct WaitQueueEntry *next;
} WaitQueueEntry;

typedef struct {
  WaitQueueEntry *head;
  pthread_mutex_t lock;
} WaitQueue;

void wait_queue_remove(WaitQueue *queue, WaitQueueEntry *entry);
double wait_queue_notify(WaitQueue *queue, const void *address, double count);
