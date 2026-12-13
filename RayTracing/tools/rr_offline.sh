#!/bin/sh
# rr_offline.sh DIR SCENE [--hybrid] [--label NAME] [probes_test arguments...]: one scene of a capture through DLSS Ray
# Reconstruction offline, laid out as tools/verify_pt_offline.py --dir DIR reads it (docs/rr-offline.md).
#   SCENE: 8760 (The Hold's bar), 9367 (its deck), 8775 (Kalm), 7739 (the market), each with its capture's lamps and sky;
#   8760_move, the bar with every pixel's own motion 6 pixels a frame (--rr-fake-motion 6: the characters' glossy hold).
#   The path-traced mode's frames (probes_test --rr-frames --pt-frames) unless --hybrid (the hybrid form's, the
#   verifier's control). NAME: the run's name in DIR (default SCENE_pt or SCENE_hybrid, 8760_pt_move: the verifier's).
#   Further arguments go to probes_test (--pt-test-bits N, --pt-since-cut N).
#   PROBES_TEST=<exe> (the scenes' wrappers): another build's probes_test.exe, e.g. the build before a change.
#   RR_ALSO="DIR2 ARGS..." (a line each): the same frames through Ray Reconstruction again with rr_frames' ARGS
#   (--dlssd <folder>: another nvngx_dlssd.dll; --preset D), laid out in DIR2 as in DIR for the verifier.
# Writes DIR/NAME/characters.bin (the frames themselves, some 4 GB, are deleted once Ray Reconstruction has run) and
# DIR/rr_out/NAME_f016.r11, _f032.r11: Ray Reconstruction's 4K output at frames 16 and 32 of a still camera.
# Example, a change against the build before it (a copy of its probes_test.exe kept as build/before.exe):
#   for s in 8760 8760_move 9367 8775 7739; do
#     sh tools/rr_offline.sh out/after $s; PROBES_TEST=./build/before.exe sh tools/rr_offline.sh out/before $s
#     sh tools/rr_offline.sh out/after $s --hybrid; done   # 8760_move has no hybrid run: the verifier reads 8760's
#   cp out/after/rr_out/*_hybrid_* out/before/rr_out/
#   python tools/verify_pt_offline.py --dir out/before; python tools/verify_pt_offline.py --dir out/after
set -e
cd "$(dirname "$0")/.."
. tools/no_game.sh
if [ $# -lt 2 ]; then
  sed -n '2,19p' "$0"
  exit 2
fi
dir="$1"
scene="$2"
shift 2
mode=pt
label=
while [ $# -gt 0 ]; do
  case "$1" in
    --hybrid) mode=hybrid; shift ;;
    --label) label="$2"; shift 2 ;;
    *) break ;;
  esac
done
capture="$scene"
moving=
if [ "$scene" = 8760_move ]; then
  capture=8760
  moving="--rr-fake-motion 6"
  [ -n "$label" ] || label="8760_${mode}_move"
fi
[ -n "$label" ] || label="${scene}_$mode"
C=captures
case "$capture" in
  8760)
    lit="--day-lamps $C/lights_f8760 --sky 1555.6 928.1 814.6"
    lit="$lit --rr-upscaler $C/upscaler_f8760/36949_8848.bin --emissive $C/lampunits_f8760/target_30997_before.bin"
    first=$C/composite_f8760/eid_36165 second=$C/composite_f8760/eid_36196 depth=tex3015 a=tex3040 b=tex3045 c=tex3042 ;;
  9367)
    lit="--day-lamps $C/lights_f9367 --sky 991.9 588.5 501.5"
    lit="$lit --rr-upscaler $C/upscaler_f9367/24748_2354.bin --emissive $C/lampunits_f9367/target_21783_before.bin"
    first=$C/composite_f9367/eid_24334 second=$C/composite_f9367/eid_24365 depth=tex2268 a=tex2293 b=tex2298 c=tex2295 ;;
  8775)
    lit=
    first=$C/composite_f8775/eid_14538 second=$C/composite_f8775/eid_14568 depth=tex2290 a=tex2315 b=tex2320 c=tex2317 ;;
  7739)
    lit="--day-lamps $C/lights_f7739"
    first=$C/composite_f7739/eid_23834 second=$C/composite_f7739/eid_23865 depth=tex2277 a=tex2302 b=tex2307 c=tex2304 ;;
  *)
    echo "rr_offline.sh: no scene $scene (8760, 8760_move, 9367, 8775, 7739)"
    exit 2 ;;
esac
frames="$dir/$label"
mkdir -p "$frames" "$dir/rr_out"
pt=
[ "$mode" = pt ] && pt=--pt-frames
# shellcheck disable=SC2086  # the scene's arguments are a list
sh "tools/run_f$capture.sh" $lit --rr-frames "$frames" 32 $pt $moving "$@" > "$dir/$label.frames.txt" 2>&1 || {
  tail -5 "$dir/$label.frames.txt"
  echo "rr_offline.sh: probes_test --rr-frames failed ($dir/$label.frames.txt)"
  exit 1
}
grep -i "glossy light\|FAIL" "$dir/$label.frames.txt" | cut -c1-300 || true
game="C:/Program Files (x86)/Steam/steamapps/common/FINAL FANTASY VII REBIRTH/End/Binaries/Win64"
# rr DIR [rr_frames arguments]: the frames through Ray Reconstruction, to DIR/rr_out/${label}_f016.r11 and _f032.
rr() {
  out="$1"
  shift
  mkdir -p "$out/rr_out"
  ../build/NpcMotion/rr_frames.exe "$game" "$out/rr_out" --view "$first/cb_Compute_View.bin" \
    --depth "$first/${depth}_s0_m0.bin" --gbuffer "$first/${a}_s0_m0.bin" "$first/${b}_s0_m0.bin" \
    "$second/${c}_s0_m0.bin" --frames-dir "$frames" --frames 32 --save 16,32 --out "$out/rr_out/$label" "$@" \
    > "$out/$label.rr.txt" 2>&1 || {
    tail -5 "$out/$label.rr.txt"
    echo "rr_offline.sh: rr_frames failed ($out/$label.rr.txt)"
    exit 1
  }
  grep -h "running from" "$out/$label.rr.txt" | sed 's/.*running from/  Ray Reconstruction from/' | head -1
}
rr "$dir"
# RR_ALSO: the same frames through Ray Reconstruction again, each line's DIR2 laid out as DIR for the verifier.
if [ -n "$RR_ALSO" ]; then
  printf '%s\n' "$RR_ALSO" | while read -r also args; do
    [ -n "$also" ] || continue
    mkdir -p "$also/$label"
    cp "$frames/characters.bin" "$also/$label/"
    # shellcheck disable=SC2086  # the line's arguments are a list
    rr "$also" $args
    echo "rr_offline.sh: $also/rr_out/${label}_f016.r11 and _f032.r11 ($args)"
  done
fi
# The frames are Ray Reconstruction's input alone: only the characters' mask is read again (rr_verify).
rm -f "$frames"/color_[0-9][0-9][0-9].bin "$frames"/hit_[0-9][0-9][0-9].bin
ls "$dir/rr_out/${label}_f016.r11" "$dir/rr_out/${label}_f032.r11" > /dev/null
echo "rr_offline.sh: $dir/rr_out/${label}_f016.r11 and _f032.r11"
