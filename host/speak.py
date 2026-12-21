#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["requests", "edge-tts"]
# ///
"""
StackChan TTS — make StackChan speak with text-to-speech.

Supports two TTS engines:
  - ElevenLabs (high quality, requires API key). Streamed: sound starts with the first chunk.
  - edge-tts (free, Microsoft voices). Generated as a file first, then played.

Flow (ElevenLabs): PCM stream → one-shot HTTP relay on this computer → StackChan /play?fmt=pcm
Flow (edge-tts):   MP3 → WAV (16kHz mono) → HTTP server → StackChan /play

Usage:
  python speak.py "Hello world"
  python speak.py --expr happy "Nice to meet you"
  python speak.py --edge "Using free TTS"
  python speak.py --host 192.168.0.100 "Custom IP"

Settings (.env file, or environment variables):
  ELEVEN_API_KEY   — ElevenLabs API key
  ELEVEN_VOICE_ID  — ElevenLabs voice ID
  ELEVEN_MODEL     — Model (default: eleven_v4)
  ELEVEN_LANGUAGE  — Optional language code such as zh or en (default: detected by the model)
  EDGE_TTS_VOICE   — edge-tts voice (default: zh-CN-YunxiNeural)
"""

import argparse
import json
import os
import queue
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
import wave

VOLUME_PCT = 30   # applied by the firmware (/play?vol=)
SETTINGS = ("ELEVEN_API_KEY", "ELEVEN_VOICE_ID", "ELEVEN_MODEL", "ELEVEN_LANGUAGE", "EDGE_TTS_VOICE")


def lan_get(host, path, params=None, timeout=5):
    from urllib.parse import urlencode
    url = f"http://{host}{path}"
    if params:
        url += "?" + urlencode(params)
    if sys.platform == "darwin":
        # macOS "Local Network" privacy can block Python sockets (Errno 65); curl is exempt
        r = subprocess.run(["/usr/bin/curl", "-s", "--max-time", str(timeout), url],
                           capture_output=True, timeout=timeout + 5)
        if r.returncode != 0:
            raise RuntimeError(f"curl exit {r.returncode} for {path}")
        return r.stdout.decode()
    import requests
    return requests.get(url, timeout=timeout).text


