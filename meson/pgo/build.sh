#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

PGO_DIR="$ROOT/meson/pgo"
PROFILE_DIR="$PGO_DIR/profiles"
BUILD_DIR="$ROOT/build"
RAW_DIR="$BUILD_DIR/pgo-raw"
RAW_DEFAULT_DIR="$RAW_DIR/default"
RAW_JITLESS_DIR="$RAW_DIR/jitless"
DEFAULT_TIER_WEIGHT="${ANT_PGO_DEFAULT_TIER_WEIGHT:-16}"

case "$(uname -s)" in
  Darwin) PLATFORM=darwin ;;
  Linux)
    libc_version="$(ldd --version 2>&1 || true)"
    if grep -qi 'musl' <<< "$libc_version"; then
      PLATFORM=linux-musl
    elif grep -Eqi 'glibc|gnu libc' <<< "$libc_version"; then
      PLATFORM=linux-glibc
    else
      echo "error: unable to identify Linux libc from ldd --version" >&2
      exit 1
    fi
    ;;
  *) echo "error: unsupported OS $(uname -s)" >&2; exit 1 ;;
esac
case "$(uname -m)" in
  arm64|aarch64) CPU=aarch64 ;;
  x86_64|amd64)  CPU=x86_64 ;;
  *) echo "error: unsupported arch $(uname -m)" >&2; exit 1 ;;
esac
PROFDATA="$PROFILE_DIR/ant-$PLATFORM-$CPU.profdata"
source "$PGO_DIR/flags.sh"

LLVM_PROFDATA=""
for cand in \
  "$(command -v llvm-profdata 2>/dev/null || true)" \
  /Library/Developer/CommandLineTools/usr/bin/llvm-profdata \
  /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/llvm-profdata
do
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    LLVM_PROFDATA="$cand"
    break
  fi
done
if [ -z "$LLVM_PROFDATA" ]; then
  echo "error: llvm-profdata not found" >&2
  exit 1
fi

remove_build_dir() {
  [ -e "$BUILD_DIR" ] || return 0
  local stale="$ROOT/.cache/pgo-stale-build.$$"
  mkdir -p "$ROOT/.cache"
  rm -rf "$stale"
  mv "$BUILD_DIR" "$stale"
  rm -rf "$stale"
}

SKIP_TRAIN=0
TRAIN_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --skip-train) SKIP_TRAIN=1 ;;
    --train-only) TRAIN_ONLY=1 ;;
    --help|-h)
      echo "usage: $0 [--skip-train | --train-only]"
      echo "  --skip-train     reuse the existing merged .profdata"
      echo "  --train-only     stop after writing the merged .profdata, without the final build"
      echo "  ANT_PGO_DEFAULT_TIER_WEIGHT=N   weight of the default-tier profile against the --jitless one (default 16)"
      exit 0
      ;;
    *) echo "unknown arg: $arg" >&2; exit 2 ;;
  esac
done

if [ "$SKIP_TRAIN" -eq 1 ] && [ "$TRAIN_ONLY" -eq 1 ]; then
  echo "error: --skip-train and --train-only cannot be combined" >&2
  exit 2
fi

