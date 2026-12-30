#!/usr/bin/env bash
# Run from any directory on Linux with a C++20 compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
# Check case selection without a GPU or a local build.
runner=RayTracing/tools/run_tests.sh
inventory=RayTracing/tools/gpu_cases.txt
diff -u <(awk '{print $1}' "$inventory") <(bash "$runner" --list)
expected=$(awk '$3 == "synthetic" {print $1}' "$inventory")
test -n "$expected"
diff -u <(printf '%s\n' "$expected") <(bash "$runner" --synthetic --list)
if message=$(bash "$runner" --synthetic --only mist 2>&1); then exit 1; fi
[[ "$message" == *"unknown test 'mist'"* ]]
bash RayTracing/tools/test_state.sh
out=$(mktemp -d)
trap 'rm -f "$out/bones" "$out/worker"; rmdir "$out"' EXIT
compile=("${CXX:-c++}" -std=c++20 -pthread -Wall -Wextra)
"${compile[@]}" -INpcMotion/src NpcMotion/tests/bone_history_test.cpp -o "$out/bones"
"$out/bones"
"${compile[@]}" -IVegetationAndHairFix/src VegetationAndHairFix/tools/patch_worker_test.cpp -o "$out/worker"
"$out/worker"
