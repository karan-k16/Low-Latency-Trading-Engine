#!/usr/bin/env bash
# Inside the container: build with DPDK, run the unit tests, then the
# ASan/UBSan build of the tests.
set -euo pipefail
cd /src

cmake --preset linux-dpdk
cmake --build --preset linux-dpdk -j"$(nproc)"
ctest --preset linux-dpdk

if [ "${LLE_SKIP_ASAN:-0}" != "1" ]; then
  cmake --preset linux-asan
  cmake --build --preset linux-asan -j"$(nproc)" --target lle_tests
  # GCC 13's fake-stack allocator (use-after-return detection) degrades to a
  # linear scan on aarch64 and turns the fuzz tests from seconds into hours.
  ASAN_OPTIONS="detect_stack_use_after_return=0:detect_leaks=1:abort_on_error=1" \
    ./build/linux-asan/tests/lle_tests --gtest_brief=1
fi
