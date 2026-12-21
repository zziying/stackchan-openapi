"""find_trace.Trace, offline: one replayable line per run, bounded frames, never raises."""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "host"))
from find_trace import Trace  # noqa: E402

JPEG = b"\xff\xd8fakejpeg\xff\xd9"


def read_runs(root):
    with open(os.path.join(root, "runs.jsonl")) as f:
        return [json.loads(line) for line in f]


def test_one_run_one_line_with_stations_and_reasons(tmp_path):
    root = str(tmp_path)
    tr = Trace(root)
    tr.mark("models_loaded")
    tr.station(0, 200, readback=(-9, 190))
    tr.frame(JPEG, "identity_fail", det_score=0.65, bbox=[242, 111, 106, 106], sim=0.268)
    tr.station(-400, 200)
    tr.frame(JPEG, "no_face")
    tr.finish({"found": False})

    (run,) = read_runs(root)
    assert run["result"] == {"found": False}
    assert run["total_s"] >= 0 and "models_loaded" in run["marks"]
    s0, s1 = run["stations"]
    assert (s0["yaw"], s0["pitch"], s0["readback"]) == (0, 200, [-9, 190])
    f0 = s0["frames"][0]
    assert f0["reason"] == "identity_fail" and f0["sim"] == 0.268 and f0["bbox"] == [242, 111, 106, 106]
    assert s1["frames"][0]["reason"] == "no_face"
    # the frame is on disk and the jsonl has the relative path to it
    with open(os.path.join(root, f0["file"]), "rb") as f:
        assert f.read() == JPEG


def test_frame_before_any_station_goes_to_initial_check(tmp_path):
    tr = Trace(str(tmp_path))
    tr.frame(JPEG, "ok", sim=0.7)
    tr.finish({"found": True})
    (run,) = read_runs(str(tmp_path))
    assert run["stations"][0]["yaw"] is None and run["stations"][0]["frames"][0]["reason"] == "ok"


def test_keeps_only_recent_run_frames_but_all_jsonl_lines(tmp_path):
    root = str(tmp_path)
    for i in range(5):
        tr = Trace(root, keep=2, run_id=f"run{i}")
        tr.station(0, 200)
        tr.frame(JPEG, "no_face")
        tr.finish({"found": False})
    dirs = sorted(d for d in os.listdir(root) if os.path.isdir(os.path.join(root, d)))
    assert dirs == ["run3", "run4"]
    assert len(read_runs(root)) == 5


def test_error_note_is_recorded(tmp_path):
    tr = Trace(str(tmp_path))
    tr.station(400, 200)
    tr.note("error", "HTTP 500")
    tr.finish({"found": False})
    (run,) = read_runs(str(tmp_path))
    assert run["stations"][0]["notes"] == [["error", "HTTP 500"]]


def test_broken_trace_never_raises(tmp_path):
    blocker = tmp_path / "file"
    blocker.write_text("x")
    tr = Trace(str(blocker / "sub"))   # the parent is a file, so the directory cannot be created
    tr.mark("x")
    tr.station(0, 0)
    tr.frame(JPEG, "no_face")
    tr.note("error", "boom")
    tr.finish({"found": False})
