"""Offline lighting checks run by test_session_tools.py."""

import contextlib
import io
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_cabin
from measurements import scene_log


def test_cut_light(root):
    import csv

    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "RayTracing" / "tools"))
    import cut_light
    from rdc import replay_scene

    parser = replay_scene.argparse.ArgumentParser()
    replay_scene.add_cut_options(parser, parser.add_mutually_exclusive_group())
    for opt in ("--lamp-cuts", "--night-cuts", "--place-cuts", "--switch-cuts", "--moving-cuts"):
        args = parser.parse_args([opt, "8", "--cut-seed", "123"])
        replay_scene.check_cut_options(parser, args)
        assert (args.cut_option, args.cut_count, args.cut_seed) == (opt, 8, 123)
    for invalid_args in (
        "--lamp-cuts 0",
        "--cut-seed 1",
        "--place-cuts 3 --lamp-cuts 3",
        "--moving-cuts 6 --switch-cuts 2",
        "--lamp-cuts 3 --cut-seed -1",
    ):
        with contextlib.redirect_stderr(io.StringIO()):
            try:
                replay_scene.check_cut_options(parser, parser.parse_args(invalid_args.split()))
            except SystemExit as error:
                assert error.code == 2
            else:
                raise AssertionError(f"accepted {invalid_args}")

    # Two uncut blocks followed by three cuts, one bright and one dim outlier. Exclude flicker and black.
    header = b"CUT1 32 2 2 60 2 3 0\n"
    data = np.ones((5, 60, 2, 2), dtype="<f8")
    data[:, :, 1, 0] = 0
    data[:, ::2, 1, 1] = 2
    data[2, 28:, 0, 1] = 1.75
    data[4, 4:12, 0, 0] = 0.4

    def read(name, raw):
        path = Path(root) / name
        path.write_bytes(raw)
        return cut_light.load(path)

    base = read("base.bin", header + data.tobytes())
    moving = read("moving.bin", b"CUT2 moving 32 2 2 60 2 3 17\n" + np.repeat(data[..., None], 4, axis=-1).tobytes())
    assert moving.kind == "moving" and moving.seed == 17
    np.testing.assert_array_equal(moving.shots, base.shots)
    assert base.steady.tolist() == [[True, True], [False, False]]
    # Include the flickering tile (mean 1.5) but ignore the one black in the control.
    data[2, 4:12, 1, 0] = 500
    whole, thirds = cut_light.whole_light(read("whole.bin", header + data.tobytes()))
    data[2, 4:12, 1, 0] = 0
    assert whole.shape == (3, 5) and thirds.shape == (3, 5, 3)
    np.testing.assert_allclose(whole[:, 2], [1, 1, 1 - 0.6 / 3.5])
    np.testing.assert_allclose(thirds[0, -1], [0, 0.75 / 3.5, 0])
    np.testing.assert_allclose(whole, 1 + thirds.sum(axis=2))
    with contextlib.redirect_stdout(io.StringIO()) as output:
        cut_light.whole_report(base)
    assert "0.94286" in output.getvalue()
    data[:2, ::2, 0, 1] = 3
    trial = read("trial.bin", header + data.tobytes())
    assert not trial.steady[0, 1]
    ratios = cut_light.ratios(trial, base)
    assert ratios.shape == (3, 60, 2) and ratios[0, 28, 1] == 1.75 / 2
    buf = io.StringIO()
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.report(base, base, csv.writer(buf))
    rows = list(csv.reader(io.StringIO(buf.getvalue())))
    assert "block   1, tile (1, 0)" in report.getvalue()
    # One tile out of two is 75% too bright in one block out of three.
    assert "30.62%  25.00%  17.68%  1.125" in report.getvalue()
    assert len(rows) == 6 and float(rows[1][-1]) == 1.75 and abs(float(rows[4][-3]) - 0.4) < 1e-9
    # A single bad first frame and one step across the boundary where the extra updates end.
    pulse = np.ones((2, 60, 1))
    pulse[0, 0] = 1.5
    pulse[1, 16:] = 0
    np.testing.assert_allclose(
        cut_light.frame_errors(pulse),
        [[0.25 / 16, 0, 0, 0.25 / 60, 0.25, 0.25 / 59], [0, 0, 1, 44 / 60, 0, 1 / 59]],
    )
    # The pair uses the control's scale even where the trial's own reference has doubled.
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.compare([(base, trial)], (1, 0, 2, 1))
    assert "Fixed tiles 1, cuts 3" in report.getvalue() and "Uncut light B/A 2.0000" in report.getvalue()
    assert "error 16-59" in report.getvalue() and "step 0-1" in report.getvalue()
    last = report.getvalue().splitlines()[-1].split()
    assert last[:3] == ["28-59", "35.36%", "35.36%"]
    assert last[-4:] == ["33.33%", "33.33%", "1", "1"]
    for pairs, box in (([(base, trial)] * 2, None), ([(base, trial)], (1, 1, 2, 2))):
        try:
            cut_light.compare(pairs, box)
        except ValueError:
            pass
        else:
            raise AssertionError("duplicate seeds or no common tiles accepted")
    # A balance change at constant luminance. Scalar exposure changes and black have no such shift.
    rgb = np.repeat(data[..., None], 3, axis=-1)
    pink = np.array([2.0, 1.0, 2.0])
    rgb[2, 0, 0, 0] = pink / (pink @ cut_light.LUMA)
    rgb[3, 0, 0, 0] = 0
    rgb[4, 0, 0, 0] = 2
    values = np.concatenate(((rgb @ cut_light.LUMA)[..., None], rgb), axis=-1).astype("<f8")
    lamps = header.replace(b"CUT1", b"CUT2 lamps")
    current = read("lamps.bin", lamps + values.tobytes())
    assert current.kind == "lamps" and current.rgb is not None and current.rgb.shape == rgb.shape
    assert np.isclose(current.shots[0, 0, 0, 0], 1.0)
    shift = cut_light.channel_shift(current.rgb[2:, 0, 0, 0], np.ones(3))
    np.testing.assert_allclose(shift[0], [20 / 3, -40 / 3, 20 / 3])
    assert np.isnan(shift[1]).all() and not shift[2].any()
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.compare([(current, current)], rgb=True)
    assert "G -13.33 pp, 1.000x light" in report.getvalue()
    assert "13.33       1       1" in report.getvalue()
    places = read("places.bin", lamps.replace(b"lamps", b"place") + values.tobytes())
    # Old and new place captures are still comparable on luminance. Don't pool different types of cut.
    assert cut_light.ratios(places, base).shape == (3, 60, 2)
    try:
        cut_light.check_pair(places, current)
    except ValueError:
        pass
    else:
        raise AssertionError("compared a lamp change with a change of place")
    try:
        cut_light.color_report(base, base.steady)
    except ValueError:
        pass
    else:
        raise AssertionError("reported RGB for an old monochrome recording")
    wrong = values.copy()
    wrong[2, 0, 0, 0, 2] *= 2
    for raw in (
        lamps + wrong.tobytes(),
        lamps + values.tobytes()[:-8],
        lamps.replace(b"lamps", b"void") + values.tobytes(),
    ):
        try:
            read("bad-color.bin", raw)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted inconsistent color or an unknown kind of cut")

    trial.seed += 1
    try:
        cut_light.ratios(trial, base)
    except ValueError:
        pass
    else:
        raise AssertionError("mismatched cut seeds accepted")
    invalid = data.copy()
    invalid[2, 0, 0, 0] = np.nan
    for raw in (b"", header + data.tobytes()[:-8], header + data.tobytes() + b"x", header + invalid.tobytes()):
        try:
            read("invalid.bin", raw)
        except ValueError:
            pass
        else:
            raise AssertionError("incomplete or extra tile data accepted")


