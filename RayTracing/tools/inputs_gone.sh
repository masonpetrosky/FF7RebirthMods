# Sourced by tools/run_tests.sh and tools/run_perf_tests.sh: whether a test's captured inputs are still on this PC. The
# dumps of captures 7739 to 10115 were deleted for their size on 2026-12-14 (their notes and shader listings stayed), so
# a test on them says nothing until they are taken again. tools/rdc/replay_capture_set.py runs the same tests on the
# frames captured on 2026-12-23.
# inputs_gone ARGUMENT...: the first path under captures/ that holds no data any more (none: exit code 1). A path is a
# dump, a folder of dumps, or a manifest beside them; several can stand in one argument, separated by commas.
inputs_gone() {
  for gone_argument in "$@"; do
    gone_ifs=$IFS
    IFS=,
    for gone_path in $gone_argument; do
      case "$gone_path" in
        captures/?*) ;;
        *) continue ;;
      esac
      if [ -d "$gone_path" ]; then
        gone_found=$(find "$gone_path" -type f \( -name '*.bin' -o -name '*.f32' \) -size +0 -print -quit)
      elif [ "${gone_path##*/}" = manifest.txt ]; then
        gone_found=$(find "${gone_path%/*}" -type f -name '*.bin' -size +0 -print -quit 2>/dev/null)
      elif [ -s "$gone_path" ]; then
        gone_found=yes
      else
        gone_found=
      fi
      if [ -z "$gone_found" ]; then
        IFS=$gone_ifs
        echo "$gone_path"
        return 0
      fi
    done
    IFS=$gone_ifs
  done
  return 1
}
