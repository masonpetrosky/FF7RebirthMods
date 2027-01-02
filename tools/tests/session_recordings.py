"""Offline recordings checks run by test_session_tools.py."""

import contextlib
import hashlib
import io
import json
import sys
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_cabin
import check_place


def test_grain():
    import chapter_tour as tour
    import numpy as np

    y, x = np.mgrid[0:512, 0:768].astype(np.float32)
    shapes = 0.02 * (1 + 0.6 * np.sin(x / 10))
    weave = shapes * (1 + 0.2 * np.sin(x * 1.3))  # its finest detail along its shapes
    streaks = np.where(x < 384, shapes * (1 + 0.4 * np.sin(y * 1.3)), weave)  # and across them, on the left
    clean, _ = tour.grain_of(np.repeat(weave[..., None], 3, axis=2))
    share, (at, _) = tour.grain_of(np.repeat(streaks[..., None], 3, axis=2))
    assert clean < 0.02, clean
    assert share > 0.25, share
    assert at < 384, at


def test_forest_log(root):
    from measurements import forest_log

    folder = Path(root) / "forest"
    folder.mkdir()
    clock = folder / "film.csv"
    clock.write_text("# unfilmed, counter 10000000 a second\n")

    def block(i):
        camera = f"{35700 + 80 * i} -19000 540" if 1 <= i <= 12 else "-103800 -204000 3700"
        return (
            f"23:59:{i:02d}:050 ADDON: 30 frames in 1.0 s. Per frame: culling 3.0. video memory: budget 14000 MB, in use 12000 MB.\n"
            f"Camera at {camera}, heading 4.0\n"
            "judged to fit 30 times this window, not to 0\n"
            "held 70000 of the 70000 control points\n"
            "Frame spikes: 0 of 30 presents came later than 50 ms (their time over those medians 0 ms in all; the slowest present 40.1 ms, the mean 33.31)\n"
            "SampleGIs at most 15 drawn and 18 kept\n"
            "GPU time of our work: 20.000 ms a present (scenes at the light draws 0.400, our ambient light's 13.500: other passes, direct light 5.100)\n"
        )

    text = "slDLSSGSetOptions frame=1 mode=0 result=0\n" + "".join(block(i) for i in range(14))
    log = folder / "ReShade.log"
    log.write_text(text)
    rows, airfield = forest_log.forest(text)
    assert len(rows) == 12 and airfield.camera[0] == -103800
    with contextlib.redirect_stdout(io.StringIO()) as output:
        forest_log.report(folder)
    assert "interior: 9 windows" in output.getvalue() and "direct 5.100" in output.getvalue()
    for bad in (
        text.replace("mode=0", "mode=1"),
        text.replace(block(6), ""),
        text.replace(block(0), ""),
        text.replace("held 70000", "held 69999"),
        text.replace("not to 0", "not to 1"),
        text.replace("direct light", "other light"),
        text.replace("Camera at 36180", "Camera at 0"),
    ):
        log.write_text(bad)
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                forest_log.report(folder)
        except ValueError:
            continue
        raise AssertionError("Accepted compromised forest timing")


