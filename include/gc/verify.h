#pragma once

#include <string.h>

#ifdef ANT_GC_VERIFY
typedef struct ant_isolate_t ant_t;
typedef struct ant_object ant_object_t;
typedef struct sv_closure sv_closure_t;

void gc_verify_stress(ant_t *js);
void gc_verify_tighten_limits(ant_t *js);
void gc_verify_cards(ant_t *js);
void gc_verify_quarantine_reset(void);
void gc_verify_poison_object(ant_object_t *obj);

bool gc_verify_quarantine_closure(sv_closure_t *c);
bool gc_verify_closure_quarantined(const sv_closure_t *c);

#define GC_VERIFY_STRESS(js)         gc_verify_stress(js)
#define GC_VERIFY_TIGHTEN_LIMITS(js) gc_verify_tighten_limits(js)
#define GC_VERIFY_CARDS(js)          gc_verify_cards(js)
#define GC_VERIFY_POISON_OBJECT(obj) gc_verify_poison_object(obj)
#define GC_VERIFY_QUARANTINE_RESET() gc_verify_quarantine_reset()
#define GC_VERIFY_POISON_BYTES(p, n) memset((void *)(p), 0xdb, (size_t)(n))
#define GC_VERIFY_QUARANTINE_CLOSURE(c)  gc_verify_quarantine_closure(c)
#define GC_VERIFY_CLOSURE_QUARANTINED(c) gc_verify_closure_quarantined(c)
#else
#define GC_VERIFY_STRESS(js)         ((void)0)
#define GC_VERIFY_TIGHTEN_LIMITS(js) ((void)0)
#define GC_VERIFY_CARDS(js)          ((void)0)
#define GC_VERIFY_POISON_OBJECT(obj) ((void)0)
#define GC_VERIFY_QUARANTINE_RESET() ((void)0)
#define GC_VERIFY_POISON_BYTES(p, n) ((void)0)
#define GC_VERIFY_QUARANTINE_CLOSURE(c)  false
#define GC_VERIFY_CLOSURE_QUARANTINED(c) false
#endif