def test_lamp_switch(root):
    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "RayTracing" / "tools"))
    import cut_light

    # Two isolated channel groups. In the first warm frame half the new
    # light arrives, with a tenth of the old still present. The other cuts are instantaneous.
    def switch_record(kind, light, other, seed=0):
        frames = np.broadcast_to(light, (5, 60, 2, 2, 3)).copy()
        if kind == "warm":
            frames[2, 0, 0, 0] = 0.5 * light + 0.1 * other
            frames[4, 40, 0, 1] += 0.2 * other  # hidden in the last window's mean
        packed = np.concatenate(((frames @ cut_light.LUMA)[..., None], frames), axis=-1)
        hdr = f"CUT2 {kind} 32 2 2 60 2 3 {seed}\n".encode()
        path = Path(root) / f"{kind}-{seed}.bin"
        path.write_bytes(hdr + packed.astype("<f8").tobytes())
        return cut_light.load(path)

    red_green, only_blue = np.array([1.0, 1.0, 0.0]), np.array([0.0, 0.0, 4.0])
    warm = switch_record("warm", red_green, only_blue)
    blue = switch_record("blue", only_blue, red_green)
    mask = warm.steady & blue.steady
    (came, left, floor), (back, stayed, _) = cut_light.switch_response(warm, blue, mask)
    assert not floor.any()
    assert came.shape == (3, 60, 4)
    np.testing.assert_allclose(came[0, 0], [0.5, 1, 1, 1])
    np.testing.assert_allclose(left[0, 0], [0.1, 0, 0, 0], atol=1e-10)
    np.testing.assert_allclose(back, 1)
    np.testing.assert_allclose(stayed, 0, atol=1e-10)
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.switch_report([(warm, blue)])
    assert "10.000%" in report.getvalue() and "4 fixed tiles" in report.getvalue()
    assert "20.0000% at cut 3, frame 40, tile (1, 0)" in report.getvalue()
    wrong_seed = switch_record("blue", only_blue, red_green, 1)
    mixed = switch_record("warm", red_green + 0.002 * only_blue, only_blue, 2)
    other = switch_record("blue", only_blue, red_green, 2)
    unlit = switch_record("warm", only_blue, red_green, 3)
    same = switch_record("blue", only_blue, red_green, 3)
    for a, b, held in [
        (blue, warm, mask),
        (warm, wrong_seed, mask),
        (warm, blue, ~mask),
        (mixed, other, mask),
        (unlit, same, mask),
    ]:
        try:
            cut_light.switch_response(a, b, held)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted a mismatched switch test")


