#!/usr/bin/env bash
set -euo pipefail

ZOO_REPOSITORY=https://github.com/ivankra/javascript-zoo.git
ZOO_REVISION=a17d4e0aabe52719fab1074f4b566d16d08a563c
TEST262_REPOSITORY=https://github.com/tc39/test262.git
TEST262_REVISION=3655e7464de3d52643ecddd4b5f9f4f3e7f62398

if [ $# -lt 2 ]; then
  echo "usage: tools/test262/run.sh <ant-binary> <results.json> [test262.py arguments...]" >&2
  exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
binary=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
output=$(mkdir -p "$(dirname "$2")" && cd "$(dirname "$2")" && pwd)/$(basename "$2")
shift 2

work=${TEST262_WORK_DIR:-$here/../../.cache/test262}
mkdir -p "$work"
work=$(cd "$work" && pwd)

fetch() {
  local dir=$1 repository=$2 revision=$3
  if [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)" = "$revision" ]; then
    git -C "$dir" checkout --quiet --force "$revision"
    git -C "$dir" clean --quiet -fd
    return
  fi
  rm -rf "$dir"
  git init --quiet "$dir"
  git -C "$dir" fetch --quiet --depth 1 "$repository" "$revision"
  git -C "$dir" checkout --quiet --detach FETCH_HEAD
}

fetch "$work/javascript-zoo" "$ZOO_REPOSITORY" "$ZOO_REVISION"
fetch "$work/test262" "$TEST262_REPOSITORY" "$TEST262_REVISION"

git -C "$work/javascript-zoo" apply "$here/harness.patch"
mkdir -p "$work/javascript-zoo/engines/ant"
cp "$here/prelude.js" "$work/javascript-zoo/engines/ant/prelude.js"

if [ ! -x "$work/venv/bin/python" ]; then
  python3 -m venv "$work/venv"
  "$work/venv/bin/python" -m pip install --quiet PyYAML==6.0.4
fi

mkdir -p "$work/bin"
cp "$binary" "$work/bin/ant"

jobs=${TEST262_JOBS:-$(getconf _NPROCESSORS_ONLN)}
cd "$work/javascript-zoo"
"$work/venv/bin/python" conformance/test262.py \
  --test262-dir "$work/test262" --report-dirs -j "$jobs" -o "$output" "$@" "$work/bin/ant"
