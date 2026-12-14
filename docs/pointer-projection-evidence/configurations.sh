#!/usr/bin/env bash
set -euo pipefail
for config in debug asan; do
  flags=''
  mode=Debug
  if [ "$config" = asan ]; then
    flags='-fsanitize=address,undefined -fno-omit-frame-pointer'
    mode=RelWithDebInfo
  fi
  dir=.work-tmp/projection-$config
  cmake -G Ninja -S . -B "$dir" -DCMAKE_BUILD_TYPE="$mode" \
    -DCMAKE_CXX_COMPILER=clang++-18 -DCMAKE_C_COMPILER=clang-18 \
    -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm -DCMAKE_CXX_FLAGS="$flags" \
    > ".work-tmp/configure-$config.log" 2>&1
  cmake --build "$dir" -j 4 --target wpgkit_pointer_projection_test \
    wpgkit_construction_test wpgkit_data_flow_test wpgkit_memory_access_test \
    wpgkit_pointer_completeness_test wpgkit_static wpgkit-analyze wpgkit-link-inventory \
    > ".work-tmp/build-$config.log" 2>&1
  ASAN_OPTIONS=detect_leaks=0 CMAKE_GENERATOR=Ninja ctest --test-dir "$dir" \
    -R 'pointer_projection|construction_projection|data_flow|memory_access|pointer_completeness|installed_clients' \
    --output-on-failure -j 2 > ".work-tmp/test-$config.log" 2>&1
done