def test_moving_grain():
    import cv2
    import numpy as np
    from measurements import helicopter_fg as fg
    from measurements import moving_grain as grain

    log = (
        "23:59:54:000 A new shot: 3 lamps drawn, 3 kept, 3 of the last shot\n"
        "00:00:03:740 A new shot: 2 lamps drawn, 2 kept\n"
    )
    assert fg.cut_time(log) == 3740
    camera_times = ("23:59:44:420", "23:59:48:050", "23:59:51:320", "23:59:54:000", "00:00:03:742")
    camera = "".join(f"{clock} Ray Reconstruction: a camera cut; test\n" for clock in camera_times)
    assert list(fg.approaches(fg.rr_cuts(camera)[:-1])) == [3]
    assert fg.window_cut(camera) == fg.window_cut(camera + log) == 3742
    with np.testing.assert_raises_regex(ValueError, "single helicopter"):
        fg.window_cut(camera + camera)
    with np.testing.assert_raises_regex(ValueError, "single helicopter"):
        fg.window_cut(camera.replace("48:050", "48:350"))
    with np.testing.assert_raises_regex(ValueError, "duration"):
        fg.window_cut(camera.replace("03:742", "04:010"))
    with np.testing.assert_raises_regex(ValueError, "disagree"):
        fg.window_cut(camera.replace("03:742", "03:802") + log)
    originals = np.arange(3 * 8 * 8, dtype=np.uint32).reshape(3, 8, 8)
    displayed = np.repeat(originals, 2, axis=0) | np.uint32(0xC0000000)
    displayed[::2, 4, 5] ^= 1  # outside the sparse candidate key
    hits = fg.source_matches(originals, displayed)
    np.testing.assert_array_equal(hits, [-1, 0, -1, 1, -1, 2])
    pairs = np.arange(6).reshape(3, 2)
    np.testing.assert_array_equal(fg.source_positions(hits, pairs), [1, 1, 1])
    assert np.all(fg.source_matches(np.repeat(originals, 2, axis=0), displayed) == -1)
    flat = np.full((1, 100, 100), 20, np.uint32)
    rounded = np.repeat(flat, 3, axis=0)
    rounded[0, 0, 0] += 1 << 20
    rounded[1, 0, 0] += 2
    rounded[2, 0, :2] -= 1
    np.testing.assert_array_equal(fg.source_matches(flat, rounded), [0, -1, -1])
    for invalid in ([0, 0, -1, 1, -1, 2], [-1, 0, -1, 2, -1, 1], [-1, -1, -1, 1, -1, 2]):
        try:
            fg.source_positions(np.array(invalid), pairs)
        except ValueError:
            continue
        raise AssertionError("Accepted ambiguous source frames")
    clock = np.concatenate([30 * i + np.arange(rate) * 2 for i, rate in enumerate([4, 4, 4, 6, 6, 6, 6])])
    groups = fg.bursts(clock, clock, 0, 200)
    assert len(groups[4]) == 2 and len(groups[6]) == 3
    np.testing.assert_array_equal(groups[6][0], np.arange(12, 18))
    for invalid in (clock[::-1], np.delete(clock, [4, 5, 6]), clock[5:10]):
        try:
            fg.bursts(invalid, invalid, 0, 200)
        except ValueError:
            continue
        raise AssertionError("Accepted interrupted burst capture")

    # Slide textured scenery by one motion cell. A patch in the top left changes independently of the pan.
    rng = np.random.default_rng(42)
    scene = cv2.resize(rng.integers(32, 192, (60, 96), dtype=np.uint8), (768, 480))
    moving = np.roll(scene, 8, axis=1)
    noisy = moving.copy()
    noisy[48:240, 48:240] = rng.integers(32, 192, (192, 192), dtype=np.uint8)
    pictures = [(0, 0, scene), (1, 1 / 60, moving), (2, 2 / 60, noisy)]
    clean, dirty = grain.measure(pictures, (48, 48, 192, 192), wall=(336, 48, 96, 96))
    assert clean["change"] < grain.CABIN_LIMIT, clean
    assert dirty["change"] > 20 and dirty["peak"] > 20 and dirty["x"] < 240 and dirty["y"] < 240, dirty
    assert dirty["wall_change"] < grain.CABIN_LIMIT, dirty
    portraits = [dict(frame=i, step=1, luma=70, detail=4, change=2) for i in range(1, 90)]
    assert grain.portrait_metrics(portraits, 0) == [70, 4, 2, 2]
    for bad in (
        portraits[::3],
        portraits[:24] + portraits[30:],
        [dict(r, change=0) for r in portraits],
        [dict(r, luma=16) for r in portraits],
        [*portraits[:-1], dict(portraits[-1], step=20)],
    ):
        try:
            grain.portrait_metrics(bad, 0)
        except ValueError:
            continue
        raise AssertionError("Scored a missing or interrupted portrait")
    # Bracket the limit with the four-ray wall and the visibly noisy two-ray wall in Chapter 14.
    assert 0.55 <= grain.CABIN_LIMIT < 1.48
    cut = 1440
    rows = [
        dict(frame=i, seconds=i / 60, step=20 if i == cut else 1, luma=70, wall_luma=40) for i in range(1200, cut + 30)
    ]
    assert [r["frame"] for r in grain.panel(rows)] == list(range(1260, 1296))
    assert [r["frame"] for r in grain.panel(rows, wall=True)] == list(range(1293, 1314))
    assert [r["frame"] for r in grain.panel(rows, beam=True)] == list(range(1262, 1287))
    try:
        grain.panel(rows[:66] + rows[71:], beam=True)
    except ValueError:
        pass
    else:
        raise AssertionError("Scored an interrupted beam crossing")
    delayed = [dict(r, frame=r["frame"] + 120, seconds=r["seconds"] + 2) for r in rows]
    assert [r["frame"] for r in grain.panel(delayed, near=26)] == list(range(1380, 1416))
    for missing in (
        delayed,  # outside the default cut search
        rows[:200],  # no cut
        rows[72:],  # missed the beginning of the ceiling
        rows[:75] + rows[83:],  # froze in the middle
        [dict(row, luma=16) for row in rows],
        [*rows, rows[240]],
    ):
        try:
            grain.panel(missing)
        except ValueError:
            continue
        raise AssertionError("Scored a film without a visible panel and one unique cut")

    # Include the first new picture's brightness but never score cross-shot detail.
    view = [
        dict(
            frame=cut + i,
            seconds=(cut + i) / 60,
            step=20 if i == 0 else 1,
            luma=80 - i,
            wall_luma=16,
            change=70 if i == 0 else 0.5,
            wall_change=0,
        )
        for i in range(0, 60, 2)
    ]
    rail, edge = grain.closeup_metrics(*grain.closeup(view))
    np.testing.assert_allclose(rail[1], [80, 70, 60, 40, 25])
    assert rail[2:] == (2, 0.5) and edge[2:] == (0, 0)
    for broken in (view[:-1], view[1:], view[:10] + view[12:], [*view, view[-1]]):
        try:
            grain.closeup(broken)
        except ValueError:
            continue
        raise AssertionError("Scored a partial or repeated close-up")

    image = np.full((940, 3840), 16, dtype=np.uint8)
    assert np.isnan(grain.track_rail(image)).all()
    for x in (3660, 3760):
        image[:, :x] = 38
        seam, level = grain.track_rail(image)
        assert abs(seam - x) <= 10 and level == 38