def test_lighting_compare(root):
    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "RayTracing" / "tools"))
    import frame_capture
    import lighting_compare as compare

    folder = Path(root) / "lighting"
    folder.mkdir()
    path = folder / "check.raw"
    info = dict(frames=2, width=48, height=16, bytes_per_pixel=4, dxgi_format=24, color_space="hdr10_pq")
    (folder / "check.json").write_text(json.dumps(info), encoding="utf-8")
    np.random.default_rng(127).integers(0, 1 << 30, (2, 16, 48), dtype=np.uint32).tofile(path)
    decoded = compare.mean_light(folder, "check", (8, 0, 40, 16))
    reference = np.mean([frame[:, 8:40] for frame, _ in frame_capture.iter_frames_scrgb(folder, "check")], axis=0)
    assert np.allclose(decoded, reference @ (np.array([17.008, 57.216, 5.776])), rtol=1e-5)
    path.write_bytes(path.read_bytes()[:-4])
    try:
        compare.mean_light(folder, "check")
    except ValueError:
        pass
    else:
        raise AssertionError("Read an incomplete control")
    a = compare.tiles(np.arange(16 * 48, dtype=np.float32).reshape(16, 48))
    control, traced = a.copy(), 2 * a
    control[0, 1] *= 1.3  # changed in the game alone
    traced[0, 2] = traced[0, 2, ::-1]  # a different pattern at the same brightness
    result = compare.compare(dict(a=a, b=a, end=control, rt=traced), ["a", "b", "end"])
    assert (result["total"], result["kept"]) == (3, 1)
    assert result["steps"]["rt"]["p05_p50_p95_stops"] == [1, 1, 1]

    # The same 16 native pixels per side at 4K, with a moving patch in one control.
    info.update(frames=4, every=1)
    pair = [folder / "before", folder / "after"]
    for take in pair:
        take.mkdir()
        for label in ("a", "b", "end", "mix"):
            film = np.full((4, 16, 48), 333, dtype=np.uint32)
            if label == "end":
                film[:2, :, :16] += 50  # different mean
                film[1::2, :, 16:32] -= 8  # similar mean, visibly unstable
                film[::2, :, 16:32] += 8
            elif label == "mix":
                film[::2] += 75 if take == pair[0] else 20
            (take / f"{label}.json").write_text(json.dumps(info), encoding="utf-8")
            (film * np.uint32(0x100401)).tofile(take / f"{label}.raw")
    result = compare.temporal_pair(pair, ["mix"], ["a", "b", "end"])
    assert (result["total"], result["kept"]) == (3, 1)
    rt = result["steps"]["mix"]
    for metric in ("sd_4", "sd_16", "rms_step_16"):
        key = metric + "_p50_p90"
        assert result["steps"]["a"]["after"][key] == [0, 0]
        assert rt["before"][key][1] > rt["after"][key][1] > 0
    assert np.isclose(rt["after"]["rms_step_16_p50_p90"][0], 2 * rt["after"]["sd_16_p50_p90"][0])
    info.update(every=2)
    (pair[1] / "mix.json").write_text(json.dumps(info), encoding="utf-8")
    try:
        compare.temporal_pair(pair, ["mix"], ["a", "b", "end"])
    except ValueError:
        pass
    else:
        raise AssertionError("Accepted a non-consecutive sequence")


