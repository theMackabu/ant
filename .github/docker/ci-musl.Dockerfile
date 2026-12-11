# syntax=docker/dockerfile:1.7

FROM alpine:3.25

RUN apk add --no-cache                                  \
  bash build-base ca-certificates curl git tar xz zstd  \
  clang cmake lld llvm meson ninja pkgconf              \
  libunwind-dev libunwind-static linux-headers musl-dev \
  jq nodejs npm                                         \
  tzdata util-linux-dev util-linux-static