def test_dots():
    import chapter_tour as tour
    import numpy as np

    y, x = np.mgrid[0:256, 0:384].astype(np.float32)
    rgb = np.repeat((0.05 * (1 + 0.5 * np.sin(x / 5) * np.sin(y / 5)))[..., None], 3, axis=2)
    assert len(tour.dots_of(rgb)) == 0
    rgb[60, 100] = rgb[200, 301] = 0.4
    rgb[100:140, 200:240] = 0.4  # (a lit thing is no dot)
    assert sorted(map(tuple, tour.dots_of(rgb).tolist())) == [(100, 60), (301, 200)]


def test_opening(root):
    import chapter_tour as tour
    import numpy as np

    folder = Path(root) / "opening"
    folder.mkdir()
    (folder / "FF7RebirthMods.addon64").write_bytes(b"abc")
    profile = folder / "ff7rebirthdevice.sav"
    profile.write_bytes(b"profile")
    request = tour.argparse.Namespace(
        folder=folder, chapter=2, mode="pt", quality=False, ini=["PathQuality=0"], device_profile=profile
    )
    addon = folder / "FF7RebirthMods.addon64"
    with (
        patch.object(
            sys,
            "argv",
            [
                "chapter_tour.py",
                "opening",
                str(folder),
                "2",
                "pt",
                "--addon",
                str(addon),
                "--device-profile",
                str(profile),
            ],
        ),
        patch.object(tour.check_place, "replay", return_value=False) as replay,
    ):
        assert tour.main() == 1
        assert replay.call_args.kwargs == dict(addon=addon, device_profile=profile)
    with patch.object(tour.game, "GAME_DIR", str(folder)):
        tour.note_opening(request, "cuts:4:1:cuts=2,pt_debug=2")
        try:
            tour.note_opening(request, "cuts:4:1:cuts=2")
        except FileExistsError:
            pass
        else:
            raise AssertionError("overwrote the earlier capture request")
    assert json.loads((folder / "opening_request.json").read_text()) == {
        "chapter": 2,
        "mode": "pt",
        "quality": False,
        "ini": ["PathQuality=0"],
        "sequence": "cuts:4:1:cuts=2,pt_debug=2",
        "addon_sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "device_profile_sha256": hashlib.sha256(b"profile").hexdigest(),
    }
    meta = dict(
        width=64,
        height=32,
        bytes_per_pixel=4,
        frames=4,
        cuts=2,
        every=1,
        scale=1,
        dxgi_format=24,
        color_space="hdr10_pq",
    )
    (folder / "cuts.json").write_text(json.dumps(meta), encoding="utf-8")
    raw = folder / "cuts.raw"
    raw.write_bytes(np.random.default_rng(4).bytes(64 * 32 * 4 * 4))
    whole = tour.film.frame(meta, raw, 64 * 32 * 4, 2)
    crop = tour.film.frame(meta, raw, 64 * 32 * 4, 2, (14, 3, 45, 28))
    np.testing.assert_array_equal(crop, whole[3:28, 14:45])
    # HDR10 neutral code 520 is about 100 nits, independent of the game's paper white.
    packed = np.array([520 | (520 << 10) | (520 << 20)], dtype=np.uint32)
    neutral = tour.film.decode_frame_to_scrgb(packed, 1, 1, 24, "hdr10_pq")
    np.testing.assert_allclose(tour.luminance_nits(neutral), 100, atol=1)
    dots = np.zeros((32, 32, 3), dtype=np.float32)
    dots[8, 8] = 1.5 / 80
    dots[20, 20] = 2.5 / 80
    np.testing.assert_array_equal(tour.dots_of(dots), [[20, 20]])
    region = dict(meta, width=1536, height=570, crop=[2304, 630, 3840, 1200])
    hair_box = (2400, 943, 2770, 1144)
    assert tour.inn_patch(region, hair_box) == (96, 313, 466, 514)
    panel = np.full((80, 270), 2.0)
    panel[:, 193] = 0.1
    panel[:, 211:225] = 3.0
    assert tour.door_panel(panel, 190) == (193, 3.0, 2.0)
    panel[:, 193] = 2.0
    panel[:, 194] = 0.1
    assert tour.door_panel(panel, 193) == (194, 3.0, 2.0)
    # A delayed jump at the jamb missed the old panel comparison. Ignore the trim just beyond it.
    panel[:, 114:124] = 10.0
    assert tour.jamb_light(panel, 194) == 2.0
    panel[:, 124:134] = 6.0
    assert tour.jamb_light(panel, 194) == 6.0
    index, ratio = tour.edge_rise([0.907, 0.856, 0.828, 2.551, 3.173, 3.224])
    assert index == 3 and 3.07 < ratio < 3.09
    assert tour.edge_rise([0.863, 0.809, 0.763, 0.733])[1] <= 1.25
    with np.testing.assert_raises(ValueError):
        tour.edge_rise([0.0, 1.0])
    assert tour.door_panel(panel, 193) == (194, 3.0, 2.0)
    # The game lights the recess. The darker patch on the opposite side of the bevel is a false match.
    shallow = np.ones_like(panel)
    shallow[:, 180] = 0.81
    shallow[:, 184] = 1.8
    shallow[:, 196] = 0.85
    assert tour.door_panel(shallow, 190, bevel=True) == (196, 1.0, 1.0)
    # Median channel shares, not mean brightness or a ratio taken before the median.
    hair = np.array([[[1.0, 2.0, 1.0], [1.0, 2.0, 1.0], [1.0, 30.0, 1.0]]])
    np.testing.assert_allclose(tour.hair_sample(hair), (80 * 1.7152, 50))
    for fn, values in (
        (tour.door_panel, (np.ones_like(panel), 193)),
        (tour.door_panel, (panel, 182)),
        (tour.jamb_light, (panel, 69)),
        (tour.door_panel, (shallow, 190)),
        (tour.door_panel, (np.ones_like(panel), 190, True)),
        (tour.hair_sample, (np.zeros_like(hair),)),
        (tour.inn_patch, (dict(region, color_space="srgb"), hair_box)),
        (tour.inn_patch, (region, (100, 943, 2770, 1144))),
    ):
        with np.testing.assert_raises(ValueError):
            fn(*values)
    times = folder / "cuts.times.txt"
    valid = "0 100 a 1\n1 101 b 1\n2 102 c 2\n3 103 d 2\n"
    times.write_text(valid, encoding="utf-8")
    assert tour.burst(folder, "cuts", 2)[-1] == [2, 3]

    def rejected(cut):
        try:
            tour.burst(folder, "cuts", cut)
        except ValueError:
            return
        raise AssertionError("Incomplete or disordered shot accepted")

    rejected(3)
    for bad in (valid[:-10], valid.replace("103", "102"), valid.replace("d 2", "d 1"), valid.replace("c 2", "c 1")):
        times.write_text(bad, encoding="utf-8")
        rejected(2)
    times.write_text(valid, encoding="utf-8")
    raw.write_bytes(raw.read_bytes()[:-1])
    rejected(2)

    # The one moving 12 pixels survives. A 9 x 9 flash is too big to be a speck but still needs reporting.
    last = np.zeros((90, 128), dtype=np.float32)
    now = np.zeros_like(last)
    last[8, 8] = last[8, 40] = last[8, 64] = last[8, 112] = last[40:49, 40:49] = 0.125
    now[8, 124] = 0.125
    delta = tour.disappearing(last, now)
    assert tour.largest_patch(delta, (32, 96)) == (81, (72, 136))
    assert tour.largest_patch(tour.disappearing(last, last), (0, 0)) == (0, None)
    assert tour.largest_patch(np.eye(3), (8, 6)) == (3, (8, 6))
    assert tour.largest_patch(np.ones((4, 5)), (0, 0)) == (20, (0, 0))
    assert tour.count_spots(last, now, (0, 0)) == ([3], [84], [0.125], [84])
    assert tour.count_spots(last, now, (0, 0), 32) == ([3, 1, 1], [84, 82, 1], [0.125] * 3, [84, 82, 1])
    assert tour.count_spots(last, last, (0, 0), 32) == ([0, 0, 0], [0] * 3, [0.0] * 3, [0] * 3)
    last[8, 40] = 0
    assert tour.count_spots(last, now, (32, 0), 32)[0] == [2, 0, 1]
    last[8, 8] = 0.09
    _, area, peak, severe = tour.count_spots(last, now, (32, 0), 32)
    assert area == [83, 0, 82] and severe == [82, 0, 81]
    assert peak == [0.125, 0, 0.125]
    _, area, peak, _ = tour.count_spots(last[:32, :32], now[:32, :32], (32, 0), 32)
    assert area == [1, 0, 1] and np.isnan(peak[1]) and abs(peak[2] - 0.09) < 1e-6
    # Bright rims must not push either mean up. Swap square parity with the capture origin.
    levels = np.full((32, 64), 400.0)
    levels[6:26, 6:26] = 2
    levels[6:26, 38:58] = 5
    levels[6:16, 6:26] = 4
    pq = tour.film.pq_encode(levels)
    np.testing.assert_allclose(tour.square_means(pq, (32, 0), 32), [5, 3])
    assert np.isnan(tour.square_means(pq[:, :32], (0, 0), 32)[1])
    samples = [last, last.copy(), now, now, last]
    assert [i for i, _ in tour.distinct_frames(enumerate(samples))] == [0, 2, 4]
    with np.testing.assert_raises(ValueError):
        list(tour.distinct_frames(enumerate(samples[:2])))

    # The endpoints agree, but the third distinct frame goes dark. Keep its actual present index.
    means = [(0, 4), (1, 4.5), (3, 2), (4, 4), (6, 4), (7, 10)]
    assert tour.cut_drift(means) == (0, 3, -50)
    assert tour.cut_drift([(0, 5), *means[1:]]) == (25, 3, -50)
    assert tour.cut_drift(means[:4]) is None
    assert tour.cut_drift([*means[:4], (5, 0)]) is None
    assert tour.cut_drift([(0, np.nan), *means[1:]]) is None


