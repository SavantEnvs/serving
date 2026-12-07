#!/usr/bin/env bash
#
# mayhem/build.sh — build TensorFlow Serving's HTTP front end (util/net_http: the
# libevent-based server, request parsing, gzip body decoding) without Bazel, plus
# its fuzz harnesses and upstream's own gtest suites for that code.
#
# net_http depends only on abseil, libevent and zlib (see its BUILD files), all
# taken from pinned apt packages, so this build is air-gapped and needs no
# TensorFlow. Upstream includes libevent as "libevent/include/event2/...", so
# build/inc/libevent/include is a symlink to the system include dir.
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${SRC:=/mayhem}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"
B="$SRC/mayhem/build"
NH=tensorflow_serving/util/net_http
mkdir -p "$B/inc/libevent" "$B/fuzz" "$B/test"
ln -sfn /usr/include "$B/inc/libevent/include"

# Abseil comes from the pinned static build in the image (mayhem/Dockerfile).
: "${ABSL_PREFIX:=/opt/toolchains/deps/abseil-20250814.1}"
ABSL_LIBS=$(PKG_CONFIG_PATH="$ABSL_PREFIX/lib/pkgconfig" pkg-config --static --libs absl_strings absl_synchronization absl_time absl_str_format)
EV_LIBS="-levent -levent_pthreads -lz"
CXXSTD="-std=c++17"
INCS="-I$SRC -I$B/inc -I$ABSL_PREFIX/include"

LIB_SRCS=(
  "$NH/compression/gzip_zlib.cc"
  "$NH/internal/net_logging.cc"
  "$NH/public/header_names.cc"
  "$NH/server/internal/evhttp_request.cc"
  "$NH/server/internal/evhttp_server.cc"
)

# compile <outdir> <flags...> -- <sources...>: one object per source, in parallel.
compile() {
  local out="$1"; shift
  local flags=()
  while [ "$1" != "--" ]; do flags+=("$1"); shift; done
  shift
  local pids=() p
  for s in "$@"; do
    $CXX $CXXSTD "${flags[@]}" $INCS -c "$s" -o "$out/$(echo "$s" | tr '/' '_').o" &
    pids+=("$!")
  done
  for p in "${pids[@]}"; do wait "$p"; done   # set -e: any failed compile fails the build
}

# 1) net_http with the sanitizers (the fuzzed code is instrumented).
FUZZ_FLAGS="$SANITIZER_FLAGS $DEBUG_FLAGS -O1 -fsanitize=fuzzer-no-link"
compile "$B/fuzz" $FUZZ_FLAGS -- "${LIB_SRCS[@]}"
FUZZ_OBJS=()
for s in "${LIB_SRCS[@]}"; do FUZZ_OBJS+=("$B/fuzz/$(echo "$s" | tr '/' '_').o"); done
$CXX $CXXSTD $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$B/fuzz/lsan_off.o"
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o "$B/fuzz/standalone_main.o"

# 2) Harnesses: libFuzzer binary + run-once standalone reproducer.
for h in gzip_zlib_fuzz evhttp_server_fuzz; do
  $CXX $CXXSTD $FUZZ_FLAGS $INCS -c "$SRC/mayhem/harnesses/$h.cc" -o "$B/fuzz/$h.o"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE "$B/fuzz/$h.o" "${FUZZ_OBJS[@]}" \
    "$B/fuzz/lsan_off.o" $ABSL_LIBS $EV_LIBS -lpthread -o "$SRC/$h"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS "$B/fuzz/standalone_main.o" "$B/fuzz/$h.o" "${FUZZ_OBJS[@]}" \
    "$B/fuzz/lsan_off.o" $ABSL_LIBS $EV_LIBS -lpthread -o "$SRC/$h-standalone"
done

# 3) Upstream's gtest suites for net_http, NORMAL flags (no sanitizers).
TEST_FLAGS="-O1 $COVERAGE_FLAGS"
TEST_SRCS=("${LIB_SRCS[@]}" "$NH/client/test_client/internal/evhttp_connection.cc"
  "$NH/compression/gzip_zlib_test.cc" "$NH/server/internal/evhttp_request_test.cc"
  "$NH/server/internal/evhttp_server_test.cc")
compile "$B/test" $TEST_FLAGS -- "${TEST_SRCS[@]}"
# Test-only resolver shim: "localhost" -> 127.0.0.1 (containers have no IPv6; see the file).
$CXX $CXXSTD -O1 -c "$SRC/mayhem/localhost_ipv4.cc" -o "$B/test/localhost_ipv4.o"
T() { echo "$B/test/$(echo "$1" | tr '/' '_').o"; }
LIBT=(); for s in "${LIB_SRCS[@]}"; do LIBT+=("$(T "$s")"); done
GT="$(pkg-config --libs gmock gtest_main 2>/dev/null || echo -lgmock -lgtest_main -lgtest)"
$CXX $COVERAGE_FLAGS "$(T $NH/compression/gzip_zlib_test.cc)" "${LIBT[@]}" $GT $ABSL_LIBS $EV_LIBS -lpthread \
  -o "$B/gzip_zlib_test"
for t in evhttp_request_test evhttp_server_test; do
  $CXX $COVERAGE_FLAGS "$(T $NH/server/internal/$t.cc)" "$(T $NH/client/test_client/internal/evhttp_connection.cc)" \
    "$B/test/localhost_ipv4.o" "${LIBT[@]}" $GT $ABSL_LIBS $EV_LIBS -lpthread -ldl -o "$B/$t"
done
echo "build.sh: done"
