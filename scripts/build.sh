#!/usr/bin/env bash
set -e
cd "$(dirname "$0")/.."
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Debug
cmake --build build-cmake -j"$(nproc)"
