#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <crprintf.h>

#include "common.h"
#include "cli/commands.h"
#include "cli/completions.h"
#include "cli/pkg.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

typedef enum {
  KIND_STR,
  KIND_STRS,
  KIND_LIT,
  KIND_FILE,
  KIND_INT,
  KIND_GLOBAL,
} flag_kind_t;

typedef enum {
  #define CLI_FLAG(id, kind, shortopts, longopts, datatype, glossary) FLAG_##id,
  #include "cli/flags.h"
  #define CLI_GLOBAL_FLAG(id, shortopts, longopts, datatype, glossary) FLAG_##id,
  #include "cli/global_flags.h"
  FLAG_COUNT,
} flag_id_t;

typedef struct {
  flag_kind_t kind;
  const char *shortopts;
  const char *longopts;
  const char *datatype;
  const char *glossary;
} flag_t;

static const flag_t flags[FLAG_COUNT] = {
  #define CLI_FLAG(id, kind, shortopts, longopts, datatype, glossary) [FLAG_##id] = { KIND_##kind, shortopts, longopts, datatype, glossary },
  #include "cli/flags.h"
  #define CLI_GLOBAL_FLAG(id, shortopts, longopts, datatype, glossary) [FLAG_##id] = { KIND_GLOBAL, shortopts, longopts, datatype, glossary },
  #include "cli/global_flags.h"
};

static const char *const flag_choices[FLAG_COUNT][3] = {
  [FLAG_INPUT_TYPE] = { "commonjs", "module" },
};

static const bool flag_paths[FLAG_COUNT] = {
  [FLAG_PRELOAD] = true,
  [FLAG_LOCALSTORAGE_FILE] = true,
};

typedef struct {
  const char *name;
  void (*emit)(FILE *out);
} shell_t;

static void emit_zsh(FILE *out);
static void emit_bash(FILE *out);
static void emit_fish(FILE *out);

static const shell_t shells[] = {
  { "zsh", emit_zsh },
  { "bash", emit_bash },
  { "fish", emit_fish },
};

static void put_escaped(FILE *out, const char *text, const char *escaped, const char *quote) {
  for (const char *p = text; *p; p++) {
    if (*p == '\'') fputs(quote, out);
    else {
      if (strchr(escaped, *p)) fputc('\\', out);
      fputc(*p, out);
    }
  }
}

static void put_posix(FILE *out, const char *text, const char *escaped) {
  put_escaped(out, text, escaped, "'\\''");
}

static void put_fish(FILE *out, const char *text) {
  put_escaped(out, text, "\\", "\\'");
}

static void put_label(FILE *out, const char *datatype) {
  for (const char *p = datatype; *p; p++) if (*p != '<' && *p != '>') fputc(*p, out);
}

static void put_shell_names(FILE *out, const char *separator) {
  for (size_t i = 0; i < countof(shells); i++) fprintf(out, "%s%s", i ? separator : "", shells[i].name);
}

static void zsh_flag(FILE *out, flag_id_t id) {
  const flag_t *flag = &flags[id];
  bool valued = flag->datatype != NULL;
  const char *assign = !valued ? "" : flag->kind == KIND_GLOBAL ? "=-" : "=";

  const char *repeat = flag->kind == KIND_STRS ? "*" : "";

  fputs("    ", out);
  if (!flag->shortopts) fprintf(out, "'%s--%s%s", repeat, flag->longopts, assign);
  else {
    if (*repeat) fputs("'*'", out);
    else fprintf(out, "'(-%c --%s)'", flag->shortopts[0], flag->longopts);
    fprintf(out, "{-%c%s,--%s%s}'", flag->shortopts[0], valued ? "+" : "", flag->longopts, assign);
  }

  fputs("[", out);
  put_posix(out, flag->glossary, "[]\\");
  fputc(']', out);

  if (valued) {
    fputc(':', out);
    put_label(out, flag->datatype);
    fputc(':', out);

    if (flag_choices[id][0]) {
      fputc('(', out);
      for (int i = 0; flag_choices[id][i]; i++) fprintf(out, "%s%s", i ? " " : "", flag_choices[id][i]);
      fputc(')', out);
    }
    else if (flag_paths[id]) fputs("_files", out);
    else fputc(' ', out);
  }

  fputs("' \\\n", out);
}

