"""End-of-speech detection in listen.py, fed by a fake device over TCP."""
import random
import socket
import struct
import threading
import urllib.parse

import pytest

pytest.importorskip("webrtcvad")
import listen  # noqa: E402

FRAME = 320


def tone(seconds, rms):
    """Noise whose level after listen.py's gain is about `rms`."""
    rnd = random.Random(1)
    a = rms / listen.GAIN
    n = int(seconds * 16000)
    return struct.pack(f"<{n}h", *(int(rnd.gauss(0, a)) for _ in range(n)))


@pytest.fixture
def play(monkeypatch):
    """Pretend the VAD calls everything speech, as it does with amplified background noise."""
    class Vad:
        def __init__(self, mode): pass
        def is_speech(self, frame, rate): return True

    class Kicker:
        def wait(self, timeout=None): pass
        def kill(self): pass

    monkeypatch.setattr(listen.webrtcvad, "Vad", Vad)

    def run(pcm):
        def fake_curl(url, timeout):
            port = int(urllib.parse.parse_qs(urllib.parse.urlparse(url).query)["port"][0])

            def send():
                with socket.create_connection(("127.0.0.1", port)) as s:
                    try:
                        s.sendall(pcm)
                    except OSError:
                        pass
            threading.Thread(target=send, daemon=True).start()
            return Kicker()
        monkeypatch.setattr(listen, "lan_curl", fake_curl)
        return listen.record_stream("x", no_speech_timeout=30, max_secs=30)
    return run


@pytest.mark.parametrize("noise", [300, 2500, 4700])
def test_speech_is_cut_out_of_background_noise(play, noise):
    status, samples = play(tone(2, noise) + tone(1.5, 11000) + tone(2, noise))
    assert status == "ok"
    assert 1.3 < len(samples) / 16000 < 2.3


def test_noise_alone_is_not_speech(play):
    status, _ = play(tone(4, 4700))
    assert status != "ok"


def test_speaking_right_away_is_still_heard(play):
    status, samples = play(tone(0.6, 300) + tone(1.5, 11000) + tone(2, 300))
    assert status == "ok" and len(samples) / 16000 > 1.2


def test_a_sentence_that_trails_off_is_not_cut(play):
    status, samples = play(tone(2, 4500) + tone(1, 11000) + tone(1.5, 5400) + tone(2, 4500))
    assert status == "ok" and len(samples) / 16000 > 2.3
