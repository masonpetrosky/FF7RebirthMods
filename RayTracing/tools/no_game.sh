#!/bin/sh
# Sourced by the scripts that run the offline tests (run_tests.sh, run_f*.sh, specular_f9367.sh): they time our passes
# on the GPU, and with the game running beside them their timings mean nothing (session 80: 9367's pixel pass 21.8 ms
# against 3.1 with the game closed). Refuses to go on while the game runs; ALLOW_GAME=1 runs anyway (a check that times
# nothing).
if [ "${ALLOW_GAME:-0}" != 1 ] && tasklist //FI "IMAGENAME eq ff7rebirth_.exe" //NH 2>/dev/null | grep -qi ff7rebirth; then
  echo "the game is running: close it first, the tests' GPU timings mean nothing beside it (ALLOW_GAME=1 to run anyway)" >&2
  exit 3
fi