static void emit_zsh(FILE *out) {
  const char *name, *desc;

  fputs(
    "#compdef ant\n"
    "\n"
    "_ant_scripts() {\n"
    "  local -a scripts\n"
    "  scripts=(\"${(@f)$(command ant completions --scripts 2>/dev/null)}\")\n"
    "  scripts=(${scripts:#})\n"
    "  (( $#scripts )) || return 1\n"
    "  _wanted scripts expl 'package script' compadd -a scripts\n"
    "}\n"
    "\n"
    "_ant_commands() {\n"
    "  local -a commands\n"
    "  commands=(\n",
    out
  );

  for (int i = 0; ant_cli_subcommand_at(i, &name, &desc); i++) {
    fprintf(out, "    '%s:", name);
    put_posix(out, desc, "");
    fputs("'\n", out);
  }

  fputs(
    "  )\n"
    "  _describe -t commands 'command' commands\n"
    "}\n"
    "\n"
    "_ant() {\n"
    "  local curcontext=\"$curcontext\" state line ret=1\n"
    "  typeset -A opt_args\n"
    "\n"
    "  _arguments -C -s -A '-*' \\\n",
    out
  );

  for (int id = 0; id < FLAG_COUNT; id++) if (flags[id].glossary) zsh_flag(out, id);

  fputs(
    "    '1: :->entry' \\\n"
    "    '*:: :->rest' && ret=0\n"
    "\n"
    "  case $state in\n"
    "    entry)\n"
    "      _ant_commands && ret=0\n"
    "      _ant_scripts && ret=0\n"
    "      _files && ret=0\n"
    "      ;;\n"
    "    rest)\n"
    "      case $words[1] in\n"
    "        run)\n"
    "          (( CURRENT == 2 )) && _ant_scripts && ret=0\n"
    "          ;;\n"
    "        cache)\n"
    "          (( CURRENT == 2 )) && _values 'action' info prune && ret=0\n"
    "          ;;\n"
    "        completions)\n"
    "          (( CURRENT == 2 )) && _values 'shell' ",
    out
  );

  put_shell_names(out, " ");

  fputs(
    " && ret=0\n"
    "          ;;\n"
    "        upgrade)\n"
    "          _arguments \\\n"
    "            '--canary[install the latest canary build]' \\\n"
    "            '--stable[install the latest stable release]' \\\n"
    "            '(-h --help)'{-h,--help}'[display help and exit]' && ret=0\n"
    "          ;;\n"
    "        *)\n"
    "          _default && ret=0\n"
    "          ;;\n"
    "      esac\n"
    "      ;;\n"
    "  esac\n"
    "\n"
    "  return ret\n"
    "}\n"
    "\n"
    "if [[ $funcstack[1] == _ant ]]; then\n"
    "  _ant \"$@\"\n"
    "elif (( $+functions[compdef] )); then\n"
    "  compdef _ant ant\n"
    "fi\n",
    out
  );
}