def local_ip_for(host):
    """This computer's address on the network that reaches StackChan."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((host.split(":")[0], 80))
        return s.getsockname()[0]
    finally:
        s.close()


def load_env(env_path):
    """Settings from the .env file, falling back to environment variables."""
    env = {k: os.environ[k] for k in SETTINGS if os.environ.get(k)}
    try:
        with open(env_path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#") and "=" in line:
                    k, v = line.split("=", 1)
                    env[k.strip()] = v.strip().strip("\"'")
    except FileNotFoundError:
        pass
    return env


# ---------- TTS engines ----------

def eleven_stream(text, env):
    """Start an ElevenLabs stream of raw 16kHz PCM. Returns the open response, or None so that
    the caller can fall back to edge-tts."""
    key, voice = env.get("ELEVEN_API_KEY"), env.get("ELEVEN_VOICE_ID")
    if not key or not voice:
        return None
    import requests
    body = {"text": text, "model_id": env.get("ELEVEN_MODEL") or "eleven_v4"}
    if env.get("ELEVEN_LANGUAGE"):
        body["language_code"] = env["ELEVEN_LANGUAGE"]
    try:
        resp = requests.post(
            f"https://api.elevenlabs.io/v1/text-to-speech/{voice}/stream",
            headers={"xi-api-key": key, "Content-Type": "application/json"},
            json=body,
            params={"output_format": "pcm_16000"},
            stream=True,
            timeout=(5, 30),
        )
    except Exception as e:
        print(f"ElevenLabs failed: {e}", file=sys.stderr)
        return None
    if resp.status_code != 200:
        print(f"ElevenLabs {resp.status_code}: {resp.text[:200]}", file=sys.stderr)
        resp.close()
        return None
    return resp


def tts_edge(text, mp3_path, voice="zh-CN-YunxiNeural"):
    try:
        r = subprocess.run(
            [sys.executable, "-m", "edge_tts", "--voice", voice, "--text", text,
             "--write-media", mp3_path],
            capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        print("edge-tts timed out", file=sys.stderr)
        return False
    if r.returncode != 0:
        print(f"edge-tts failed: {r.stderr.decode()[-500:]}", file=sys.stderr)
        return False
    return True


def convert_to_wav(mp3_path, wav_path):
    if sys.platform == "darwin":
        cmd = ["/usr/bin/afconvert", "-f", "WAVE", "-d", "LEI16@16000", "-c", "1", mp3_path, wav_path]
    else:
        cmd = ["ffmpeg", "-y", "-i", mp3_path, "-ar", "16000", "-ac", "1", "-f", "wav", wav_path]
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=20)
    except FileNotFoundError:
        print(f"{cmd[0]} not found, please install it", file=sys.stderr)
        return False
    if r.returncode != 0:
        print(f"Convert failed: {r.stderr.decode()[-500:]}", file=sys.stderr)
        return False
    return True


# ---------- Getting the audio to StackChan ----------

def prefetch(chunks):
    """Drain the upstream in a thread. StackChan plays in real time while the TTS is several
    times faster, so don't keep the TTS connection waiting."""
    q = queue.Queue()
    done = object()

    def pump():
        try:
            for c in chunks:
                q.put(c)
        except Exception as e:
            print(f"TTS stream broke: {e}", file=sys.stderr)
        finally:
            q.put(done)

    threading.Thread(target=pump, daemon=True).start()
    while (c := q.get()) is not done:
        yield c


class PcmRelay:
    """One-shot HTTP server: StackChan sends a single GET and receives the chunks with chunked
    encoding, so nobody needs to know the total length."""

    def __init__(self, host_ip, chunks, accept_timeout=15, content_type="audio/pcm"):
        self._chunks = chunks
        self._type = content_type
        self.sent = 0
        self.error = None
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.bind((host_ip, 0))
        self._sock.listen(1)
        self._sock.settimeout(accept_timeout)
        self.url = f"http://{host_ip}:{self._sock.getsockname()[1]}/audio"
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def _serve(self):
        try:
            conn, _ = self._sock.accept()
            with conn:
                conn.settimeout(30)
                req = b""
                while b"\r\n\r\n" not in req:
                    data = conn.recv(4096)
                    if not data:
                        raise ConnectionError("client closed before sending a request")
                    req += data
                conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: " + self._type.encode() +
                             b"\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n")
                for chunk in self._chunks:
                    if chunk:   # an empty chunk would end the stream
                        conn.sendall(b"%x\r\n" % len(chunk) + chunk + b"\r\n")
                        self.sent += len(chunk)
                conn.sendall(b"0\r\n\r\n")
        except Exception as e:
            self.error = e
        finally:
            self._sock.close()

    def join(self, timeout=None):
        self._thread.join(timeout)

    def alive(self):
        return self._thread.is_alive()


def play_on_device(host, relay, subtitle, expr, params, play_timeout, dur_ms=None):
    """Expression → subtitle → /play → clear subtitle. Called once audio is available, so the
    face does not change long before the voice. Returns the /play reply, or None."""
    if expr:
        try:
            lan_get(host, "/face", {"expr": expr})
        except Exception as e:
            print(f"Face set failed: {e}", file=sys.stderr)

    speech = {"text": subtitle}
    if dur_ms is not None:
        speech["dur"] = dur_ms   # without it the firmware estimates the duration from the text
    try:
        lan_get(host, "/speech", speech, timeout=3)
    except Exception:
        pass

    data = None
    try:
        # /play answers only after all audio was fed (about the length of the audio)
        data = json.loads(lan_get(host, "/play", {"url": relay.url, **params}, timeout=play_timeout))
    except Exception as e:
        print(f"Play error: {e}", file=sys.stderr)
    try:
        lan_get(host, "/speech", {"text": ""}, timeout=3)
    except Exception:
        pass
    relay.join(2)
    if data is not None and not data.get("ok"):
        print(f"Play error: {data}", file=sys.stderr)
        return None
    return data


