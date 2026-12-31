#!/bin/sh
# Sourced by the scripts that run the offline tests (run_tests.sh, run_f*.sh, specular_f9367.sh): they time our passes
# on the GPU, and with the game running beside them their timings mean nothing (session 80: 9367's pixel pass 21.8 ms
# against 3.1 with the game closed). Refuses to go on while the game runs; ALLOW_GAME=1 runs anyway (a check that times
# nothing).
if [ "${ALLOW_GAME:-0}" != 1 ]; then
  if ! games=$(tasklist //FI "IMAGENAME eq ff7rebirth_.exe" //NH 2>/dev/null) || ! printf '%s' "$games" | grep -q '[^[:space:]]'; then
    echo "could not verify whether the game is closed" >&2
    exit 3
  fi
  if printf '%s' "$games" | grep -qi ff7rebirth; then
    echo "the game is running: close it first (ALLOW_GAME=1 for untimed checks)" >&2
    exit 3
  fi
fi
