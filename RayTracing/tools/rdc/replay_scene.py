"""Replay a lighting scene from consistent dumps of one frame.

PREFIX-stream comes from rdc_meshdispatch.py (streaming) and replay_streaming.py.
PREFIX-ambient comes from rdc_meshdispatch.py (ambient) and replay_ambient.py.
Use export_draws_reference.py on the indexed base draws for PREFIX-draws, rdc_lights.py
for PREFIX-lights and rdc_attenuation.py on shadowed draws for PREFIX-attenuation.
For the direct light tests use rdc_meshdispatch with RDC_SAVETEX=1 on the first lamp,
a textured lamp (--textured) and the sun for PREFIX-lightdraws. Save the light texture
with tools/rdc_scripts/rdc_texdump.py and RDC_EXR=1 under PREFIX-lightdraws/source_textures.
A set that moves (a flying cabin) hides its environment from the light: --environment takes another frame's in its
place, which stands far from it. PREFIX-stream then needs the depth alone (depth_EID.bin and .json, the composite's).
Keep its .bin, .txt and .exr together. One representative draw for each unique
source_texture in lights.json suffices. Use rdc_target_before on the
first lamp, sun and last shadowed lamp for PREFIX-lampunits. Run direct_light
before direct_light_hlsl, with the same --log directory.
Keep all of the captured game data local.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PASSES = (
    "environment",
    "compact",
    "albedo",
    "ao",
    "sun_shadow",
    "gi",
    "probes",
    "probes_rr",
    "local_shadow",
    "pt_reference",
    "direct_light",
    "direct_light_hlsl",
    "keep",
    "pt_lamps",
    "player",
)


def json_data(path):
    return json.loads(path.read_text(encoding="utf-8"))


def texture_reader(comp):
    bindings = {b["name"]: b for b in json_data(comp / "bindings.json")}

    def texture(name):
        desc = bindings[name]
        if desc["kind"] != "SRV" or desc["view"]["firstMip"] or desc["view"]["firstSlice"]:
            raise ValueError(f"Unexpected view for {name}")
        return comp / f"tex{desc['resource']}_s0_m0.bin"

    return texture


def check_sun_reference(attenuation):
    """The native comparison needs >100,000 lit pixels even after shadow edges are excluded."""
    # sun_shadow_test reads visibility from byte two of each four-byte texel.
    lit = sum(value >= 250 for value in attenuation.read_bytes()[2::4])
    if lit <= 100_000:
        raise ValueError(f"{attenuation} has only {lit} fully lit pixels. Choose a sunlit capture.")


class Scene:
    """Bound resources for one captured view, shared by its offline checks."""

    def __init__(self, args, plane_dir=None):
        self.direct_prefix = (plane_dir or args.log) / "direct"
        self.args = args
        prefix = args.prefix.resolve()

        def folder(suffix):
            return prefix.with_name(f"{prefix.name}-{suffix}")

        stream = folder("stream")
        ambient = folder("ambient")
        self.lights = folder("lights")
        self.attenuation = folder("attenuation")
        self.units = folder("lampunits")
        self.light_draws = folder("lightdraws")
        ambient_pass = json_data(ambient / "ambient.json")
        self.comp = ambient / f"eid_{ambient_pass['composite']}"
        self.sample = ambient / f"eid_{ambient_pass['sample']}"
        self.texture = texture_reader(self.comp)

        lit = json_data(self.lights / "lights.json")
        self.radial = [a for a in lit if a["indices"] in (1296, 2376)]
        # Older frame dumps can be supplemented by replaying just rdc_lights.py.
        sources = folder("sources") / "lights.json"
        if sources.is_file():
            extended = [a for a in json_data(sources) if a["indices"] in (1296, 2376)]
            if [(a["eid"], a["ps"]) for a in extended] != [(a["eid"], a["ps"]) for a in self.radial]:
                raise ValueError("The source texture list belongs to a different frame")
            self.radial = extended
        shadowed = [a for a in lit if a.get("attenuation") and a["attenuation"] != [1, 1]]
        self.suns = [a["eid"] for a in shadowed if a["indices"] == 3]
        self.lamps = [a["eid"] for a in shadowed if a["indices"] > 4]
        if args.environment:
            other = args.environment.resolve()
            survey = other.with_name(f"{other.name}-stream") / "survey"
            view = self.comp / "cb_Compute_View.bin"
        else:
            survey = stream / "survey"
            view = stream / f"eid_{json_data(stream / 'streaming.json')['base']}" / "cb_Mesh_View.bin"
        self.base = [
            survey,
            stream,
            view,
            args.draws.resolve() if args.draws else folder("draws"),
            self.texture("GBufferATexture"),
            self.texture("GBufferBTexture"),
        ]
        self.chain = ["--more-chains", ",".join(str(p.resolve()) for p in args.more)] if args.more else []

    def uniforms(self, eid):
        return self.lights / f"uniforms_e{eid}.bin"

    def visibility(self, eid):
        return self.attenuation / f"attenuation_{eid}.bin"

    def lamp_dumps(self):
        args = self.args
        suns, lamps, radial = self.suns, self.lamps, self.radial
        lights, units, light_draws = self.lights, self.units, self.light_draws
        if len(suns) != 1 or not lamps or not radial:
            raise ValueError("Need a sun and both unshadowed and shadowed lamps")
        textured = [a for a in radial if a["eid"] == args.textured and a["eid"] < suns[0]]
        if not textured:
            raise ValueError("Specify a textured lamp drawn before the sun with --textured")
        spec = {
            "lights": str(lights),
            "draws": str(light_draws),
            "targets": str(units),
            "first": radial[0]["eid"],
            "sun": suns[0],
            "last": lamps[-1],
            "shaders": sorted({a["ps"].split()[-1] for a in radial}),
            "textured": textured[0]["ps"].split()[-1],
        }
        # The native test opens <prefix>_sources.txt. With temporary planes
        # the prefix is in a child directory, while lighting.json stays in the log.
        manifest = self.direct_prefix.with_name(self.direct_prefix.name + "_sources.txt")
        if "source_texture" in textured[0]:
            by_event = {}
            for a in radial:
                if a["eid"] >= suns[0] or a["ps"] != textured[0]["ps"]:
                    continue
                resource = a["source_texture"]
                folder = light_draws / "source_textures"
                exr = next(folder.glob(f"*_{resource}.exr"), None)
                if not exr:
                    raise ValueError(f"Need rdc_texdump.py with RDC_DUMPS={a['eid']}:{resource} and RDC_EXR=1")
                by_event[a["eid"]] = exr
            lines = []
            for eid, path in by_event.items():
                if path.with_suffix(".txt").read_text().split() != ["64", "64", "BC6_UFLOAT"]:
                    raise ValueError(f"Unexpected source texture format for lamp {eid}")
                lines.append(f"{eid} {path.with_suffix('.bin')}")
            spec["source_images"] = {str(eid): str(path) for eid, path in by_event.items()}
            manifest.write_text("\n".join(lines) + "\n", encoding="utf-8")
        else:
            manifest.unlink(missing_ok=True)
        file = args.log / "lighting.json"
        file.write_text(json.dumps(spec, indent=2), encoding="utf-8")
        params = [
            self.direct_prefix,
            light_draws / f"eid_{radial[0]['eid']}",
            light_draws / f"eid_{args.textured}",
            units,
            suns[0],
            lamps[-1],
        ]
        return [str(p) for p in params]

    def lamp_arguments(self, test):
        args = self.args
        lamps = self.lamps
        if not lamps:
            raise ValueError("No shadowed local light")
        detailed = args.detail_lamp is not None and test == "local_shadow"
        if detailed:
            if args.detail_lamp not in lamps:
                raise ValueError(f"No shadowed local lamp at {args.detail_lamp}")
            lamps = [args.detail_lamp, *(e for e in lamps if e != args.detail_lamp)]
        params = [self.visibility(lamps[0]), self.uniforms(lamps[0]), *self.chain]
        for lamp in lamps[1:]:
            params += ["--lamp", f"{self.uniforms(lamp)},{self.visibility(lamp)}"]
        params += ["--compare-only"] if args.compare_only and test == "local_shadow" else ["--lights", self.lights]
        if detailed:
            params += ["--detail", args.log / f"rays_{args.detail_lamp}.bin"]
        if test == "direct_light":
            params += ["--direct", ",".join(self.lamp_dumps()), "--shadow-stop", args.shadow_stop]
            if args.preset:
                params += ["--preset", args.preset]
            if args.shadows_only:
                params.append("--shadows-only")
        return params

    def player_arguments(self):
        """The player's light: what is asked of it, and how the lamps, the day and the rooms are to be."""
        args = self.args
        params = ["--player-lighting", "--day-lamps", self.lights]
        if args.environment:
            params.append("--moving-set")
        if args.player_noise:
            params.append("--player-noise")
        if args.player_profile:
            params.append("--player-profile")
        if args.direct_only:
            params.append("--direct-only")
        if args.player_images:
            params += ["--images", args.log / "player"]
        if args.rr_frames:
            params += ["--rr-frames", args.log / "frames", str(args.rr_frames), "--rr-form", args.rr_form or "pt"]
            params += ["--rr-pairs", str(args.rr_pairs)]
        if args.pt_test_bits:
            params += ["--pt-test-bits", str(args.pt_test_bits)]
        if args.player_stale:
            params += ["--player-stale", str(args.player_stale), "--images", args.log / "player"]
        if args.player_cuts:
            params += ["--player-cuts", str(args.player_cuts)]
        if args.player_view:
            params += [a for view in args.player_view for a in ("--view", view)]
            params += ["--images", args.log / "player"]
            if args.view_drift:
                params += ["--view-drift", str(args.view_drift)]
            if args.view_change:
                params += ["--view-change", args.view_change]
        if args.more_lamps:
            params += ["--more-lamps", args.more_lamps.resolve()]
        if args.lamp_lift:
            params += ["--lamp-lift", args.lamp_lift]
        if args.eye:
            params += ["--eye", str(args.eye)]
        if args.cut_option:
            params += [args.cut_option, str(args.cut_count), "--images", args.log / "player"]
            params += ["--pt-seed", str(args.cut_seed)]
        if args.player_own_rays:
            params += ["--player-own-rays", str(args.player_own_rays), "--images", args.log / "player"]
        if args.player_variants:
            params += ["--player-variants", args.player_variants.resolve(), "--rr-form", args.rr_form or "rt"]
        if args.bounce_test is not None:
            params += ["--bounce-test", str(args.bounce_test)]
        if args.sky:
            params += ["--sky", *map(str, args.sky)]
        return params

    def sun_arguments(self, test):
        args = self.args
        if len(self.suns) != 1:
            raise ValueError(f"Expected a single directional light, found {self.suns}")
        sun = self.suns[0]
        if test == "sun_shadow":
            check_sun_reference(self.visibility(sun))
            params = [self.visibility(sun), self.uniforms(sun)]
            if args.compare_only:
                params.append("--compare-only")
            if args.detail_sun:
                params += ["--detail", args.log / "sun_rays.bin"]
            if args.shadow_draws:
                params += ["--shadow-draws", args.shadow_draws.resolve()]
            return params
        cache = (ROOT / "build" / "CMakeCache.txt").read_text(encoding="utf-8")
        dxc = Path(next(s for s in cache.splitlines() if s.startswith("DXC_EXE:FILEPATH=")).split("=", 1)[1])
        params = [self.comp / "manifest.txt", self.sample / "manifest.txt", self.uniforms(sun), dxc.parent]
        if test != "gi":
            params += self.chain
        if test == "player":
            params += self.player_arguments()
        elif test == "probes":
            if args.long_warmup:
                params.append("--long-warmup")
            if args.fixed_fp32:
                params.append("--fixed-fp32")
        elif test == "probes_rr":
            params += [
                "--rr-only",
                "--contact",
                "24",
                "--pixel-light",
                "32",
                "--pixel-light-hits",
                "1",
                "--bounce-cache",
            ]
        elif test == "pt_reference":
            params += ["--pt-reference", "64"]
        elif test == "pt_lamps":
            if not args.sky:
                raise ValueError("Specify --sky measured on the same scene")
            params += [
                "--day-lamps",
                self.lights,
                "--sky",
                *map(str, args.sky),
                "--pt-reference",
                "192",
                "--diffuse-only",
                "0.045",
                "0.16",
            ]
        return params

    def before_lamps(self):
        """The scene's colour before its first lamp is drawn: what glows in it."""
        return self.units / f"target_{self.radial[0]['eid']}_before.bin"

    def arguments(self, test):
        args = self.args
        if test == "direct_light_hlsl":
            self.lamp_dumps()
            return [
                sys.executable,
                ROOT / "tools/direct_light.py",
                args.log / "lighting.json",
                "--hlsl",
                self.direct_prefix,
            ]
        exe = "probes" if test in {"pt_reference", "probes_rr", "pt_lamps", "player"} else test
        kept = os.environ.get("PROBES_TEST") if exe == "probes" else None  # (another build's, to compare)
        params = [Path(kept).resolve() if kept else ROOT / "build" / f"{exe}_test.exe", *self.base]
        if test == "keep":
            params = [*params[:5], *self.chain]
        elif test in {"environment", "compact"}:
            params = params[:5]
        elif test == "albedo":
            params.append(self.texture("GBufferCTexture"))
            if args.albedo_image:
                params += ["--image", args.log / "albedo.bin"]
        elif test == "ao":
            params.append(self.texture("AmbientOcclusionTexture"))
        elif test in {"local_shadow", "direct_light"}:
            params += self.lamp_arguments(test)
        else:
            params += self.sun_arguments(test)
        if test in {"ao", "gi", "sun_shadow", "albedo", "environment", "compact"}:
            for extra in args.more:
                params.extend(["--more", extra.resolve()])
        if test in {"local_shadow", "direct_light", "sun_shadow"} and args.offset_scale is not None:
            params += ["--offset-scale", str(args.offset_scale)]
        if args.gbv or os.environ.get("FF7RT_REQUIRE_GBV") == "1":
            params.append("--gbv")
        return params


