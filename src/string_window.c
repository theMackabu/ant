#include "string_window.h"
#include "isolate.h"
#include "utf8.h"

#include <stdlib.h>

static constexpr uint32_t WINDOW_FIRST_UNITS = 16;
static constexpr uint32_t WINDOW_GROWTH = 4;
static constexpr uint32_t WINDOW_NOT_READ = UINT32_MAX - 1;

static void window_extend(ant_string_window_t *w) {
  uint32_t room = ANT_STRING_WINDOW_UNITS - w->count;
  uint32_t want = w->grow < room ? w->grow : room;
  
  w->count += utf16_decode_units(w->string->bytes, (size_t)w->string->len, &w->end_byte, w->units + w->count, want);
  w->grow = w->grow * WINDOW_GROWTH < ANT_STRING_WINDOW_UNITS ? w->grow * WINDOW_GROWTH : ANT_STRING_WINDOW_UNITS;
}

static void window_open(ant_string_window_t *w, uint32_t start, uint32_t units) {
  size_t byte, found;
  w->count = 0;
  
  if (!w->units && !(w->units = malloc(ANT_STRING_WINDOW_UNITS * sizeof(*w->units)))) return;
  if (!utf16_seek_units(w->string->bytes, (size_t)w->string->len, start, &byte, &found)) return;
  
  w->start = (uint32_t)found;
  w->end_byte = byte;
  w->grow = units;
  window_extend(w);
}

static void window_move(ant_string_window_t *w, uint32_t index) {
  if (w->count && index == w->start + w->count) {
    if (w->count + 1 < ANT_STRING_WINDOW_UNITS) window_extend(w);
    else window_open(w, index, w->grow);
  } else if (w->count && index + 1 == w->start) {
    uint32_t units = w->grow < ANT_STRING_WINDOW_UNITS ? w->grow : ANT_STRING_WINDOW_UNITS - 1;
    window_open(w, index + 1 > units ? index + 1 - units : 0, units);
  }
  else if (!w->count && index < WINDOW_FIRST_UNITS) window_open(w, 0, WINDOW_FIRST_UNITS);
  else if (index == w->last + 1) window_open(w, w->last, WINDOW_FIRST_UNITS);
  else if (index + 1 == w->last) window_open(w, index, WINDOW_FIRST_UNITS);
}

static ant_string_window_t *window_claim(ant_t *js, ant_string_window_t *ways, const ant_flat_string_t *flat) {
  uint32_t way = ways[0].count == ways[1].count ? js->string_window_turn++ & 1 : ways[1].count < ways[0].count;
  ant_string_window_t *w = &ways[way];
  
  w->string = flat;
  w->count = 0;
  w->last = WINDOW_NOT_READ;
  
  return w;
}

uint32_t ant_string_window_read(ant_t *js, const ant_flat_string_t *flat, uint32_t index) {
  static_assert(ANT_STRING_WINDOW_WAYS == 2);
  ant_string_window_t *ways = js->string_windows[ant_string_window_set_of(flat)].ways;
  ant_string_window_t *w = ways[0].string == flat ? &ways[0] : ways[1].string == flat ? &ways[1] : window_claim(js, ways, flat);
  
  if (index - w->start >= w->count) window_move(w, index);
  if (index - w->start < w->count) return w->units[index - w->start];
  
  w->last = index;
  return utf16_code_unit_at(flat->bytes, (size_t)flat->len, index);
}

void ant_string_windows_clear(ant_t *js) {
  for (uint32_t set = 0; set < ANT_STRING_WINDOW_SETS; set++)
    for (uint32_t way = 0; way < ANT_STRING_WINDOW_WAYS; way++) {
      ant_string_window_t *w = &js->string_windows[set].ways[way];
      w->string = NULL;
      w->count = 0;
    }
}

void ant_string_windows_destroy(ant_t *js) {
  for (uint32_t set = 0; set < ANT_STRING_WINDOW_SETS; set++)
    for (uint32_t way = 0; way < ANT_STRING_WINDOW_WAYS; way++) free(js->string_windows[set].ways[way].units);
}
