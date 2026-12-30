#!/bin/sh
# Runs offline tests (docs/plan.md says what each one checks) on the capture dumps in captures/, after build.ps1.
# Each test's whole output goes to build/test_output/<name>.txt and its last line is printed here with its exit code.
# Extra arguments go to the GPU tests (--gbv: GPU-based validation, required before committing RayTracing/src/ changes).
# Archived tests may skip lost captures. Missing required cases fail the run (tools/gpu_cases.txt).
# Options:
#   -j N | -jN            parallel worker slots (or JOBS=N; default 4, 1 for serial)
#   --only a,b            run only the named test(s) (repeatable; skips run.txt so baselines stay whole)
#   --synthetic         only self-contained tests, with a separate output tree
#   --list                print all test names and exit
#   -h | --help           show usage and exit
# A full run writes run.txt (mode and failure count) at the end, which tools/test_baseline.py save|diff reads.

inventory="$(dirname "$0")/gpu_cases.txt"
ALL_TESTS=$(awk '{printf "%s%s", (NR > 1 ? " " : ""), $1}' "$inventory") || exit 2
required=$(awk '$2 == "required" {print $1}' "$inventory") || exit 2
[ -n "$required" ] || exit 2

jobs=${JOBS:-4}
only=""
list_only=0
synthetic=0
args_count=$#
i=0
while [ $i -lt $args_count ]; do
  i=$((i + 1))
  a=$1
  shift
  case "$a" in
    -h|--help)
      echo "Usage: bash tools/run_tests.sh [-j N] [--only name[,name...]] [--synthetic] [--list] [--gbv ...]"
      exit 0
      ;;
    --synthetic) synthetic=1 ;;
    --list)
      list_only=1
      ;;
    --only)
      if [ $i -lt $args_count ]; then
        only="${only:+$only,}$1"
        shift
        i=$((i + 1))
      else
        echo "missing value for --only" >&2
        exit 2
      fi
      ;;
    --only=*)
      only="${only:+$only,}${a#--only=}"
      ;;
    -j)
      if [ $i -lt $args_count ]; then
        jobs=$1
        shift
        i=$((i + 1))
      fi
      ;;
    -j*)
      jobs=${a#-j}
      ;;
    *)
      set -- "$@" "$a"
      ;;
  esac
done

if [ "$synthetic" -eq 1 ]; then
  ALL_TESTS=$(awk '$2 == "required" && $3 == "synthetic" {print $1}' "$inventory") || exit 2
  [ -n "$ALL_TESTS" ] || exit 2
  # Flatten newlines so --only membership checks use whole names.
  ALL_TESTS=$(printf '%s' "$ALL_TESTS" | tr '\n' ' ')
  required=$ALL_TESTS
fi

if [ "$list_only" -eq 1 ]; then
  for t in $ALL_TESTS; do echo "$t"; done
  exit 0
fi

if [ -n "$only" ]; then
  old_ifs=$IFS
  IFS=,
  for req in $only; do
    case " $ALL_TESTS " in
      *" $req "*) ;;
      *)
        IFS=$old_ifs
        echo "unknown test '$req' (use --list to see valid test names)" >&2
        exit 2
        ;;
    esac
  done
  IFS=$old_ifs
fi

. "$(dirname "$0")/no_game.sh"
. "$(dirname "$0")/inputs_gone.sh"
cd "$(dirname "$0")/.." || exit 2
C=captures
G=../captures/guided-rt
O=build/test_output
if [ "$synthetic" -eq 1 ]; then O=build/synthetic_output; fi
if [ ! -f build/CMakeCache.txt ]; then
  echo "build/CMakeCache.txt not found: run .\\build.ps1 in RayTracing\\ first" >&2
  exit 2
fi
D=$(dirname "$(grep '^DXC_EXE:FILEPATH=' build/CMakeCache.txt | cut -d= -f2)")

