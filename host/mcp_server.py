#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["mcp>=1.2,<2"]
# ///
"""
MCP server for StackChan: gives Claude Code (or any MCP client) a body on your desk.

Runs locally over stdio and talks to the firmware's HTTP API. With uv installed, nothing else
has to be set up; the helper scripts fetch their own dependencies on first use:

  claude mcp add stackchan -e STACKCHAN_HOST=192.168.0.162 -- uv run --script /path/to/host/mcp_server.py

Environment:
  STACKCHAN_HOST     — StackChan IP (required)
  STACKCHAN_FACE_DB  — optional .pkl from register_face.py: find_face looks for this person only
  STACKCHAN_LANGUAGE — language code for listen (default: zh)
  ELEVEN_API_KEY, ELEVEN_VOICE_ID, ... — see speak.py (also read from host/.env)
  WHISPER_MODEL      — see listen.py

Tools are synchronous on purpose: the firmware handles one request at a time.
"""
import json
import os
import shutil
import signal
import subprocess
import sys
from typing import Literal
from urllib.parse import urlencode

from mcp.server.fastmcp import FastMCP, Image

from find_logic import wait_settled

HERE = os.path.dirname(os.path.abspath(__file__))
Expression = Literal["neutral", "happy", "sad", "angry", "sleepy", "doubt", "love", "eyeroll", "shy"]

mcp = FastMCP("stackchan")


def stackchan_host():
    host = os.environ.get("STACKCHAN_HOST")
    if not host:
        raise RuntimeError("Set STACKCHAN_HOST to StackChan's IP address (shown on its screen at boot)")
    return host


def device_get(path, params=None, timeout=10):
    """GET via curl: on macOS, Python sockets may be denied access to LAN devices."""
    host = stackchan_host()
    curl = "/usr/bin/curl" if os.path.exists("/usr/bin/curl") else "curl"
    url = f"http://{host}{path}" + ("?" + urlencode(params) if params else "")
    r = subprocess.run([curl, "-sS", "--max-time", str(timeout), "-w", "%{http_code}", url],
                       stdin=subprocess.DEVNULL, capture_output=True)
    if r.returncode != 0:
        raise RuntimeError(f"Cannot reach StackChan at {host}: {r.stderr.decode().strip()}")
    body, code = r.stdout[:-3], int(r.stdout[-3:])
    if code != 200:
        raise RuntimeError(f"StackChan answered {code} on {path}: {body[:300].decode(errors='replace')}")
    return body


def find_uv():
    return os.environ.get("UV") or shutil.which("uv")


def run_script(name, args, timeout, extras=()):
    """Run a helper script, returning (exit code, stdout, stderr). With uv, each script gets the
    dependencies from its own header; without it, the current Python must have them."""
    path = os.path.join(HERE, name)
    uv = find_uv()
    if uv:
        cmd = [uv, "run", "--quiet"]
        for pkg in extras:
            cmd += ["--with", pkg]
        cmd += ["--script", path, *args]
    else:
        cmd = [sys.executable, path, *args]
    # stdin carries the MCP protocol, so the child must not inherit it. Own process group:
    # on timeout, kill the script as well as uv.
    p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True, start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        if hasattr(os, "killpg"):
            os.killpg(p.pid, signal.SIGKILL)
        else:
            p.kill()
        p.communicate()
        raise RuntimeError(f"{name} timed out after {timeout}s")
    return p.returncode, out.strip(), err.strip()


def fail(name, err):
    raise RuntimeError(f"{name} failed: {err[-800:] or 'no error output'}")


@mcp.tool()
def speak(text: str, expression: Expression | None = None, volume: int = 30) -> str:
    """Say something out loud through StackChan's speaker, with subtitles and lip sync. Returns when
    it has finished talking, so keep it to a few sentences. expression: face to show meanwhile.
    volume: 0-100. With ElevenLabs v3 or later, audio tags such as [whispers] or [laughs] work."""
    args = ["--host", stackchan_host(), "--volume", str(max(0, min(100, volume)))]
    if expression:
        args += ["--expr", expression]
    code, _, err = run_script("speak.py", [*args, "--", text], timeout=240)
    if code != 0:
        fail("speak", err)
    return "Done speaking."


@mcp.tool()
def set_face(expression: Expression) -> str:
    """Change StackChan's facial expression. It returns to neutral after 30 seconds."""
    device_get("/face", {"expr": expression})
    return f"Face set to {expression}."


@mcp.tool()
def look(yaw: float = 0, pitch: float = 20, speed: int = 500) -> str:
    """Turn StackChan's head. yaw: -128 to 128 degrees, 0 is straight ahead, positive moves toward
    the right side of the camera image. Returns once the head has stopped. pitch: 0 to 90 degrees, higher looks up. speed: 0-1000."""
    params = {"yaw": max(-1280, min(1280, round(yaw * 10))),
              "pitch": max(0, min(900, round(pitch * 10))),
              "speed": max(0, min(1000, speed))}
    device_get("/servo", params)

    def read_pos():
        data = json.loads(device_get("/status"))
        return data["yaw"], data["pitch"]

    pos, settled = wait_settled(read_pos, (params["yaw"], params["pitch"]))
    return (f"Now at yaw {pos[0] / 10}, pitch {pos[1] / 10}."
            + ("" if settled else " The head may still be moving."))


@mcp.tool()
def take_photo() -> Image:
    """See through StackChan's camera: a 320x240 photo of whatever it is facing right now."""
    return Image(data=device_get("/camera"), format="jpeg")


@mcp.tool()
def find_face() -> list:
    """Look around for a person, turn to face them and take a photo. Can take up to a minute.
    Returns the result and, if someone was found, the photo."""
    args, extras = ["--host", stackchan_host()], []
    if db := os.environ.get("STACKCHAN_FACE_DB"):
        args += ["--face-db", db]
        extras = ["insightface", "onnxruntime"]
    code, out, err = run_script("find_face.py", args, timeout=180, extras=extras)
    try:
        result = json.loads(out)
    except ValueError:
        fail("find_face", err)
    if "position" in result:
        result["position_deg"] = [v / 10 for v in result.pop("position")]
    if not result.get("found"):
        return [json.dumps(result)]
    return [json.dumps(result), take_photo()]


@mcp.tool()
def listen(wait_seconds: float = 8) -> str:
    """Listen through StackChan's microphone and return what was said as text. Stops by itself when
    the person stops talking. wait_seconds: how long to wait for them to start."""
    code, out, err = run_script(
        "listen.py", ["--host", stackchan_host(), "--no-speech-timeout", str(wait_seconds),
                      "--language", os.environ.get("STACKCHAN_LANGUAGE", "zh")], timeout=300)
    if code == 0:
        return out
    if code == 1 and "Traceback" not in err:
        return "(nothing heard)"
    fail("listen", err)


@mcp.tool()
def status() -> str:
    """StackChan's battery, head position in degrees, WiFi signal and uptime."""
    data = json.loads(device_get("/status"))
    for axis in ("yaw", "pitch"):
        if axis in data:
            data[f"{axis}_deg"] = data.pop(axis) / 10
    return json.dumps(data)


if __name__ == "__main__":
    mcp.run()
