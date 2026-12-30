# Legacy performance captures used by tools/run_perf_tests.sh.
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