static void emit_bash(FILE *out) {
  const char *name, *desc;
  const char *separator = "";

  fputs(
    "_ant_scripts() {\n"
    "  local name\n"
    "  while IFS= read -r name; do\n"
    "    [[ \"$name\" == \"$1\"* ]] && COMPREPLY+=(\"$name\")\n"
    "  done < <(command ant completions --scripts 2>/dev/null)\n"
    "}\n"
    "\n"
    "_ant_trim_colon() {\n"
    "  [[ \"$1\" == *:* && \"$COMP_WORDBREAKS\" == *:* && ${#COMPREPLY[@]} -gt 0 ]] || return 0\n"
    "  local prefix=\"${1%\"${1##*:}\"}\"\n"
    "  COMPREPLY=(\"${COMPREPLY[@]#\"$prefix\"}\")\n"
    "}\n"
    "\n"
    "_ant() {\n"
    "  local line=\"${COMP_LINE:0:COMP_POINT}\" cur=\"\" command=\"\" value_of=\"\" at=0 count i\n"
    "  local -a words\n"
    "  COMPREPLY=()\n"
    "\n"
    "  read -ra words <<< \"$line\"\n"
    "  count=${#words[@]}\n"
    "  if [[ \"$line\" != *[[:space:]] ]]; then\n"
    "    count=$((count - 1))\n"
    "    cur=\"${words[count]}\"\n"
    "  fi\n"
    "\n"
    "  for ((i = 1; i < count; i++)); do\n"
    "    case \"${words[i]}\" in\n"
    "      ",
    out
  );

  for (int id = 0; id < FLAG_COUNT; id++) {
    const flag_t *flag = &flags[id];
    if (!flag->datatype || flag->kind == KIND_GLOBAL) continue;
    fprintf(out, "%s--%s", separator, flag->longopts);
    separator = "|";
    if (flag->shortopts) fprintf(out, "%s-%c", separator, flag->shortopts[0]);
  }

  fputs(
    ")\n"
    "        (( i == count - 1 )) && value_of=\"${words[i]}\"\n"
    "        i=$((i + 1))\n"
    "        ;;\n"
    "      -*) ;;\n"
    "      *)\n"
    "        command=\"${words[i]}\"\n"
    "        at=$i\n"
    "        break\n"
    "        ;;\n"
    "    esac\n"
    "  done\n"
    "\n"
    "  local IFS=$'\\n'\n"
    "\n"
    "  if [[ -n \"$value_of\" ]]; then\n"
    "    case \"$value_of\" in\n",
    out
  );

  for (int id = 0; id < FLAG_COUNT; id++) {
    if (!flag_choices[id][0]) continue;
    fprintf(out, "      --%s) COMPREPLY=($(compgen -W $'", flags[id].longopts);
    for (int i = 0; flag_choices[id][i]; i++) fprintf(out, "%s%s", i ? "\\n" : "", flag_choices[id][i]);
    fputs("' -- \"$cur\")) ;;\n", out);
  }

  fputs(
    "    esac\n"
    "    return\n"
    "  fi\n"
    "\n"
    "  if [[ -z \"$command\" && \"$cur\" == -* ]]; then\n"
    "    COMPREPLY=($(compgen -W $'",
    out
  );

  separator = "";
  for (int id = 0; id < FLAG_COUNT; id++) {
    const flag_t *flag = &flags[id];
    if (!flag->glossary) continue;
    fprintf(out, "%s--%s", separator, flag->longopts);
    separator = "\\n";
    if (flag->shortopts) fprintf(out, "%s-%c", separator, flag->shortopts[0]);
  }

  fputs(
    "' -- \"$cur\"))\n"
    "    return\n"
    "  fi\n"
    "\n"
    "  if [[ -z \"$command\" ]]; then\n"
    "    COMPREPLY=($(compgen -W $'",
    out
  );

  for (int i = 0; ant_cli_subcommand_at(i, &name, &desc); i++) fprintf(out, "%s%s", i ? "\\n" : "", name);

  fputs(
    "' -- \"$cur\"))\n"
    "    _ant_scripts \"$cur\"\n"
    "    COMPREPLY+=($(compgen -f -- \"$cur\"))\n"
    "    compopt -o filenames 2>/dev/null\n"
    "    _ant_trim_colon \"$cur\"\n"
    "    return\n"
    "  fi\n"
    "\n"
    "  case \"$command\" in\n"
    "    run)\n"
    "      if (( at == count - 1 )); then\n"
    "        _ant_scripts \"$cur\"\n"
    "        _ant_trim_colon \"$cur\"\n"
    "      fi\n"
    "      ;;\n"
    "    cache)\n"
    "      (( at == count - 1 )) && COMPREPLY=($(compgen -W $'info\\nprune' -- \"$cur\"))\n"
    "      ;;\n"
    "    completions)\n"
    "      (( at == count - 1 )) && COMPREPLY=($(compgen -W $'",
    out
  );

  put_shell_names(out, "\\n");

  fputs(
    "' -- \"$cur\"))\n"
    "      ;;\n"
    "    upgrade)\n"
    "      [[ \"$cur\" == -* ]] && COMPREPLY=($(compgen -W $'--canary\\n--stable\\n--help' -- \"$cur\"))\n"
    "      ;;\n"
    "  esac\n"
    "  return 0\n"
    "}\n"
    "\n"
    "complete -o bashdefault -o default -F _ant ant\n",
    out
  );
}

static void fish_flag(FILE *out, flag_id_t id) {
  const flag_t *flag = &flags[id];

  fputs("complete -c ant -n __ant_needs_command", out);
  if (flag->shortopts) fprintf(out, " -s %c", flag->shortopts[0]);
  fprintf(out, " -l %s", flag->longopts);

  if (flag_choices[id][0]) {
    fputs(" -x -a '", out);
    for (int i = 0; flag_choices[id][i]; i++) fprintf(out, "%s%s", i ? " " : "", flag_choices[id][i]);
    fputc('\'', out);
  }
  else if (flag_paths[id]) fputs(" -r -F", out);
  else if (flag->datatype) fputs(" -x", out);

  fputs(" -d '", out);
  put_fish(out, flag->glossary);
  fputs("'\n", out);
}

