#!/usr/bin/env bash
# CPU-only Linux checks from a clean checkout. Windows builds these through CMake.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -f "$out/capture_state" "$out/device_startup"; rmdir "$out"' EXIT
compile=("${CXX:-c++}" -std=c++20 -pthread -Isrc -Wall -Wextra)
"${compile[@]}" tests/capture_state_test.cpp src/capture/capture_allocation.cpp -o "$out/capture_state"
"$out/capture_state"
"${compile[@]}" tests/device_startup_test.cpp -o "$out/device_startup"
"$out/device_startup"
