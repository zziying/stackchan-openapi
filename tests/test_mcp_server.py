"""mcp_server.py against a fake device. Skipped when the `mcp` package is missing."""
import asyncio
import json
import os
import sys

import pytest

pytest.importorskip("mcp")
import mcp_server as srv  # noqa: E402
from conftest import HOST_DIR, JPEG  # noqa: E402


@pytest.fixture
def robot(device, monkeypatch):
    monkeypatch.setenv("STACKCHAN_HOST", device.host)
    return device


@pytest.fixture
def scripts(monkeypatch):
    """Record helper-script calls instead of running them."""
    calls, result = [], {"code": 0, "out": "", "err": ""}

    def fake(name, args, timeout, extras=()):
        calls.append((name, list(args), list(extras)))
        return result["code"], result["out"], result["err"]

    monkeypatch.setattr(srv, "run_script", fake)
    return calls, result


def test_set_face(robot):
    srv.set_face("love")
    assert robot.calls == [("/face", {"expr": "love"})]


def test_look_waits_until_the_head_stops(robot, monkeypatch):
    """A photo right after look() must not be taken mid-turn."""
    waited = []
    monkeypatch.setattr(srv, "wait_settled",
                        lambda read, target: waited.append(target) or (read(), True))
    out = srv.look(yaw=-30, pitch=20)
    assert waited == [(-300, 200)]
    assert robot.paths() == ["/servo", "/status"] and "-30.0" in out


def test_look_takes_degrees_and_clamps(robot, monkeypatch):
    monkeypatch.setattr(srv, "wait_settled", lambda read, target: (target, True))
    srv.look(yaw=-30, pitch=20)
    assert robot.params("/servo") == {"yaw": "-300", "pitch": "200", "speed": "500"}
    srv.look(yaw=999, pitch=-5)
    assert (robot.params("/servo", 1)["yaw"], robot.params("/servo", 1)["pitch"]) == ("1280", "0")


def test_status_reports_degrees(robot):
    s = json.loads(srv.status())
    assert (s["yaw_deg"], s["pitch_deg"], s["battery_v"]) == (-30.0, 20.0, 4.0)
    assert "yaw" not in s


def test_photo_is_an_image(robot):
    assert srv.take_photo().data == JPEG


def test_device_errors_are_readable(robot, monkeypatch):
    robot.replies["/camera"] = (500, b'{"error":"camera not ready"}')
    with pytest.raises(RuntimeError, match="camera not ready"):
        srv.take_photo()
    monkeypatch.setenv("STACKCHAN_HOST", "127.0.0.1:1")
    with pytest.raises(RuntimeError, match="127.0.0.1:1"):
        srv.status()


def test_host_is_required(monkeypatch):
    monkeypatch.delenv("STACKCHAN_HOST", raising=False)
    with pytest.raises(RuntimeError, match="STACKCHAN_HOST"):
        srv.status()


def test_speak_passes_text_safely(robot, scripts):
    calls, _ = scripts
    srv.speak('--edge "$(rm)"', expression="happy")
    name, args, _ = calls[0]
    assert name == "speak.py"
    assert args[-2:] == ["--", '--edge "$(rm)"']
    assert args[args.index("--expr") + 1] == "happy"


def test_script_failure_carries_its_stderr(robot, scripts):
    _, result = scripts
    result.update(code=1, err="ElevenLabs 401: quota")
    with pytest.raises(RuntimeError, match="quota"):
        srv.speak("hi")


def test_find_face_returns_photo_when_found(robot, scripts, monkeypatch):
    calls, result = scripts
    monkeypatch.delenv("STACKCHAN_FACE_DB", raising=False)
    result["out"] = json.dumps({"found": True, "position": [-300, 200]})
    text, image = srv.find_face()
    assert json.loads(text)["position_deg"] == [-30.0, 20.0] and image.data == JPEG
    assert "--face-db" not in calls[0][1] and calls[0][2] == []


def test_find_face_not_found_is_not_an_error(robot, scripts, monkeypatch):
    calls, result = scripts
    monkeypatch.setenv("STACKCHAN_FACE_DB", "/x/me.pkl")
    result.update(code=1, out='{"found": false}')
    assert json.loads(srv.find_face()[0]) == {"found": False}
    assert calls[0][1][-2:] == ["--face-db", "/x/me.pkl"]
    assert "insightface" in calls[0][2]
    result.update(code=1, out="", err="ModuleNotFoundError: cv2")
    with pytest.raises(RuntimeError, match="cv2"):
        srv.find_face()


def test_listen(robot, scripts):
    _, result = scripts
    result["out"] = "hello there"
    assert srv.listen() == "hello there"
    result.update(code=1, out="")
    assert "nothing" in srv.listen().lower()
    result.update(code=2, err="--whisper-model required")
    with pytest.raises(RuntimeError, match="whisper-model"):
        srv.listen()


def test_run_script_does_not_share_stdin_and_times_out(tmp_path, monkeypatch):
    monkeypatch.setattr(srv, "HERE", str(tmp_path))
    monkeypatch.setattr(srv, "find_uv", lambda: None)
    (tmp_path / "a.py").write_text("import sys; print(repr(sys.stdin.read()), sys.argv[1:])")
    assert srv.run_script("a.py", ["x"], 20) == (0, "'' ['x']", "")
    (tmp_path / "b.py").write_text("import time; time.sleep(60)")
    with pytest.raises(RuntimeError, match="timed out"):
        srv.run_script("b.py", [], 0.5)


def test_stdio_end_to_end(robot):
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client

    async def go():
        params = StdioServerParameters(
            command=sys.executable, args=[os.path.join(HOST_DIR, "mcp_server.py")],
            env={**os.environ, "STACKCHAN_HOST": robot.host})
        async with stdio_client(params) as (r, w), ClientSession(r, w) as s:
            await s.initialize()
            tools = {t.name for t in (await s.list_tools()).tools}
            photo = await s.call_tool("take_photo", {})
            bad = await s.call_tool("set_face", {"expression": "nope"})
            return tools, photo, bad

    tools, photo, bad = asyncio.run(go())
    assert tools == {"speak", "set_face", "look", "take_photo", "find_face", "listen", "status"}
    assert photo.content[0].type == "image" and photo.content[0].mimeType == "image/jpeg"
    assert bad.isError and "/face" not in robot.paths()