def add_cut_options(parser, group):
    group.add_argument("--place-cuts", type=int, help="repeat only cuts to a new place and record tile light")
    group.add_argument(
        "--lamp-cuts", type=int, help="repeat only PT lamp changes in the same place and record tile light"
    )
    group.add_argument("--night-cuts", type=int, help="like --lamp-cuts but without daylight")
    group.add_argument("--switch-cuts", type=int, help="pairs of cuts between warm and blue lamps without daylight")
    group.add_argument("--moving-cuts", type=int, help="check the first two frames in a captured moving set")
    parser.add_argument("--cut-seed", type=int, help="frame offset for the selected cut recording")


def check_cut_options(parser, args):
    args.cut_option = None
    for name in ("place_cuts", "lamp_cuts", "night_cuts", "switch_cuts", "moving_cuts"):
        count = getattr(args, name)
        if count is not None:
            args.cut_option = "--" + name.replace("_", "-")
            args.cut_count = count
            if not 1 <= count <= 2147483647:
                parser.error(f"{args.cut_option} needs a positive 32-bit signed count")
    if args.cut_seed is not None and (not args.cut_option or not 0 <= args.cut_seed <= 2147483647):
        parser.error("--cut-seed needs a cut recording and a nonnegative 32-bit signed offset")
    if args.cut_seed is None:
        args.cut_seed = 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path)
    parser.add_argument("tests", nargs="+", choices=PASSES)
    parser.add_argument("--gbv", action="store_true")
    parser.add_argument("--more", type=Path, action="append", default=[])
    parser.add_argument("--shadow-draws", type=Path)
    parser.add_argument("--draws", type=Path, help="override the base pass, for example with export_meshlet_draws")
    parser.add_argument("--environment", type=Path, help="the prefix of the frame that lends its environment")
    parser.add_argument("--fixed-fp32", action="store_true", help="diagnose fixed probe history precision")
    parser.add_argument("--long-warmup", action="store_true", help="1024 full updates for the probes hysteresis check")
    parser.add_argument("--compare-only", action="store_true")
    parser.add_argument("--detail-sun", action="store_true", help="save the directional shadow hit records")
    parser.add_argument("--albedo-image", action="store_true", help="write primary-hit colour pairs and tile IDs")
    parser.add_argument("--detail-lamp", type=int, help="save the receiver and occluder records for this local light")
    parser.add_argument("--shadows-only", action="store_true", help="omit the direct-light sampling trials")
    parser.add_argument("--preset", choices=("performance", "quality"), help="test the actual PT direct pass")
    parser.add_argument("--offset-scale", type=float, help="scale non-hair shadow ray origin offsets")
    parser.add_argument("--shadow-stop", choices=("pt", "rt", "bounce"), default="bounce")
    parser.add_argument("--textured", type=int, help="event id of a lamp with a source texture")
    parser.add_argument("--sky", type=float, nargs=3, help="measured sky RGB to use in pt_lamps")
    parser.add_argument("--log", type=Path, required=True)
    parser.add_argument(
        "--direct-only", action="store_true", help="of the noise or the times, the direct light's alone"
    )
    player = parser.add_mutually_exclusive_group()
    player.add_argument("--player-noise", action="store_true", help="measure pixel and block variance before RR")
    player.add_argument("--player-profile", action="store_true", help="time the player kernels on the GPU")
    player.add_argument("--player-stale", type=int, help="light the view with our scene that many mips behind")
    player.add_argument("--player-images", action="store_true", help="keep the light for tools/ambient_look.py")
    player.add_argument("--player-cuts", type=int, help="cut to the view that often: its light in the second after")
    player.add_argument(
        "--player-view", nargs="+", help="the scene from other cameras: x,y,z,yaw,pitch,degrees across[,w,h[,frames]]"
    )
    player.add_argument(
        "--rr-frames", type=int, help="keep so many frames for Ray Reconstruction (tools/rdc/rr_look.py)"
    )
    parser.add_argument(
        "--rr-pairs", type=int, default=0, choices=(0, 1, 2), help="compare historical scenery ray sharing"
    )
    parser.add_argument(
        "--rr-form",
        choices=("pt", "ptq", "rt", "rtq"),
        help="those frames, or the variants, in which of the four modes",
    )
    add_cut_options(parser, player)
    parser.add_argument(
        "--more-lamps", type=Path, help="point lights beside the frame's, a line each (probes_test.cpp)"
    )
    parser.add_argument(
        "--lamp-lift", help="how the lamps are lifted: times[,most[,a nit[,reach[,soft[,fire[,its soft]]]]]] (1: not)"
    )
    parser.add_argument("--eye", type=float, help="how many times the day is shown (1: as it is)")
    parser.add_argument("--view-change", help="with --player-view: lamps, hidden or sun, =TIMES: how soon it follows")
    parser.add_argument("--view-drift", type=int, help="with --player-view: how far its bounced light wanders")
    player.add_argument("--player-own-rays", type=int, help="against rays of each hit's and pixel's own: frames")
    parser.add_argument(
        "--player-variants",
        type=Path,
        help="a folder of tools/shader_variants.py: their light, or with --player-profile their times",
    )
    parser.add_argument("--bounce-test", type=int, help="probes_test cache diagnostic bit mask on player replays")
    parser.add_argument("--pt-test-bits", type=int, default=0, help="path_indirect.hlsl's test bits on player replays")
    parser.add_argument("--temporary-planes", action="store_true", help="discard intermediate direct light planes")
    args = parser.parse_args()
    if args.temporary_planes and ("direct_light" not in args.tests or args.tests[0] != "direct_light"):
        parser.error("--temporary-planes requires direct_light first")
    if args.fixed_fp32 and "probes" not in args.tests:
        parser.error("--fixed-fp32 requires probes")
    if args.long_warmup and "probes" not in args.tests:
        parser.error("--long-warmup requires probes")
    if args.player_profile and (args.gbv or os.environ.get("FF7RT_REQUIRE_GBV") == "1"):
        parser.error("run timing separately from GPU validation")
    wanted = args.player_profile or args.player_noise or args.player_images or args.bounce_test is not None
    check_cut_options(parser, args)
    if (wanted or args.cut_option or args.player_cuts) and "player" not in args.tests:
        parser.error("player diagnostics require the player test")
    if args.bounce_test is not None and not 0 <= args.bounce_test <= 4095:
        parser.error("--bounce-test must be in 0..4095")
    args.log = args.log.resolve()
    args.log.mkdir(exist_ok=True, parents=True)
    if args.preset and (args.shadows_only or "direct_light" not in args.tests):
        parser.error("--preset needs the direct_light test including the sampling trials")
    return run_scene(args)


def run_scene(args):
    if args.temporary_planes:
        # Keep the producer and CPU comparison in one private directory, even on a failed replay.
        with tempfile.TemporaryDirectory(dir=args.log, prefix="planes-") as folder:
            return run_tests(args.log, args.tests, args.prefix, Scene(args, Path(folder)).arguments)
    return run_tests(args.log, args.tests, args.prefix, Scene(args).arguments)


def run_tests(directory, tests, prefix, arguments):
    failed = []
    for name in tests:
        if name == "direct_light_hlsl" and "direct_light" in failed:
            print("No current direct light planes to compare")
            failed.append(name)
            continue
        log = directory / f"{name}.txt"
        print(f"{name} on {prefix.name}", flush=True)
        with log.open("w", encoding="utf-8") as output:
            cmd = arguments(name)
            print(subprocess.list2cmdline(cmd), file=output, flush=True)
            result = subprocess.run(cmd, stdout=output, stderr=subprocess.STDOUT, cwd=ROOT, timeout=1200)
        print(f"{name} returned {result.returncode}", flush=True)
        if result.returncode:
            failed.append(name)
    print("Failed", failed) if failed else print("PASS")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
