#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PROFILE_DIR="$ROOT/meson/pgo/profiles"
LOG_DIR="$ROOT/.cache/pgo-remote"

usage() {
  cat <<EOF
usage: $0 [options] [user@]host...

Trains a PGO profile on each host over ssh, from a fresh checkout in a
temporary directory there, and copies the resulting .profdata back into
meson/pgo/profiles/. Hosts run in parallel. Nothing is left on the host.

  --ref REF     commit to train (default: HEAD)
  --archive     send the tree from this machine instead of cloning origin
                (automatic when the commit is not on origin)
  --check       connect, check the toolchain and fetch the commit, then stop
  --keep        keep the remote directory afterwards
  ANT_PGO_HOSTS   hosts to use when none are given
EOF
}

REF=HEAD
ARCHIVE=0
CHECK=0
KEEP=0
HOSTS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --ref) REF="${2:?--ref needs a value}"; shift ;;
    --archive) ARCHIVE=1 ;;
    --check) CHECK=1 ;;
    --keep) KEEP=1 ;;
    --help|-h) usage; exit 0 ;;
    -*) echo "unknown arg: $1" >&2; exit 2 ;;
    *) HOSTS+=("$1") ;;
  esac
  shift
done
if [ ${#HOSTS[@]} -eq 0 ]; then
  read -r -a HOSTS <<< "${ANT_PGO_HOSTS:-}"
fi
if [ ${#HOSTS[@]} -eq 0 ]; then
  usage >&2
  exit 2
fi

SHA="$(git -C "$ROOT" rev-parse --verify "$REF^{commit}")"
URL="$(git -C "$ROOT" remote get-url origin)"
if [ "$ARCHIVE" -eq 0 ] && ! git -C "$ROOT" branch -r --contains "$SHA" 2>/dev/null | grep -q 'origin/'; then
  echo "note: $SHA is not on origin, sending the tree from this machine"
  ARCHIVE=1
fi
if [ "$REF" = HEAD ] && [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no)" ]; then
  echo "note: uncommitted changes are not part of the trained tree"
fi

CTL_DIR="$(mktemp -d /tmp/antpgo.XXXXXX)"
SSH=(ssh
  -o BatchMode=yes
  -o ConnectTimeout=15
  -o ServerAliveInterval=30
  -o StrictHostKeyChecking=accept-new
  -o ControlMaster=auto
  -o ControlPersist=60
  -o "ControlPath=$CTL_DIR/%C")

WORK_NAME="ant-pgo.$(date +%s).$$"
STARTED=0
FINISHED=0
pids=()
cleanup() {
  local host
  trap '' INT TERM
  local pid
  for pid in ${pids[@]+"${pids[@]}"}; do
    kill -- "-$pid" 2>/dev/null || true
  done
  for host in "${HOSTS[@]}"; do
    [ "$FINISHED" -eq 1 ] || "${SSH[@]}" -O exit "$host" >/dev/null 2>&1 || true
    if [ "$STARTED" -eq 1 ] && [ "$KEEP" -eq 0 ]; then
      "${SSH[@]}" "$host" "rm -rf \"\${TMPDIR:-/tmp}/$WORK_NAME\"" >/dev/null 2>&1 || true
    fi
    "${SSH[@]}" -O exit "$host" >/dev/null 2>&1 || true
  done
  rm -rf "$CTL_DIR"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

read -r -d '' REMOTE_SCRIPT <<'EOF' || true
set -euo pipefail
cd "$ANT_PGO_WORK"
if [ "$ANT_PGO_KEEP" -eq 0 ]; then
  trap 'rc=$?; [ "$rc" -eq 0 ] || { cd /; rm -rf "$ANT_PGO_WORK"; }' EXIT
fi

if [ -n "${SHELL:-}" ]; then
  login_path="$("$SHELL" -lic 'printf "\n%s" "$PATH"' 2>/dev/null </dev/null | tail -n 1 || true)"
  [ -z "$login_path" ] || PATH="$login_path"
fi
export CC="${CC:-clang}" CXX="${CXX:-clang++}"

missing=""
for tool in git meson ninja clang llvm-profdata node npm cargo curl perl; do
  command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
done
if [ -n "$missing" ]; then
  echo "error: missing tools:$missing" >&2
  exit 1
fi

if [ ! -f meson.build ]; then
  git init -q .
  git fetch -q --depth 1 "$ANT_PGO_URL" "$ANT_PGO_SHA"
  git checkout -q FETCH_HEAD
fi
echo "$(uname -sm), $(clang --version | head -n 1), tree $ANT_PGO_SHA in $ANT_PGO_WORK"
[ "$ANT_PGO_CHECK" -eq 0 ] || exit 0

touch .pgo-start
if grep -q -- '--train-only' meson/pgo/build.sh; then
  bash meson/pgo/build.sh --train-only
else
  bash meson/pgo/build.sh
fi
profile="$(find meson/pgo/profiles -name '*.profdata' -newer .pgo-start | head -n 1)"
if [ -z "$profile" ]; then
  echo "error: training wrote no profile" >&2
  exit 1
fi
basename "$profile" > .pgo-profile
EOF

quote() {
  printf '%q' "$1"
}

run_host() {
  local host="$1" work name tmp
  work="$("${SSH[@]}" "$host" 'find "${TMPDIR:-/tmp}" -maxdepth 1 -name "ant-pgo.*" -mmin +1440 -exec rm -rf {} + 2>/dev/null; d="${TMPDIR:-/tmp}/'"$WORK_NAME"'"; mkdir "$d" && echo "$d"')"
  if [ "$ARCHIVE" -eq 1 ]; then
    git -C "$ROOT" archive "$SHA" | "${SSH[@]}" "$host" "tar -x -C $(quote "$work")"
  fi
  "${SSH[@]}" "$host" "ANT_PGO_WORK=$(quote "$work") ANT_PGO_URL=$(quote "$URL") ANT_PGO_SHA=$SHA ANT_PGO_KEEP=$KEEP ANT_PGO_CHECK=$CHECK bash -s" <<< "$REMOTE_SCRIPT"
  if [ "$CHECK" -eq 0 ]; then
    name="$("${SSH[@]}" "$host" "cat $(quote "$work/.pgo-profile")")"
    tmp="$PROFILE_DIR/.$name.$$"
    "${SSH[@]}" "$host" "cat $(quote "$work/meson/pgo/profiles/$name")" > "$tmp"
    mv "$tmp" "$PROFILE_DIR/$name"
    echo "copied $name ($(wc -c < "$PROFILE_DIR/$name" | tr -d ' ') bytes)"
  fi
  [ "$KEEP" -eq 0 ] || echo "kept $work"
}

label_of() {
  local label="${1#*@}"
  echo "${label%%.*}"
}

mkdir -p "$LOG_DIR" "$PROFILE_DIR"
STARTED=1
set -m
for host in "${HOSTS[@]}"; do
  label="$(label_of "$host")"
  (
    set -o pipefail
    run_host "$host" 2>&1 | while IFS= read -r line; do
      printf '[%s] %s\n' "$label" "$line"
    done | tee "$LOG_DIR/$label.log"
  ) &
  pids+=($!)
done

failed=0
for i in "${!HOSTS[@]}"; do
  if wait "${pids[$i]}"; then
    echo "==> $(label_of "${HOSTS[$i]}"): ok"
  else
    echo "==> $(label_of "${HOSTS[$i]}"): FAILED (log: $LOG_DIR/$(label_of "${HOSTS[$i]}").log)"
    failed=1
  fi
done
FINISHED=1
exit "$failed"