static void emit_fish(FILE *out) {
  const char *name, *desc;

  fputs(
    "complete -c ant -e\n"
    "\n"
    "function __ant_words\n"
    "    set -l tokens (commandline -opc)\n"
    "    set -e tokens[1]\n"
    "    while set -q tokens[1]; and string match -q -- '-*' $tokens[1]\n"
    "        set -e tokens[1]\n"
    "    end\n"
    "    for token in $tokens\n"
    "        echo $token\n"
    "    end\n"
    "end\n"
    "\n"
    "function __ant_needs_command\n"
    "    test (count (__ant_words)) -eq 0\n"
    "end\n"
    "\n"
    "function __ant_using_command\n"
    "    set -l words (__ant_words)\n"
    "    test (count $words) -ge 1; and test \"$words[1]\" = \"$argv[1]\"\n"
    "end\n"
    "\n"
    "function __ant_first_argument\n"
    "    set -l words (__ant_words)\n"
    "    test (count $words) -eq 1; and test \"$words[1]\" = \"$argv[1]\"\n"
    "end\n"
    "\n"
    "function __ant_scripts\n"
    "    command ant completions --scripts 2>/dev/null\n"
    "end\n"
    "\n",
    out
  );

  for (int i = 0; ant_cli_subcommand_at(i, &name, &desc); i++) {
    fprintf(out, "complete -c ant -n __ant_needs_command -a %s -d '", name);
    put_fish(out, desc);
    fputs("'\n", out);
  }

  fputs("complete -c ant -n __ant_needs_command -a '(__ant_scripts)' -d 'package script'\n", out);
  for (int id = 0; id < FLAG_COUNT; id++) if (flags[id].glossary) fish_flag(out, id);

  fputs(
    "complete -c ant -n '__ant_first_argument run' -f -a '(__ant_scripts)' -d 'package script'\n"
    "complete -c ant -n '__ant_first_argument cache' -f -a 'info prune'\n"
    "complete -c ant -n '__ant_first_argument completions' -f -a '",
    out
  );

  put_shell_names(out, " ");

  fputs(
    "'\n"
    "complete -c ant -n '__ant_using_command upgrade' -f -l canary -d 'install the latest canary build'\n"
    "complete -c ant -n '__ant_using_command upgrade' -f -l stable -d 'install the latest stable release'\n"
    "complete -c ant -n '__ant_using_command upgrade' -f -s h -l help -d 'display help and exit'\n",
    out
  );
}

static void print_usage(FILE *out) {
  crfprintf(out, "<bold>Usage:</> ant completions <<shell>>\n\n");
  crfprintf(out, "Print a completion script for zsh, bash or fish.\n\n");
  crfprintf(out, "  <pad=6><cyan>zsh</></pad> ant completions zsh >> ~/.zfunc/_ant <dim>(any directory in $fpath)</>\n");
  crfprintf(out, "  <pad=6><cyan>bash</></pad> eval \"$(ant completions bash)\" <dim>(in ~/.bashrc)</>\n");
  crfprintf(out, "  <pad=6><cyan>fish</></pad> ant completions fish >> ~/.config/fish/completions/ant.fish\n");
}

int ant_cmd_completions(int argc, char **argv) {
  const char *arg = argc > 1 ? argv[1] : NULL;

  if (!arg || argc > 2) {
    print_usage(stderr);
    return EXIT_FAILURE;
  }

  if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
    print_usage(stdout);
    return EXIT_SUCCESS;
  }

  if (strcmp(arg, "--scripts") == 0) {
    pkg_print_scripts(stdout);
    return EXIT_SUCCESS;
  }

  for (size_t i = 0; i < countof(shells); i++) {
    if (strcmp(arg, shells[i].name) != 0) continue;
    shells[i].emit(stdout);
    return EXIT_SUCCESS;
  }

  crfprintf(stderr, "{error}: <bold>Unknown shell <cyan>%s</>\n\n", arg);
  print_usage(stderr);
  return EXIT_FAILURE;
}

#pragma clang attribute pop