def test_lighting_timing(root):
    import bench_lighting
    import cabin_sweep

    game_settings = cabin_sweep.lighting_settings("game")
    assert game_settings["Enabled"] == game_settings["Capture"] == "0"
    for mode, high in (("default", False), ("rt", False), ("rt", True), ("pt", False), ("pt", True)):
        settings = cabin_sweep.lighting_settings(mode, high)
        assert settings["LightingMode"] == ("2" if mode == "pt" else "1")
        assert settings["AoRadius"] == "90" and settings["AoStrength"] == "0.80"
        assert settings["RtGi"] == settings["RtReflections"] == ("1" if mode == "rt" else "0")
        assert settings["BouncedLight"] == "1.00"
        assert all(v == str(int(high)) for k, v in settings.items() if k.endswith("Quality"))

    # Roll across midnight. The cut sequence runs from shot 6 to shot 27.
    times = [0, 13400, 29700, 35900, 39910, 43910, 45580, 47550, 49730]
    times.extend(49730 + i * 3400 for i in range(1, 14))
    log = ""
    for t in times:
        sec, ms = divmod(t, 1000)
        log += f"{time.strftime('%H:%M:%S', time.gmtime(86360 + sec))}:{ms:03d} {check_cabin.CUT}\n"
    start = {"qpc": 11000, "frequency": 1000, "seconds": 86360}
    end = {"qpc": 121000, "frequency": 1000, "seconds": 70}
    data = dict(mode="rt", quality=True, start=start, end=end)
    path = Path(root) / "flight.csv"
    header = "TimeInQPC,MsBetweenPresents,SwapChainAddress,PresentMode,MsGPUBusy\n"
    rows = [f"{i + 11000},25,primary,Hardware Composed: Independent Flip,18\n" for i in range(0, 110000, 25)]
    path.write_text(header + "".join(rows))
    result = bench_lighting.measure(path, data, log)
    assert result["fps"] == 40 and result["profile"] == "rt-quality" and result["p99_ms"] == 25
    assert result["gpu_busy_median_ms"] == 18 and result["median_ms"] == result["p95_ms"] == 25
    odd = [r.replace("Hardware Composed:", "Hardware:") for r in rows]  # the other kind of independent flip
    path.write_text(header + "".join([*rows[:900], *odd[900:902], *rows[902:]]))
    assert bench_lighting.measure(path, data, log)["fps"] == 40
    for invalid in (
        [*rows[:900], *odd[900:912], *rows[912:]],
        rows[:-600],
        rows[:1000] + rows[1001:],
        [*rows, rows[-1].replace("primary", "other")],
        [*rows[:900], rows[900].replace("Independent Flip", "Copy"), *rows[901:]],
        [*rows[:900], rows[900].replace(",18", ",nan"), *rows[901:]],
    ):
        path.write_text(header + "".join(invalid))
        try:
            bench_lighting.measure(path, data, log)
        except ValueError:
            continue
        raise AssertionError("Invalid flight timing accepted")


