"""The session tools' own decisions, tested with no game and no Steam: python tools/tests/test_session_tools.py

game.py      Steam's console log read into launches (the launch of 2026-12-09 that stood two minutes at an install
             script, with a second request made meanwhile); which running game is this script's to close
route_ab.py  an arm's addon=FILE change on a made-up game folder (made, undone, put back after a killed batch, never
             over a file something else wrote); an arm's fresh=PATH (the kept file away for the run and back after
             it, the run's own deleted, after a killed batch too); a run PresentMon recorded nothing of, listed by the
             ray tracing's Frame spikes lines; an arm's toggles
compare_film.py  where a chapter's opening begins in a log full of cuts
"""

import os
import shutil
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import game
import route_ab
import session_launch
import session_lighting
import session_recordings
import session_routes
import session_timing
import test_lighting_checks


def main():
    # The Windows mutex is keyed by save roots, independently of LOCALAPPDATA.
    # Keep even the earliest mocked close calls off the real profile's mutex.
    with (
        tempfile.TemporaryDirectory(prefix="session_owners_") as owners,
        patch.dict(os.environ, LOCALAPPDATA=owners),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "SAVE_FOLDERS", [str(Path(owners) / "Steam")]),
        patch.object(game, "MARKER", str(Path(owners) / "session.json")),
        patch.object(game, "SAVES_KEPT", str(Path(owners) / "kept")),
    ):
        run_checks()


def run_checks():
    root = tempfile.mkdtemp(prefix="session_tools_")
    kept = (game.steam_log, game.MARKER, game.game_pids, game.process_created, route_ab.GAME_ROOT)
    kept_saves = (game.SAVE_FOLDERS, game.SAVES_KEPT)
    try:
        session_launch.test_world_clock()
        session_launch.test_engine_crash(root)
        session_launch.test_rig_exit(root)
        session_recordings.test_grain()
        session_recordings.test_moving_grain()
        session_recordings.test_forest_log(root)
        session_recordings.test_dots()
        session_recordings.test_opening(root)
        session_recordings.test_cabin_cut()
        session_lighting.test_lighting_key()
        test_lighting_checks.test_lighting_session()
        session_lighting.test_lighting_timing(root)
        session_timing.test_flight_fps(root)
        session_timing.test_flight_table(root)
        session_timing.test_frame_delivery()
        session_timing.test_flight_hitches(root)
        session_timing.test_cpu_hitches(root)
        session_recordings.test_sdr_picture()
        session_lighting.test_lighting_compare(root)
        session_lighting.test_cut_light(root)
        session_lighting.test_lamp_switch(root)
        session_recordings.test_cabin_pulses()
        session_recordings.test_cabin_trial()
        session_launch.test_steam_launches()
        session_routes.test_steps()
        session_routes.test_shots()
        session_routes.test_place(root)
        session_routes.test_replay_settings(root)
        session_routes.test_prune_backups(root)
        session_launch.test_saves(os.path.join(root, "saves"))
        session_launch.test_save_rows(root)
        session_launch.test_whose_game(os.path.join(root, "game_py"))
        session_routes.test_swap(os.path.join(root, "swap"))
        session_routes.test_fresh(os.path.join(root, "fresh"))
        session_routes.test_report_by_log(root)
        session_lighting.test_scene_log(os.path.join(root, "scene_log"))
    finally:
        game.steam_log, game.MARKER, game.game_pids, game.process_created, route_ab.GAME_ROOT = kept
        game.SAVE_FOLDERS, game.SAVES_KEPT = kept_saves
        shutil.rmtree(root, ignore_errors=True)
    print("session tools: all passed")


if __name__ == "__main__":
    main()