# Resolve Python (prefer the analysis venv that carries numpy, else $PYTHON / python3 / python).
resolve_python() {
  if [ -n "${PYTHON:-}" ] && [ -x "$PYTHON" ]; then
    echo "$PYTHON"
  elif [ -x ../../../Tools/Python/analysis/Scripts/python.exe ]; then
    echo ../../../Tools/Python/analysis/Scripts/python.exe
  elif command -v python3 >/dev/null 2>&1; then
    command -v python3
  elif command -v python >/dev/null 2>&1; then
    command -v python
  else
    echo ""
  fi
}
PY=$(resolve_python)

mkdir -p "$O" || exit 2
: > "$O/executed.list" || exit 2
rm -f "$O"/.rc_* "$O"/.sec_*
if [ -z "$only" ]; then
  rm -f "$O"/*.txt
else
  rm -f "$O/run.txt"
  case ",$only," in
    *,direct_light_hlsl,*)
      case ",$only," in
        *,direct_light,*) ;;
        *)
          echo "note: including direct_light (prerequisite for direct_light_hlsl)"
          only="$only,direct_light"
          ;;
      esac
      ;;
  esac
fi

want() {
  if [ "$synthetic" -eq 1 ]; then
    case " $ALL_TESTS " in *" $1 "*) ;; *) return 1 ;; esac
  fi
  [ -z "$only" ] && return 0
  case ",$only," in
    *,"$1",*) return 0 ;;
    *) return 1 ;;
  esac
}

mode=plain
for a in "$@"; do [ "$a" = --gbv ] && mode=gbv; done
if [ "$mode" = gbv ]; then export FF7RT_REQUIRE_GBV=1; fi
suite_start=$(date +%s)
failed=0
ran=0
skipped=0
active=""
direct_status=skipped

reap_one() {
  entry=$1
  r_name=${entry%%:*}
  r_pid=${entry#*:}
  wait "$r_pid" 2>/dev/null
  code=$(cat "$O/.rc_$r_name" 2>/dev/null)
  [ -z "$code" ] && code=1
  if [ "$r_name" = direct_light ]; then direct_status=$code; fi
  sec=$(cat "$O/.sec_$r_name" 2>/dev/null)
  [ -z "$sec" ] && sec=0
  rm -f "$O/.rc_$r_name" "$O/.sec_$r_name"
  [ "$code" -ne 0 ] && failed=$((failed + 1))
  echo "$r_name (exit $code, ${sec} s): $(tail -1 "$O/$r_name.txt")"
}

prune_active() {
  still=""
  n_active=0
  for entry in $active; do
    r_pid=${entry#*:}
    if kill -0 "$r_pid" 2>/dev/null; then
      still="$still $entry"
      n_active=$((n_active + 1))
    else
      reap_one "$entry"
    fi
  done
  active=$still
}

# r NAME COMMAND...: runs a test. r_on INPUT NAME COMMAND...: one whose command does not name its captured input.
on=""
r_on() {
  on=$1
  shift
  r "$@"
  on=""
}

r() {
  name=$1
  shift
  want "$name" || return 0
  if gone=$(inputs_gone "$on" "$@"); then
    skipped=$((skipped + 1))
    echo "$name (skipped: no data in $gone)"
    return 0
  fi
  if [ "$name" = direct_light ]; then
    # The numpy consumer may only see planes produced by this invocation.
    rm -f "$O/direct_f9367_srgb.f32" "$O/direct_f9367_lamps.f32" "$O/direct_f9367_sun.f32" \
      "$O/direct_f9367_shadowed.f32" || exit 2
  fi
  echo "$name" >> "$O/executed.list" || exit 2
  ran=$((ran + 1))
  if [ "$jobs" -le 1 ]; then
    start=$(date +%s)
    "$@" > "$O/$name.txt" 2>&1
    code=$?
    if [ "$name" = direct_light ]; then direct_status=$code; fi
    [ $code -ne 0 ] && failed=$((failed + 1))
    echo "$name (exit $code, $(( $(date +%s) - start )) s): $(tail -1 "$O/$name.txt")"
    return
  fi
  prune_active
  while [ "$n_active" -ge "$jobs" ]; do
    sleep 0.2
    prune_active
  done
  (
    start=$(date +%s)
    "$@" > "$O/$name.txt" 2>&1
    code=$?
    printf '%s\n' "$code" > "$O/.rc_$name"
    printf '%s\n' "$(( $(date +%s) - start ))" > "$O/.sec_$name"
  ) &
  active="$active $name:$!"
}

# Launch the long lighting tests first so other workers can finish the short checks alongside them.
# Stage 5 step 2, revised after session 37: the probes on Kalm's whole view (its nine chains, tools/export_chains_f8775.sh:
# against every bounce as the composite shows the light, steady, scrolling, cost; the probes' build 5's AO, build 6's
# drift; builds 48-49's contact shading, the RR form's light with the characters and props in its first hop, the
# environment's and the characters' own; build 53's bounce cache in the RR form's ambient light with one hit, its
# table's fill (its lag with the lamps switched off: tools/run_f9367.sh --pixel-lag, Kalm has no lamps here)).
# The scene's inputs are tools/run_f8775.sh's.
r_on $C/survey_reference_f8775 probes sh tools/run_f8775.sh "$@"
r_on $C/survey_reference_f8775 probes_rr sh tools/run_f8775.sh --rr-only --contact 24 --pixel-light 32 --pixel-light-hits 1 --bounce-cache "$@"
# Stage 7 item 5: the path-traced mode's light (PathIndirect as the add-on records it, each frame as Ray
# Reconstruction gets it, the mean of 64) against the tests' path tracer there: the diffuse light by tile and the
# pixels it leaves dark, the specular light by class.
r_on $C/survey_reference_f8775 pt_reference sh tools/run_f8775.sh --pt-reference 64 "$@"
# Session 114: the same on the lamp-lit deck, the environment's diffuse light alone (its specular stands over item 5's
# marks, recorded), by marks from its state with a margin (192 frames: -0.04 / +0.03 / +0.14 over three runs): Kalm has
# no lamps, and the deck's drifted 5% over the reference without a test seeing it.
r pt_lamps sh tools/run_f9367.sh --day-lamps $C/lights_f9367 --sky 991.9 588.5 501.5 --pt-reference 192 \
  --diffuse-only 0.045 0.16 "$@"
# Stage 5: Kalm's ambient composite run offline from its dumped inputs (rdc_meshdispatch.py with RDC_SAVETEX, then
# export_dispatch_reference.py).
r composite ./build/composite_test.exe "$D" $C/composite_f8775/eid_14568/manifest.txt "$@"
r manager ./build/manager_test.exe $C/survey_reference_f8775 $C/cut_reference_chain12 $C/chain_reference_f8775.txt \
  $C/depth_f8775 $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin --draws $C/draws_f8775 "$@"
r sun ./build/sun_shadow_test.exe $C/survey_reference_f8775 $C/depth_f8775 $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin \
  $C/draws_f8775 $C/lightatten_f8775/gbuffer_14481/tex2315_mip0.bin $C/lightatten_f8775/gbuffer_14481/tex2320_mip0.bin \
  $C/lightatten_f8775/eid_14481/tex3904_mip0.bin $C/lighting_f8775/eid_14481/cb_Pixel_DeferredLightUniforms.bin \
  --shadow-draws $C/draws_shadow_f8775 "$@"
MORE9367=$C/survey_reference_f9367_c1874,$C/survey_reference_f9367_c1999,$C/survey_reference_f9367_c2124
MORE9367=$MORE9367,$C/survey_reference_f9367_c2225,$C/survey_reference_f9367_c2365
# Local-light shadows (docs/plan.md, stage 3, builds 38 and 39): every shadowed lamp of the lamp-lit deck 9367 and
# the market's (tools/rdc_attenuation.py's attenuation textures), and Tier 2's lamps against the reference.
LS=$C/localshadow_f9367
U9367=$C/lights_f9367
r local_shadow ./build/local_shadow_test.exe $C/survey_reference_f9367_c1776 $C/depth_f9367 \
  $C/chains_f9367/eid_18810/cb_Mesh_View.bin $C/draws_f9367 $C/composite_f9367/eid_24334/tex2293_s0_m0.bin \
  $C/composite_f9367/eid_24334/tex2298_s0_m0.bin $LS/attenuation_24204.bin $U9367/uniforms_e24204.bin \
  --more-chains "$MORE9367" --lamp $U9367/uniforms_e23996.bin,$LS/attenuation_23996.bin \
  --lamp $U9367/uniforms_e24064.bin,$LS/attenuation_24064.bin --lamp $U9367/uniforms_e24136.bin,$LS/attenuation_24136.bin \
  --lamp $U9367/uniforms_e24276.bin,$LS/attenuation_24276.bin --lights $U9367 "$@"
r direct_light ./build/direct_light_test.exe $C/survey_reference_f9367_c1776 $C/depth_f9367 \
  $C/chains_f9367/eid_18810/cb_Mesh_View.bin $C/draws_f9367 $C/composite_f9367/eid_24334/tex2293_s0_m0.bin \
  $C/composite_f9367/eid_24334/tex2298_s0_m0.bin $LS/attenuation_24204.bin $U9367/uniforms_e24204.bin \
  --more-chains "$MORE9367" --lamp $U9367/uniforms_e23996.bin,$LS/attenuation_23996.bin \
  --lamp $U9367/uniforms_e24064.bin,$LS/attenuation_24064.bin --lamp $U9367/uniforms_e24136.bin,$LS/attenuation_24136.bin \
  --lamp $U9367/uniforms_e24276.bin,$LS/attenuation_24276.bin --lights $U9367 \
  --direct $O/direct_f9367,$C/lightdraws_f9367/eid_21783,$C/lightdraws_f9367/eid_22417,$C/lampunits_f9367,23925,24276 \
  "$@"
MORE7739=$C/survey_reference_f7739_c1735,$C/survey_reference_f7739_c1985,$C/survey_reference_f7739_c2086
MORE7739=$MORE7739,$C/survey_reference_f7739_c2226
r local_shadow_f7739 ./build/local_shadow_test.exe $C/survey_reference_f7739_c1866 $C/depth_f7739 \
  $C/flatchain_f7739/eid_16382/cb_Mesh_View.bin $C/draws_f7739 $C/composite_f7739/eid_23834/tex2302_s0_m0.bin \
  $C/composite_f7739/eid_23834/tex2307_s0_m0.bin $C/localshadow_f7739/attenuation_23776.bin \
  $C/lights_f7739/uniforms_e23776.bin --more-chains "$MORE7739" --compare-only "$@"
r ao ./build/ao_test.exe $C/survey_reference_f8775 $C/depth_f8775 $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin \
  $C/draws_f8775 $C/lightatten_f8775/gbuffer_14481/tex2315_mip0.bin $C/lightatten_f8775/gbuffer_14481/tex2320_mip0.bin \
  $C/ssao_f8775/textures/tex2294_mip0.bin "$@"
r albedo ./build/albedo_test.exe $C/survey_reference_f8775 $C/depth_f8775 \
  $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin $C/draws_f8775 \
  $C/lightatten_f8775/gbuffer_14481/tex2315_mip0.bin $C/lightatten_f8775/gbuffer_14481/tex2320_mip0.bin \
  $C/lightatten_f8775/gbuffer_14481/tex2317_mip0.bin "$@"
r shadow_group ./build/shadow_group_test.exe $C/survey_reference_f8775_shadow $C/depth_f8775 \
  $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin --outside $C/survey_reference_f8775_shadow_outside "$@"
r masked_scene ./build/masked_scene_test.exe $C/survey_reference_masked $C/depth_f8775 \
  $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin "$@"
r masked_scene_lists ./build/masked_scene_test.exe $C/survey_reference_masked $C/depth_f8775 \
  $C/meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin --split-list "$@"
# Build 50: a group out of view, its global slot given to another, stays in our scene (The Hold's bar, 8760).
MORE8760=$C/survey_reference_f8760_c2075,$C/survey_reference_f8760_c2200,$C/survey_reference_f8760_c2298
MORE8760=$MORE8760,$C/survey_reference_f8760_c2438,$C/survey_reference_f8760_c1849
r keep ./build/keep_test.exe $C/survey_reference_f8760_c1950 $C/depth_f8760 \
  $C/chains_f8760/eid_22731/cb_Mesh_View.bin $C/draws_f8760 --more-chains "$MORE8760" "$@"
r flat_group ./build/flat_group_test.exe $C/survey_reference_f7739_flat $C/depth_f8775 $C/flatchain_f7739/eid_16382/cb_Mesh_View.bin "$@"
r rt ./build/rt_test.exe $C/rt_reference_f8775 "$@"
r draws ./build/draws_test.exe $C/draws_f8775 "$@"
r survey ./build/survey_test.exe $C/survey_reference_f8775 "$@"
r masks ./build/masks_test.exe $C/masks_reference_f8775 "$@"
r cut ./build/cut_test.exe $C/cut_reference_f8775 "$@"
r cut_flat ./build/cut_test.exe $C/cut_reference_f7739_flat "$@"
r decode ./build/decode_test.exe $C/decode_reference_f8775 --cull $C/cut_reference_chain12 "$@"
r cut_generated ./build/cut_test.exe --generated "$@"
r decode_generated ./build/decode_test.exe --generated "$@"
r sss_generated ./build/sss_guide_test.exe --generated "$@"
r flat_table ./build/flat_table_test.exe
r pass_times ./build/pass_times_test.exe
r frame_capture ./build/frame_capture_test.exe "$@"
# Its long parts are tests of their own, side by side (four minutes in one).
S=./build/fit_seen_test.exe
r fit_seen $S --part fit,shown_sky,shown_light,light_shape,lamp_draws,lamp_scan,body_marks,ray_lift "$@"
r probe_memory $S --part probe_memory "$@"
r shot_lights $S --part shot_lights "$@"
r seen_light $S --part lighting "$@"
r seen_player $S --part player "$@"
r direct_history $S --part direct_history "$@"
r direct_history_crowd $S --part direct_history_crowd "$@"
# The game's shadow map of the whole level: on a level made there, and on two frames' (tools/rdc/rdc_static_shadow.py).
if [ "$synthetic" -eq 1 ]; then
  r sun_map ./build/sun_map_test.exe "$D" "$@"
else
  r sun_map ./build/sun_map_test.exe "$D" ../captures/sun-map/street ../captures/sun-map/beach "$@"
fi
# The game's mist as our rays find it, on its fog pass's volumes at the Mythril Mine's gate.
r mist ./build/mist_test.exe "$D" ../captures/gate-shine/mist "$@"
r water_detail ./build/water_detail_test.exe "$D" "$@"
r meshlet_props ./build/meshlet_props_test.exe "$@"
# The cut-out props of two frames of Costa del Sol (tools/rdc/export_cut_props.sh).
r prop_masks ./build/prop_masks_test.exe $G/props-f22745 "$@"
r prop_masks_f19959 ./build/prop_masks_test.exe $G/props-f19959 "$@"
# The fur of the Chapter 12 cabin that a second texture cuts out (tools/rdc/export_strands.sh).
r strands ./build/strands_test.exe $G/fur-f20426 "$@"
r lighting_profile ./build/lighting_profile_test.exe
r sss_guide ./build/sss_guide_test.exe $C/subsurface_f8760 "$@"
r blur_guide ./build/blur_guide_test.exe "$@"
# With the game's own two blur shaders, where they are on this PC (docs/recon.md, "What the game blurs").
if [ "$synthetic" -eq 0 ] && [ -s ../captures/motion_blur/game/long_ps.bin ]; then
  r motion_blur ./build/motion_blur_test.exe --game ../captures/motion_blur/game "$@"
else
  r motion_blur ./build/motion_blur_test.exe "$@"
fi
r_on $C/meshdispatch_f8775_11450 view_layout ./build/view_layout_test.exe "$D" $C
# Stage 5's lamps on the CPU (tools/rdc_lights.py's folders of Kalm and the market): the light draws recognized and read
# as RenderDoc reads them, the kept list's rules. (The probes' lamp checks, probes_test --lamps captures/lights_f8775,
# are not here: their light failed checks 2 and 3 as set, docs/plan.md "Lamps"; the lamps stay off until a build
# meets them.)
if [ "$synthetic" -eq 1 ]; then
  r lamps ./build/lamps_test.exe "$D" --generated
else
  r lamps ./build/lamps_test.exe "$D" $C
fi
# Run build/gpu_crash_test.exe reached separately, with the game closed, after a change to src/gpu/gpu_crash.cpp.
# Its markers and dred modes deliberately remove the device.
# Every character and prop pipeline of two frames of Costa del Sol, recognized as the add-on does in game
# (tools/rdc/rdc_draw_pipelines.py).
r draw_pipelines ./build/draw_pipelines_test.exe "$D" $G/street-pipelines $G/shops-pipelines
# Every dumped environment shader and what it is (the main view's chains, the four base pass variants, the masked
# prepass, the shadow mesh passes of Kalm and the cruise ship's capture 7739; none of the others: the shadow views' own
# chains (Kalm 8114-8293, the ship's 10957, 11094, 10985) have other constants and registers, so their groups are found
# by the shadow mesh passes alone; docs/recon.md, session 34).
r pass ./build/pass_test.exe "$D" \
  $C/chain12_f8775/eid_2531/shader_Compute.bin none $C/chain12_f8775/eid_2570/shader_Compute.bin culling \
  $C/chain12_f8775/eid_2600/shader_Compute.bin LOD $C/chain12_f8775/eid_2622/shader_Compute.bin meshlet \
  $C/chain_masked_f8775/eid_11650/shader_Mesh.bin base $C/chain_masked_f8775/eid_3759/shader_Compute.bin culling \
  $C/chain_masked_f8775/eid_3792/shader_Compute.bin LOD $C/chain_masked_f8775/eid_3814/shader_Compute.bin meshlet \
  $C/envshaders_f8775/eid_11650/shader_Mesh.bin base $C/envshaders_f8775/eid_11682/shader_Mesh.bin base \
  $C/envshaders_f8775/eid_2295/shader_Compute.bin none $C/envshaders_f8775/eid_4513/shader_Mesh.bin masked \
  $C/envshaders_f8775/eid_4564/shader_Mesh.bin masked $C/envshaders_f8775/eid_7451/shader_Compute.bin none \
  $C/envshaders_f8775/eid_8114/shader_Compute.bin none $C/envshaders_f8775/eid_8153/shader_Compute.bin none \
  $C/envshaders_f8775/eid_8187/shader_Compute.bin none $C/envshaders_f8775/eid_8221/shader_Compute.bin none \
  $C/envshaders_f8775/eid_8293/shader_Compute.bin none $C/envshaders_f8775/eid_8631/shader_Mesh.bin shadow \
  $C/envshaders_f8775/eid_8892/shader_Mesh.bin shadow $C/lodpasses_f8775/eid_2478/shader_Compute.bin LOD \
  $C/lodpasses_f8775/eid_2500/shader_Compute.bin meshlet $C/masked_f8775/eid_4413/shader_Mesh.bin none \
  $C/masked_f8775/eid_4564/shader_Mesh.bin masked $C/meshdispatch_f8775/eid_11450/shader_Mesh.bin base \
  $C/meshdispatch_f8775/eid_11623/shader_Mesh.bin base $C/meshdispatch_f8775/eid_2334/shader_Compute.bin culling \
  $C/meshdispatch_f8775/eid_4443/shader_Mesh.bin none $C/meshdispatch_f8775/eid_9390/shader_Mesh.bin shadow \
  $C/meshdispatch_f8775_11450/eid_11450/shader_Mesh.bin base \
  $C/envpasses_f8775/e8211_ms.bin shadow $C/envpasses_f7739/e11010_ms.bin shadow \
  $C/envpasses_f7739/e11270_ms.bin shadow $C/envpasses_f7739/e11400_ms.bin shadow \
  $C/envpasses_f7739/e2755_ms.bin none $C/envpasses_f7739/e16350_ms.bin base \
  $C/envpasses_f7739/e10957_cs.bin none $C/envpasses_f7739/e2857_cs.bin none \
  $C/envpasses_f7739/e1634_cs.bin culling $C/envpasses_f7739/e1774_cs.bin LOD \
  $C/envpasses_f7739/e1665_cs.bin meshlet $C/envpasses_f7739/e11094_cs.bin none \
  $C/envpasses_f7739/e10985_cs.bin none
# Stage 7, build 66's check 3, once direct_light has written the HLSL's light (--direct): the HLSL's direct light
# (src/direct/direct_light.hlsli) against the numpy transcription of the game's light shaders (tools/direct_light.py).
if want direct_light_hlsl && inputs_gone $C/lights_f9367 > /dev/null; then
  skipped=$((skipped + 1))
  echo "direct_light_hlsl (skipped: no data in $C/lights_f9367)"
elif want direct_light_hlsl; then
  # Only the producer of these files has to finish. The numpy comparison can overlap
  # the remaining GPU tests and still uses one of the requested worker slots.
  while :; do
    case " $active" in
      *" direct_light:"*) prune_active; sleep 0.2 ;;
      *) break ;;
    esac
  done
  if [ "$direct_status" = skipped ]; then
    skipped=$((skipped + 1))
    echo "direct_light_hlsl (skipped: missing direct_light inputs)"
  elif [ "$direct_status" != 0 ]; then
    echo "direct_light_hlsl blocked by direct_light failure" >&2
  elif [ -z "$PY" ]; then
    echo "direct_light_hlsl (exit 2, 0 s): python not found (set PYTHON or install Tools/Python/analysis)"
    failed=$((failed + 1))
    ran=$((ran + 1))
  else
    r direct_light_hlsl "$PY" tools/direct_light.py 9367 --hlsl "$O/direct_f9367"
  fi
fi
while [ -n "$active" ]; do
  prune_active
  [ -n "$active" ] && sleep 0.2
done
elapsed=$(( $(date +%s) - suite_start ))
if [ "$skipped" -gt 0 ]; then
  echo "$skipped skipped, their inputs gone: tools/rdc/replay_capture_set.py runs these tests on the fresh captures"
fi
# A lost current fixture or a removed invocation must never silently reduce coverage.
for test_name in $required; do
  if want "$test_name" && ! grep -Fxq "$test_name" "$O/executed.list"; then
    echo "Required test did not run: $test_name" >&2
    failed=$((failed + 1))
  fi
done
if [ "$ran" -eq 0 ]; then
  echo "No selected tests ran." >&2
  exit 2
fi
if [ $failed -eq 0 ]; then verdict="all $ran passed"; else verdict="$failed of $ran failed"; fi
if [ -z "$only" ]; then
  printf 'mode %s\nfailed %s\nskipped %s\n' $mode $failed $skipped > "$O/run.txt"
  echo "$verdict (${elapsed} s, -j ${jobs})"
else
  echo "$verdict (${elapsed} s, filtered; run.txt not written)"
fi
exit $failed