def speak(text, host, host_ip=None, expr=None, engine="eleven", env=None, volume=VOLUME_PCT):
    """Returns the firmware's reply (truthy) or None."""
    env = env or {}
    host_ip = host_ip or local_ip_for(host)
    # Audio tags such as [whispers] are for ElevenLabs only: not for subtitles or edge-tts
    subtitle = re.sub(r"\[[^\]]+\]", "", text).strip() or text

    resp = eleven_stream(text, env) if engine == "eleven" else None
    if resp is not None:
        try:
            relay = PcmRelay(host_ip, prefetch(resp.iter_content(4096)))
            return play_on_device(host, relay, subtitle, expr,
                                  {"fmt": "pcm", "rate": 16000, "vol": volume},
                                  play_timeout=max(30, len(subtitle) // 2 + 15))
        finally:
            resp.close()

    with tempfile.TemporaryDirectory(prefix="stackchan-") as tmp:
        mp3, wav = os.path.join(tmp, "speak.mp3"), os.path.join(tmp, "speak.wav")
        voice = env.get("EDGE_TTS_VOICE")
        if not (tts_edge(subtitle, mp3, voice) if voice else tts_edge(subtitle, mp3)):
            return None
        if not convert_to_wav(mp3, wav):
            return None
        with wave.open(wav, "rb") as w:
            dur_ms = int(w.getnframes() / w.getframerate() * 1000)
        with open(wav, "rb") as f:
            data = f.read()
    chunks = (data[i:i + 4096] for i in range(0, len(data), 4096))
    relay = PcmRelay(host_ip, chunks, content_type="audio/wav")
    return play_on_device(host, relay, subtitle, expr, {"vol": volume},
                          play_timeout=max(30, dur_ms // 1000 + 15), dur_ms=dur_ms)


def main():
    here_env = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".env")
    parser = argparse.ArgumentParser(description="Make StackChan speak")
    parser.add_argument("text", nargs="+", help="Text to speak")
    parser.add_argument("--host", default=os.environ.get("STACKCHAN_HOST", "192.168.0.162"),
                        help="StackChan IP (default: $STACKCHAN_HOST or 192.168.0.162)")
    parser.add_argument("--host-ip", default=os.environ.get("HOST_IP", ""),
                        help="This computer's LAN IP (for StackChan to fetch audio). "
                             "Auto-detected if not set.")
    parser.add_argument("--expr", default=None,
                        help="Expression while speaking (happy/sad/angry/etc)")
    parser.add_argument("--edge", action="store_true",
                        help="Force edge-tts (free, no API key needed)")
    parser.add_argument("--volume", type=int, default=VOLUME_PCT,
                        help=f"Volume 0-100 (default: {VOLUME_PCT})")
    parser.add_argument("--env", default=".env" if os.path.exists(".env") else here_env,
                        help="Path to .env file with API keys (default: ./.env, then host/.env)")
    parser.add_argument("--timing", action="store_true", help="Print timing to stderr")
    args = parser.parse_args()

    t0 = time.time()
    data = speak(" ".join(args.text), args.host, args.host_ip, args.expr,
                 "edge" if args.edge else "eleven", load_env(args.env), args.volume)
    if data and args.timing:
        print(f"first_audio_on_device={data.get('first_audio_ms')}ms audio={data.get('secs')}s "
              f"total={time.time() - t0:.2f}s", file=sys.stderr)
    sys.exit(0 if data else 1)


if __name__ == "__main__":
    main()