def test_cabin_cut():
    # Extra reset before the sequence, midnight during it, then a cut after it.
    clocks = (
        "23:59:29:000",
        "23:59:41:000",
        "23:59:44:820",
        "23:59:47:340",
        "23:59:49:850",
        "23:59:51:840",
        "23:59:55:520",
        "00:00:00:860",
        "00:00:07:191",
    )
    lines = [f"{clock} {check_cabin.CUT}\n" for clock in clocks]

    def find(frames):
        return check_cabin.find_shot("".join(frames), (3.82, 2.50, 2.50, 2.00, 3.67, 5.35))

    assert find(lines[:7]) is None
    assert find(lines) == (8, 0.86)
    assert find(lines[1:]) == (7, 0.86)


def test_cabin_pulses():
    from unittest.mock import patch

    import cabin_sweep as sweep
    import numpy as np

    # A millisecond clock can repeat even as QPC advances. Keep both frames.
    pair = [(10000, "23:59:59:999"), (11760, "23:59:59:999")]
    values = sweep.capture_times([*pair, (22000, "00:00:00:011")], 1000000, 0)
    np.testing.assert_allclose(values, [-0.001, -0.001, 0.011])
    for invalid in [(11760, "00:00:00:000"), (12000, "23:59:59:998"), (12000, "00:00:00:030")]:
        with np.testing.assert_raises(ValueError):
            sweep.capture_times([*pair, invalid], 1000000, 0)

    for message, expected in (
        ("; Ray tracing, GI Performance, reflections Performance,", "RT Performance"),
        ("; Path tracing, Quality, 8192 probes", "PT Quality"),
        ("older path tracer", "PT"),
    ):
        with patch.object(Path, "read_text", return_value=message):
            assert sweep.label(Path("test")) == expected

    # Match a translated patch from a compact run against the same scene
    # recorded one sample per 2x2 display pixels. A closer pattern beyond
    # the next cut must never win.
    pq = np.random.default_rng(1).integers(200, 450, (540, 960), dtype=np.uint32)
    target = pq | (pq << 10) | (pq << 20)
    high = target.repeat(2, 0).repeat(2, 1)
    crops = (420, 310, 472, 336)
    times, cuts = np.array([1.0, 1.09, 1.11]), {20: 0.0, 21: 1.1}
    fixed = sweep.aligned((high[None], times[:1], cuts), 20, 1.0, crops)
    trial = np.stack([target[::-1], np.roll(target, (-8, 15), axis=(0, 1)), target])
    shifted = sweep.aligned((trial, times, cuts), 20, 1.0, crops, fixed)
    assert shifted is not None and fixed is not None
    assert shifted[0] == times[1] and shifted[1] > 0.999 and shifted[2] == fixed[2]
    assert sweep.aligned((trial[-1:], times[-1:], cuts), 20, 1.0, crops, fixed) is None

    # The title can add a cut. Neither a decode before the suspect shot nor a truncated run counts.
    for lead in (0, 1):
        times = [0, 4, 8, 9.67, 11.64, 13.82]
        stamps = ([0] * lead) + times + list(range(15, 28))
        cuts = [
            f"00:00:{int(t):02}:{round(1000 * (t % 1)):03} {sweep.cabin.CUT} mark{i - lead + 9}\n"
            for i, t in enumerate(stamps)
        ]
        log = "".join(cuts) + (check_place.WINDOW + "\n") * 9
        assert not sweep.river_log(log)
        tail = sweep.river_log(log + check_place.WINDOW)
        assert "mark18" not in tail and "mark19" in tail and "mark27" in tail

    group = sweep.STREAM_GROUP
    river = (
        log
        + check_place.WINDOW
        + f"\nDecode match {group} at present 9102, base element 0, request #0 of 1, "
        + "entries 19189 grid 19189x1, stored 1080562 stale 0.\n"
        + f"Group {group}: 63 of 63 prefabs have a BLAS (64.0 MB)."
    )
    with contextlib.redirect_stdout(io.StringIO()):
        assert sweep.river_ready(river)
        assert not check_place.full_decode(sweep.river_log(river), group)
        assert sweep.river_ready(
            river.replace("#0 of 1", "#31 of 32").replace("19189 grid 19189x1", "65537 grid 32769x2")
        )
        for key, invalid in (
            ("63 of 63", "62 of 63"),
            ("base element", "shadow element"),
            ("#0 of 1", "#1 of 1"),
            ("19189x1", "19188x1"),
            ("1080562", "0"),
            ("stale 0", "stale 1"),
            (group, "deadbeef"),
        ):
            assert not sweep.river_ready(river.replace(key, invalid))

    # Neutral PQ samples. A flash may span two frames, unlike a sustained lighting change.
    raw = np.zeros((6, 96, 144), np.uint32)
    times = np.arange(6) / 10
    raw[2:4] = 512 * (1 + 1024 + 1024**2)
    assert [i for i, _, _ in sweep.bright_pulses(raw, times)] == [2, 3]
    assert not list(sweep.bright_pulses(raw, times * 5))
    raw[4:] = raw[2]
    assert not list(sweep.bright_pulses(raw, times))

    # At a cut, compare the first frame only with the new shot. Reject sparse and partial evidence.
    bright = 960 * (1 + 1024 + 1024**2)
    burst = np.full_like(raw, raw[-1])
    burst[0] = bright
    assert [i for i, _, _ in sweep.bright_pulses(burst, times / 3)] == [0]
    assert not list(sweep.bright_pulses(burst, times))
    assert not list(sweep.bright_pulses(burst, times / 3 + 0.2))
    burst[:] = bright
    assert not list(sweep.bright_pulses(burst, times / 3))

    # A single bright or dark frame too small for the broad pulse test.
    burst[:] = 450 * (1 + 1024 + 1024**2)
    burst[0] = 480 * (1 + 1024 + 1024**2)
    assert not list(sweep.bright_pulses(burst, times / 4))
    change = sweep.first_step(burst, times / 4)
    assert change is not None and change[0] > 0.25 and abs(change[1]) < 1e-6
    assert sweep.first_step(burst, times / 4 + 0.02) is None and sweep.first_step(burst, times) is None
    burst[0] = 420 * (1 + 1024 + 1024**2)
    change = sweep.first_step(burst, times / 4)
    assert change is not None and change[0] < -0.25
    burst[:] = 0
    assert sweep.first_step(burst, times / 4) is None
    # A legitimate change at a cut must not hide a one-present flash inside the next shot.
    raw[2] = 0
    shot = (raw, times, {14: 0, 15: 0.3, 16: 0.6})
    assert sweep.check_pulses("test", shot, range(14, 16), step=9)
    raw[4] = 960 * (1 + 1024 + 1024**2)
    assert not sweep.check_pulses("test", shot, range(14, 16), step=9)

    # Loading and the first change of scene come before the cabin. A shorter
    # recording cannot qualify the whole route, even if all cabin checks pass.
    times = np.arange(-1, 481) * 0.05
    raw = np.zeros((len(times), 18, 18), np.uint32)
    cuts = {i: i - 4 for i in range(4, 28)}
    with patch.object(sweep, "load", return_value=(raw, times, cuts)):
        assert sweep.check_flashes(None, True, approach=True)
        raw[61] = bright
        assert sweep.check_flashes(None, True)
        assert not sweep.check_flashes(None, True, approach=True)
    with patch.object(sweep, "load", return_value=(raw[2:], times[2:], cuts)):
        assert not sweep.check_flashes(None, True, approach=True)

    # A log can reach the river after the actual recording ended. The long check needs footage
    # past the late cabin cut, while the short recording intentionally finishes earlier.
    for stop in (19, 26, 27):
        seconds = np.arange(0, stop - 14 + 0.1, 0.2)
        frames = np.zeros((len(seconds), 18, 18), np.uint32)
        marks = {n: n - 14 for n in range(14, 28)}
        with patch.object(sweep, "load", return_value=(frames, seconds, marks)):
            assert sweep.check_flashes(Path("test"))
            assert sweep.check_flashes(Path("test"), require_river=True) == (stop == 27)


