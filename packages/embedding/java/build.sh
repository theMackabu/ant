#!/bin/sh
set -eu

root=$(cd "$(dirname "$0")" && pwd)
out="$root/build"
jar_file="$out/ant-embed.jar"
native="--enable-native-access=ALL-UNNAMED"

sources() {
  find "$1" -name '*.java' | sort
}

compile() {
  target=$1
  classpath=$2
  shift 2
  rm -rf "$target"
  mkdir -p "$target"
  if [ -n "$classpath" ]; then
    javac -Xlint:all -Werror --release 22 -encoding UTF-8 -cp "$classpath" -d "$target" "$@"
  else
    javac -Xlint:all -Werror --release 22 -encoding UTF-8 -d "$target" "$@"
  fi
}

build_library() {
  compile "$out/classes" "" $(sources "$root/src/main/java")
  printf 'Enable-Native-Access: ALL-UNNAMED\n' > "$out/manifest.txt"
  jar --create --file "$jar_file" --manifest "$out/manifest.txt" -C "$out/classes" .
}

build_example() {
  build_library
  compile "$out/example" "$jar_file" $(sources "$root/src/example/java")
}

build_tests() {
  build_library
  compile "$out/test" "$jar_file" $(sources "$root/src/test/java")
}

require_dist() {
  if [ -z "${ANT_EMBED_DIR:-}" ]; then
    echo "ANT_EMBED_DIR is not set; point it at the libant package directory" >&2
    exit 2
  fi
}

kotlin() {
  if kotlinc -version >/dev/null 2>&1; then
    kotlinc "$@"
  elif command -v mise >/dev/null 2>&1; then
    mise exec kotlin@latest -- kotlinc "$@"
  else
    echo "kotlinc was not found on PATH and mise is not available" >&2
    exit 2
  fi
}

command=${1:-build}
[ $# -gt 0 ] && shift

case "$command" in
  build)
    build_library
    echo "$jar_file"
    ;;
  example)
    require_dist
    build_example
    exec java "$native" -cp "$jar_file:$out/example" Example "$@"
    ;;
  test)
    require_dist
    build_tests
    exec java "$native" -cp "$jar_file:$out/test" dev.ant.embed.test.EmbedTest "$@"
    ;;
  kotlin-example)
    require_dist
    build_library
    rm -rf "$out/kotlin"
    mkdir -p "$out/kotlin"
    kotlin -cp "$jar_file" -include-runtime -d "$out/kotlin/example.jar" "$root/src/example/kotlin/Example.kt"
    exec java "$native" -cp "$jar_file:$out/kotlin/example.jar" ExampleKt "$@"
    ;;
  clean)
    rm -rf "$out"
    ;;
  *)
    echo "usage: build.sh [build|example|test|kotlin-example|clean]" >&2
    exit 2
    ;;
esac
