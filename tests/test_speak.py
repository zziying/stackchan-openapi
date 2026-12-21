"""speak.py offline: no ElevenLabs, no edge-tts, a fake device on localhost."""
import struct
import urllib.parse
import urllib.request
import wave

import pytest

import speak

ENV = {"ELEVEN_API_KEY": "k", "ELEVEN_VOICE_ID": "v"}


class FakeResp:
    status_code = 200
    text = ""

    def __init__(self, chunks):
        self._chunks = chunks
        self.closed = False

    def iter_content(self, chunk_size=None):
        yield from self._chunks

    def close(self):
        self.closed = True


def test_relay_serves_chunks_with_chunked_encoding():
    relay = speak.PcmRelay("127.0.0.1", iter([b"ab", b"", b"cde"]))
    with urllib.request.urlopen(relay.url, timeout=5) as r:
        assert r.headers["Transfer-Encoding"] == "chunked"
        assert r.read() == b"abcde"
    relay.join(2)
    assert relay.sent == 5 and relay.error is None


def test_relay_gives_up_when_nobody_connects():
    relay = speak.PcmRelay("127.0.0.1", iter([b"x"]), accept_timeout=0.1)
    relay.join(2)
    assert not relay.alive() and relay.error is not None


def test_streams_pcm_without_touching_files(device, monkeypatch):
    chunks = [b"\x01\x02" * 700, b"\x03", b"\x04" * 5]
    resp = FakeResp(chunks)
    seen = {}
    monkeypatch.setattr(speak, "eleven_stream", lambda text, env: seen.update(text=text) or resp)
    monkeypatch.setattr(speak, "tts_edge", lambda *a: pytest.fail("must not fall back"))

    assert speak.speak("[whispers] Hello.", device.host, expr="happy", env=ENV, volume=40)

    assert device.played == b"".join(chunks)
    assert device.play_headers["Transfer-Encoding"] == "chunked"
    play = device.params("/play")
    assert (play["fmt"], play["rate"], play["vol"]) == ("pcm", "16000", "40")
    # expression and subtitle only once the audio is ready; subtitle cleared afterwards
    assert device.paths() == ["/face", "/speech", "/play", "/speech"]
    assert device.params("/speech", 0) == {"text": "Hello."}   # no dur: the firmware estimates it
    assert device.params("/speech", 1)["text"] == ""
    assert seen["text"] == "[whispers] Hello."                 # tags reach the TTS only
    assert resp.closed


def test_file_path_keeps_samples_and_passes_volume(device, monkeypatch):
    frames = struct.pack("<1600h", *([1000, -2000, 30000, -30000] * 400))

    def fake_convert(mp3, wav):
        with wave.open(wav, "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000)
            w.writeframes(frames)
        return True

    monkeypatch.setattr(speak, "eleven_stream", lambda *a: pytest.fail("--edge must not call ElevenLabs"))
    monkeypatch.setattr(speak, "tts_edge", lambda text, path: True)
    monkeypatch.setattr(speak, "convert_to_wav", fake_convert)
    assert speak.speak("test", device.host, engine="edge", env=ENV)
    assert device.played.endswith(frames)
    play = device.params("/play")
    assert play["vol"] == "30" and "fmt" not in play
    assert device.params("/speech", 0)["dur"] == "100"


def test_falls_back_to_edge_without_tags(device, monkeypatch):
    edge = []
    monkeypatch.setattr(speak, "eleven_stream", lambda text, env: None)
    monkeypatch.setattr(speak, "tts_edge", lambda text, path: edge.append(text) or False)
    assert not speak.speak("[laughs] No credits left.", device.host, env=ENV)
    assert edge == ["No credits left."] and device.calls == []


def test_play_failure_is_reported(device, monkeypatch):
    device.replies["/play"] = (400, b'{"error":"not a WAV"}')
    monkeypatch.setattr(speak, "eleven_stream", lambda text, env: FakeResp([b"\0\0"]))
    assert not speak.speak("hi", device.host, env=ENV)


def test_eleven_request_shape(monkeypatch):
    seen = {}
    monkeypatch.setattr("requests.post", lambda url, **kw: seen.update(kw, url=url) or FakeResp([]))
    assert speak.eleven_stream("hi", {**ENV, "ELEVEN_LANGUAGE": "en"}) is not None
    assert urllib.parse.urlparse(seen["url"]).path == "/v1/text-to-speech/v/stream"
    assert seen["params"] == {"output_format": "pcm_16000"} and seen["stream"] is True
    assert seen["headers"]["xi-api-key"] == "k"
    assert seen["json"]["language_code"] == "en"
    speak.eleven_stream("hi", ENV)
    assert "language_code" not in seen["json"]


def test_eleven_returns_none_on_error_or_missing_key(monkeypatch):
    bad = FakeResp([])
    bad.status_code = 401
    monkeypatch.setattr("requests.post", lambda url, **kw: bad)
    assert speak.eleven_stream("x", ENV) is None and bad.closed
    monkeypatch.setattr("requests.post", lambda *a, **k: pytest.fail("no key, no request"))
    assert speak.eleven_stream("x", {}) is None


def test_env_file_wins_over_process_environment(tmp_path, monkeypatch):
    monkeypatch.setenv("ELEVEN_API_KEY", "from-process")
    monkeypatch.setenv("ELEVEN_VOICE_ID", "voice-process")
    f = tmp_path / ".env"
    f.write_text('# c\nELEVEN_API_KEY="from-file"\n')
    env = speak.load_env(str(f))
    assert env["ELEVEN_API_KEY"] == "from-file" and env["ELEVEN_VOICE_ID"] == "voice-process"
