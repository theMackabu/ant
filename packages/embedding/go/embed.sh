#!/bin/sh
set -eu

if [ -z "${ANT_EMBED_DIR:-}" ]; then
  echo "embed.sh: set ANT_EMBED_DIR to the libant package directory" >&2
  exit 2
fi
if [ "$#" -eq 0 ]; then
  echo "usage: embed.sh <command> [arguments]" >&2
  exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
dist=$(cd "$ANT_EMBED_DIR" && pwd)
archive="$dist/lib/libant.a"
manifest="$dist/lib/libant.json"

if [ ! -f "$archive" ]; then
  echo "embed.sh: $archive does not exist" >&2
  exit 2
fi

stamp=$(cksum < "$archive" | tr -c '0-9\n' '-')
shadow="$here/.build/$stamp"

if [ ! -d "$shadow" ]; then
  rm -rf "$here/.build"
  mkdir -p "$shadow"
fi

export PKG_CONFIG_PATH="$dist/lib/pkgconfig"
export CGO_LDFLAGS="${CGO_LDFLAGS:--O2 -g} -L$shadow"

if [ "$(uname -s)" = Darwin ]; then
  deployment=$(sed -n 's/.*"deployment": *"\([^"]*\)".*/\1/p' "$manifest" 2>/dev/null | head -n 1)
  if [ -n "$deployment" ]; then
    export MACOSX_DEPLOYMENT_TARGET="$deployment"
  fi
  if [ -n "${ANT_GO_CC:-}" ]; then
    export CC="$ANT_GO_CC"
  elif [ -x /usr/bin/clang ]; then
    export CC=/usr/bin/clang CXX=/usr/bin/clang++
  fi
fi

cd "$here"
exec "$@"