if [ "$SKIP_TRAIN" -eq 0 ]; then
  echo "==> [1/3] Configuring instrumented build at $BUILD_DIR"
  remove_build_dir
  mkdir -p "$PROFILE_DIR"
  (cd "$ROOT" && meson subprojects download >/dev/null 2>&1 || true)
  meson setup "$BUILD_DIR" \
    --buildtype=release \
    -Dpgo=disabled \
    "-Dpgo_generate_dir=$RAW_DIR" \
    -Db_lto=false \
    -Dstrip=false \
    "-Dc_args=$ANT_PGO_FLAGS" \
    "-Dcpp_args=$ANT_PGO_FLAGS"
  meson compile -C "$BUILD_DIR"

  echo "==> [2/3] Training (writes profraw to $RAW_DIR)"
  mkdir -p "$RAW_DEFAULT_DIR" "$RAW_JITLESS_DIR"
  # no %c (continuous mode) here: it would keep profiles of killed processes
  # valid, but the runtime drops value profiling (indirect-call targets, memop
  # sizes) in continuous mode, which costs the VM dispatch its call promotion.
  # Truncated profiles from killed children are tolerated at merge instead.
  export LLVM_PROFILE_FILE="$RAW_DEFAULT_DIR/profile-%p-%m.profraw"

  now_ms() {
    perl -MTime::HiRes=time -e 'printf "%d", time()*1000' 2>/dev/null || echo $(( $(date +%s) * 1000 ))
  }
  fmt_secs() {
    awk "BEGIN{printf \"%.1fs\", $1/1000}"
  }
  check_new_profraws() {
    local f
    for f in "$RAW_DEFAULT_DIR"/*.profraw "$RAW_JITLESS_DIR"/*.profraw; do
      [ -e "$f" ] || continue
      grep -qxF "$f" "$RAW_DIR/.checked" 2>/dev/null && continue
      echo "$f" >> "$RAW_DIR/.checked"
      if ! "$LLVM_PROFDATA" show "$f" >/dev/null 2>&1; then
        echo "      [!] corrupt profile from $1: $(basename "$f") ($(wc -c < "$f" | tr -d ' ') bytes)"
        mkdir -p /tmp/ant-pgo-corrupt && cp "$f" /tmp/ant-pgo-corrupt/ 2>/dev/null || true
      fi
    done
  }

  if [ -f "$ROOT/examples/spec/run.js" ]; then
    start=$(now_ms)
    "$BUILD_DIR/ant" "$ROOT/examples/spec/run.js" --all >/dev/null 2>&1 || true
    echo "    - spec suite ($(fmt_secs $(( $(now_ms) - start ))))"
    check_new_profraws "spec suite"
  fi

  train_benches() {
    while IFS= read -r -d '' bench; do
      start=$(now_ms)
      rc=0
      timeout 60s "$BUILD_DIR/ant" "$@" "$bench" >/dev/null 2>&1 || rc=$?
      elapsed=$(fmt_secs $(( $(now_ms) - start )))
      note=""
      if [ "$rc" -eq 124 ]; then
        note="  [TIMEOUT — killed, no profile data from this run]"
      elif [ "$rc" -ne 0 ]; then
        note="  [exit $rc]"
      fi
      printf '      %-40s %8s%s\n' "$(basename "$bench")" "$elapsed" "$note"
      check_new_profraws "$(basename "$bench") $*"
    done < <(find "$ROOT/tests" -maxdepth 2 -type f \( -name 'bench_*.js' -o -name 'bench_*.cjs' -o -name 'bench_*.mjs' \) ! -name 'bench_server.*' -print0)
  }

  echo "    - bench files in tests/"
  train_benches

  if [ -f "$PGO_DIR/train_compile.cjs" ]; then
    start=$(now_ms)
    rc=0
    "$BUILD_DIR/ant" "$PGO_DIR/train_compile.cjs" >/dev/null 2>&1 || rc=$?
    note=""
    if [ "$rc" -ne 0 ]; then note="  [exit $rc]"; fi
    echo "    - compile corpus ($(fmt_secs $(( $(now_ms) - start ))))$note"
    check_new_profraws "compile corpus"
  fi

  if [ -f "$PGO_DIR/train_server.js" ] && command -v curl >/dev/null 2>&1; then
    SERVER_PORT=34117
    start=$(now_ms)
    "$BUILD_DIR/ant" "$PGO_DIR/train_server.js" >/dev/null 2>&1 &
    SERVER_PID=$!
    ready=0
    for _ in $(seq 1 100); do
      if curl -sf --max-time 2 -o /dev/null "http://127.0.0.1:$SERVER_PORT/"; then ready=1; break; fi
      kill -0 "$SERVER_PID" 2>/dev/null || break
      sleep 0.1
    done
    if [ "$ready" -eq 1 ]; then
      if command -v oha >/dev/null 2>&1; then
        req_label="50000 requests via oha"
        oha -n 50000 --no-tui -H "Accept-Encoding: identity" "http://127.0.0.1:$SERVER_PORT/hot" >/dev/null 2>&1 || true
      else
        req_label="8000 requests via curl"
        curl_pids=()
        for _ in 1 2 3 4; do
          curl -s --max-time 60 -o /dev/null "http://127.0.0.1:$SERVER_PORT/hot/[1-2000]" &
          curl_pids+=($!)
        done
        wait "${curl_pids[@]}" 2>/dev/null || true
      fi
      curl -s --max-time 5 -o /dev/null "http://127.0.0.1:$SERVER_PORT/quit" || true
      for _ in $(seq 1 50); do
        kill -0 "$SERVER_PID" 2>/dev/null || break
        sleep 0.1
      done
      note=""
      if kill -0 "$SERVER_PID" 2>/dev/null; then
        note="  [did not exit on /quit — killed, no profile data from this run]"
        kill -9 "$SERVER_PID" 2>/dev/null || true
      fi
      wait "$SERVER_PID" 2>/dev/null || true
      printf '      %-40s %8s  [%s]%s\n' "bench_server.js" "$(fmt_secs $(( $(now_ms) - start )))" "$req_label" "$note"
      check_new_profraws "bench_server.js"
    else
      kill -9 "$SERVER_PID" 2>/dev/null || true
      wait "$SERVER_PID" 2>/dev/null || true
      printf '      %-40s %8s  [server never became ready — skipped]\n' "bench_server.js" "$(fmt_secs $(( $(now_ms) - start )))"
    fi
  fi

  echo "    - bench files in tests/ (--jitless)"
  export LLVM_PROFILE_FILE="$RAW_JITLESS_DIR/profile-%p-%m.profraw"
  train_benches --jitless
  unset LLVM_PROFILE_FILE

  echo "==> Merging profiles -> $PROFDATA (default tier x$DEFAULT_TIER_WEIGHT, --jitless x1)"
  shopt -s nullglob
  raw_default=( "$RAW_DEFAULT_DIR"/*.profraw )
  raw_jitless=( "$RAW_JITLESS_DIR"/*.profraw )
  if [ ${#raw_default[@]} -eq 0 ] || [ ${#raw_jitless[@]} -eq 0 ]; then
    echo "error: a training pass produced no .profraw files; training crashed or wrote nothing" >&2
    exit 1
  fi
  "$LLVM_PROFDATA" merge --failure-mode=all -output="$RAW_DIR/default.profdata" "${raw_default[@]}"
  "$LLVM_PROFDATA" merge --failure-mode=all -output="$RAW_DIR/jitless.profdata" "${raw_jitless[@]}"
  "$LLVM_PROFDATA" merge -output="$PROFDATA" \
    "-weighted-input=$DEFAULT_TIER_WEIGHT,$RAW_DIR/default.profdata" \
    "-weighted-input=1,$RAW_DIR/jitless.profdata"
  echo "    $(ls -lh "$PROFDATA" | awk '{print $5}') of profile data"
else
  mkdir -p "$PROFILE_DIR"
  if [ ! -f "$PROFDATA" ]; then
    echo "error: --skip-train but $PROFDATA does not exist" >&2
    exit 1
  fi
  echo "==> Reusing existing profile $PROFDATA"
fi

if [ "$TRAIN_ONLY" -eq 1 ]; then
  echo
  echo "PGO training complete."
  echo "  profile: $PROFDATA"
  exit 0
fi

echo "==> [3/3] Final PGO build at $BUILD_DIR"
remove_build_dir
meson setup "$BUILD_DIR" \
  --buildtype=release \
  -Dpgo=enabled \
  -Db_lto=true \
  -Db_lto_mode=default \
  "-Dc_args=$ANT_PGO_FLAGS" \
  "-Dcpp_args=$ANT_PGO_FLAGS"
meson compile -C "$BUILD_DIR"

echo
echo "PGO build complete."
echo "  binary:  $BUILD_DIR/ant"
echo "  profile: $PROFDATA"
