#pragma once

#include "types.h"

static constexpr size_t STREAM_INLINE_STATE_SIZE = 48;

typedef void (*stream_finalize_fn)(ant_t *js, ant_value_t stream_obj, void *state);
typedef void (*stream_end_fn)(ant_t *js, ant_value_t stream_obj);
typedef void (*stream_init_fn)(ant_t *js, ant_value_t obj, ant_value_t options);

void stream_init_constructors(ant_t *js);
void stream_begin_construct(ant_t *js, ant_value_t stream_obj);

__attribute__((cold, minsize)) ant_value_t stream_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t stream_consumers_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t stream_promises_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t stream_web_library(ant_t *js);

ant_value_t stream_readable_constructor(ant_t *js);
ant_value_t stream_writable_constructor(ant_t *js);
ant_value_t stream_readable_prototype(ant_t *js);
ant_value_t stream_writable_prototype(ant_t *js);
ant_value_t stream_duplex_prototype(ant_t *js);
ant_value_t stream_transform_prototype(ant_t *js);

ant_value_t stream_construct_readable(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target);
ant_value_t stream_construct_writable(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target);
ant_value_t stream_construct_duplex(ant_t *js, ant_value_t base_proto, ant_value_t options, ant_value_t new_target);
ant_value_t stream_readable_push_value(ant_t *js, ant_value_t stream_obj, ant_value_t chunk, ant_value_t encoding);
ant_value_t stream_readable_push(ant_t *js, ant_value_t stream_obj, ant_value_t chunk, ant_value_t encoding);
ant_value_t stream_construct(ant_t *js, ant_value_t base_proto, ant_value_t raw_options, stream_init_fn init_fn, ant_value_t new_target);

ant_value_t stream_readable_end(ant_t *js, ant_value_t stream_obj);
ant_value_t stream_readable_resume(ant_t *js, ant_value_t stream_obj);
ant_value_t stream_readable_pause(ant_t *js, ant_value_t stream_obj);
ant_value_t stream_destroy(ant_t *js, ant_value_t stream_obj, ant_value_t error);

void stream_init_readable_object(ant_t *js, ant_value_t obj, ant_value_t options);
void stream_init_writable_object(ant_t *js, ant_value_t obj, ant_value_t options);
void stream_init_duplex_object(ant_t *js, ant_value_t obj, ant_value_t options);

void *stream_get_attached_state(ant_value_t stream_obj);
void *stream_get_inline_state(ant_value_t stream_obj);
void stream_clear_attached_state(ant_value_t stream_obj);

void stream_set_end_hook(ant_value_t stream_obj, stream_end_fn hook);
void stream_set_destroyed(ant_t *js, ant_value_t stream_obj, bool destroyed);
void stream_set_auto_destroy(ant_value_t stream_obj, bool auto_destroy);
bool stream_is_destroyed(ant_t *js, ant_value_t stream_obj);
bool stream_is_closed(ant_value_t stream_obj);
bool stream_get_auto_destroy(ant_value_t stream_obj);
void stream_set_readable(ant_t *js, ant_value_t stream_obj, bool readable);
void stream_set_attached_state(ant_value_t stream_obj, void *state, stream_finalize_fn finalize);
bool stream_object_holds_attached_state(ant_value_t stream_obj);

bool stream_set_raw_reader(ant_t *js, ant_value_t stream_obj, ant_value_t reader, ant_value_t on_read);
bool stream_set_raw_paused(ant_value_t stream_obj, bool paused);
bool stream_is_raw_paused(ant_value_t stream_obj);
ant_value_t stream_detach_raw_reader(ant_t *js, ant_value_t stream_obj, ant_value_t extra);
