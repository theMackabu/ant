#pragma once

#include "types.h"
#include "output.h"

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

extern bool io_no_color;
int io_forced_color(void);
int io_color_override(void);
bool io_should_color_fd(int fd);

typedef struct {
  uintptr_t *visited;
  int count;
  int capacity;
} inspect_visited_t;

#define C(color)  (io_no_color ? "" : (color))
#define C_RESET   C("\x1b[0m")
#define C_BOLD    C("\x1b[1m")
#define C_DIM     C("\x1b[2m")
#define C_GRAY    C("\x1b[90m")
#define C_UL      C("\x1b[4m")
#define C_UL_OFF  C("\x1b[24m")
#define C_GREEN   C("\x1b[32m")
#define C_YELLOW  C("\x1b[33m")
#define C_BLUE    C("\x1b[34m")
#define C_MAGENTA C("\x1b[35m")
#define C_CYAN    C("\x1b[36m")
#define C_WHITE   C("\x1b[37m")
#define C_RED     C("\x1b[31m")

__attribute__((cold, minsize)) void init_console_module(ant_t *js);
__attribute__((cold, minsize)) ant_value_t console_library(ant_t *js);

void print_value_colored(const char *str, FILE *stream);
void print_repl_value(ant_t *js, ant_value_t val, FILE *stream);
void io_set_sandbox_terminal(uint32_t capabilities);

bool print_uncaught_throw(ant_t *js);
bool io_print_error_header(ant_t *js, ant_output_stream_t *out, ant_value_t err, bool plain);
bool io_print_error_props(ant_t *js, ant_output_stream_t *out, ant_value_t err, bool plain);
bool io_print_error_stack(ant_t *js, ant_output_stream_t *out, ant_value_t err, ant_value_t stack, bool plain);

void inspect_object(
  ant_t *js, ant_value_t obj,
  FILE *stream, int depth, 
  inspect_visited_t *visited
);

void inspect_value(
  ant_t *js, ant_value_t val,
  FILE *stream, int depth,
  inspect_visited_t *visited
);

ant_value_t console_emit(ant_t *js, bool use_stderr, const char *prefix, ant_args_t);
ant_value_t console_emit_current(ant_t *js, ant_value_t call_this, bool use_stderr, const char *prefix, ant_args_t);
