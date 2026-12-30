#!/usr/bin/env bash
# Run from any directory on Linux with a C++20 compiler.
set -euo pipefail
cd "$(dirname "$0")/.."
bash RayTracing/tools/test_state.sh
out=$(mktemp -d)
trap 'rm -f "$out/bones" "$out/worker"; rmdir "$out"' EXIT
compile=("${CXX:-c++}" -std=c++20 -pthread -Wall -Wextra)
"${compile[@]}" -INpcMotion/src NpcMotion/tests/bone_history_test.cpp -o "$out/bones"
"$out/bones"
"${compile[@]}" -IVegetationAndHairFix/src VegetationAndHairFix/tools/patch_worker_test.cpp -o "$out/worker"
"$out/worker"
