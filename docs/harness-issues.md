# Harness Issues

Short notes on tool paths, lint papercuts, or environment friction encountered during sessions (per root `CLAUDE.md`).

- **2026-12-08 (`lint.ps1 -Fix` on `.hlsl`/`.hlsli` — fixed):** `.clang-format` sets `Language: Cpp` and `SortIncludes: CaseSensitive`, so running `clang-format` on `.hlsl`/`.hlsli` reordered order-dependent `#include`s in `RayTracing/src/probes_common.hlsli` and produced non-idempotent `cbuffer ... : register(...){` spacing. Fixed by scoping `lint.ps1`'s `clang-format` pass to `.cpp`/`.hpp`/`.h`.