def test_cabin_trial():
    import cabin_trial as trial
    import numpy as np

    source = (trial.ROOT / "RayTracing/src/indirect/path_indirect.hlsl").read_text(encoding="utf-8")
    cases = json.loads((trial.ROOT / "tools/cabin_trial.json").read_text())
    generated = trial.shader(source, cases, 3)
    assert generated.count(trial.ANCHOR.removeprefix("const ")) == 1 and "^ 3u" in generated
    assert "trial != 0u || known.w > 0" in generated
    assert generated.index("trial == 3u") < generated.index("(estimate - kNeutralAlbedo) * unlearned")
    try:
        trial.shader(source.replace(trial.ANCHOR, ""), cases, 0)
    except ValueError:
        pass
    else:
        raise AssertionError("A stale trial template must fail before building")

    frames = np.zeros((3, 432, 552), np.float32)
    whole, torso, sites = trial.scores(frames, 0)
    with contextlib.redirect_stdout(io.StringIO()) as output:
        trial.report({"cases": cases, "rotation": 0}, np.arange(3), whole, torso, sites, np.array([0]))
    assert "Inconclusive" in output.getvalue()
    frames[1] = 1
    _, torso, sites = trial.scores(frames, 0)
    assert np.all(sites > 0) and np.array_equal(torso[0], sites)
    frames[1] = 0
    # (2208, 864) is the centre of an odd-row, even-column square. Exclude the nearby edge.
    frames[1, 216, 336] = 1
    frames[1, 216, 320] = 1
    for rotation in range(4):
        _, torso, _ = trial.scores(frames, rotation)
        assert torso.sum() == 1 and torso[0, 2 ^ rotation] == 1


def test_sdr_picture():
    import numpy as np
    from sdr_picture import to_sdr

    # (A fire of three strengths, the middle one over white; white; what an HDR screen can no more than show.)
    nits = np.array([[40, 11, 1], [600, 165, 15], [990, 272, 25], [203, 203, 203], [1000, 1000, 1000], [-5, 0, 0]])
    levels = to_sdr(nits / 80.0).astype(float)
    linear = np.where(levels <= 10, levels / 255 / 12.92, ((levels / 255 + 0.055) / 1.055) ** 2.4)
    assert np.all(np.abs(linear[:3, 1] / linear[:3, 0] - 0.275) < 0.01), "a fire changes its colour in our pictures"
    assert linear[0, 0] < linear[1, 0] < linear[2, 0] and np.all(levels[4] == 255) and np.all(levels[5] == 0)
    assert abs(linear[3, 0] - 0.52) < 0.01