def test_lighting_key():
    import check_lighting_key as key

    def make_log(start_off):
        lines = []

        def event(offset, message):
            stamp = time.strftime("%H:%M:%S", time.gmtime(86390 + offset))
            lines.append(f"{stamp}:000 {message}\n")

        for state in range(5):
            on = (state % 2 == 1) == start_off
            at = 14 * state
            if state:
                event(at, "Ray Reconstruction on." if on else "Ray Reconstruction off: the game's DLSS")
                if on:
                    event(at + 1, "Ray Reconstruction runs: ray tracing available")
                    event(at + 2, "Our scene started fitting the view:")
                if start_off and state == 1:
                    event(at + 5, "DLSS this window: 9800 evaluations, 600 by Ray Reconstruction")
            if not start_off or state:
                for i in range(6, 10):
                    event(at + i, f"DLSS this window: 50 evaluations, {50 if on else 0} by Ray Reconstruction")
                    event(at + i, "The frame: 20.0 ms a present")
                    event(at + i, f"GPU time of our work: {5.0 if on else 0.0} ms a present")
        return "".join(lines)

    for off in (False, True):
        log = make_log(off)
        assert not key.judge(log, off)[0]
        assert not key.judge(
            log.replace("started fitting the view:", "fits the view: judged to fit 1 times this window"), off
        )[0]
        for bad in (
            log.replace(" 0.0 ms a present", " 5.0 ms a present", 1),
            log.replace(" 0 by Ray Reconstruction", " 1 by Ray Reconstruction", 1),
            log.replace(" 50 by Ray Reconstruction", " 51 by Ray Reconstruction", 1),
            log.replace(" 50 evaluations", " 0 evaluations", 1),
            log.replace("Ray Reconstruction runs:", "missing", 1),
            log.replace("Our scene started fitting the view:", "missing", 1),
            log.replace("GPU time of our work:", "missing"),
        ):
            assert key.judge(bad, off)[0]
    assert key.judge("23:59:59:000 Ray Reconstruction: first evaluation\n" + make_log(True), True)[0]
    # A ready renderer still shows game lighting while the newly captured geometry is incomplete.
    delayed = make_log(True).replace("00:00:06:000 Our scene", "00:00:09:000 Our scene", 1)
    failures, states = key.judge(delayed, True)
    assert failures == ["press 1: no confirmed fit within 4 s"]
    assert any("fit confirmed after 5.00 s" in name for name, *_ in states)


def test_scene_log(root):
    """How our scene did by a log's lines: windows added up, the worst kept, the sky's last colour."""
    judged = (
        "Our scene {} the view: judged to fit {} times this window, not to {}; the last judgement's {} points nearer "
        "than 100 m: ours within 1% {}, nearer {}, farther {}, no hit {}; 0 seen past\n"
    )
    pools = (
        "Capture: 40 groups (0 new, {0} dropped; kept out of their slots 0, dropped from them unseen too long 0, for "
        "room {0}), 38 in use, 0 building; in use: copies 0.0 of 128 MB, soup {1} of 511 MB, BLAS memory 413 of 1024 "
        "MB, status words 0; copy requests 26, done 5 (sizes differ 0, no room {2}, no status word 0)\n"
    )
    ambient = "Ambient light ours. The sky {} 1.24e+04 1.96e+04 nits{} (over the window 1-2)\n"
    os.makedirs(root)
    log = os.path.join(root, "tour.log")
    with open(log, "w", encoding="utf-8") as out:
        out.write(judged.format("does not fit", 0, 10, 2000, 1000, 0, 1000, 0) + pools.format(1, 200, 3))
        out.write(judged.format("fits", 90, 0, 1000, 990, 10, 0, 0) + pools.format(2, 262, 4))
        out.write("video memory: budget 15227 MB, in use 12664 MB\nvideo memory: budget 15227 MB, in use 9000 MB\n")
        out.write(ambient.format("900", "") + ambient.format("8.36e+03", " (as the picture shows it)"))
    s = scene_log.read(log)
    assert (s.fit, s.unfit, s.soup, s.blas, s.sizes) == (90, 10, 262, 413, ("511", "1024")), s
    assert (s.dropped, s.no_room, s.groups, s.video) == (3, 7, 38, 12664), s
    assert (max(s.farther), max(s.nearer), max(s.missed)) == (0.5, 0.01, 0.0), s
    assert s.sky == "sky 8,360 12,400 19,600 nits (as the picture shows it)", s.sky
    assert "90.0%" in scene_log.describe("tour", s)
