"""Trace log for find_face: one line per run in runs.jsonl plus every frame, to find out
afterwards why a face was missed.

The directory holds photos of people: keep it out of git. Frames are kept for the last `keep`
runs, the jsonl grows forever. Tracing must never break the search, so every method swallows
its own exceptions.
"""
import json
import os
import shutil
import time


class Trace:
    def __init__(self, root, keep=30, run_id=None):
        self.root = root
        self.keep = keep
        self.t0 = time.time()
        self.run_id = run_id or time.strftime("%Y%m%d-%H%M%S", time.localtime(self.t0))
        self.marks = {}
        self.stations = []
        self._n = 0

    def _t(self):
        return round(time.time() - self.t0, 2)

    def _cur(self):
        if not self.stations:   # the check before scanning has no station
            self.stations.append({"yaw": None, "pitch": None, "t": self._t(), "frames": []})
        return self.stations[-1]

    def mark(self, name):
        self.marks[name] = self._t()

    def station(self, yaw, pitch, readback=None):
        s = {"yaw": yaw, "pitch": pitch, "t": self._t(), "frames": []}
        if readback is not None:
            s["readback"] = list(readback)
        self.stations.append(s)

    def frame(self, jpeg, reason, **info):
        try:
            rec = {"t": self._t(), "reason": reason, **info}
            if jpeg:
                d = os.path.join(self.root, self.run_id)
                os.makedirs(d, exist_ok=True)
                name = f"{self._n:02d}_{reason}.jpg"
                with open(os.path.join(d, name), "wb") as f:
                    f.write(jpeg)
                rec["file"] = f"{self.run_id}/{name}"
            self._n += 1
            self._cur()["frames"].append(rec)
        except Exception:
            pass

    def note(self, kind, text):
        try:
            self._cur().setdefault("notes", []).append([kind, str(text)[:200]])
        except Exception:
            pass

    def finish(self, result):
        try:
            os.makedirs(self.root, exist_ok=True)
            line = {"run": self.run_id, "ts": round(self.t0, 1), "total_s": self._t(),
                    "marks": self.marks, "result": result, "stations": self.stations}
            with open(os.path.join(self.root, "runs.jsonl"), "a") as f:
                f.write(json.dumps(line, ensure_ascii=False) + "\n")
            runs = sorted(d for d in os.listdir(self.root)
                          if os.path.isdir(os.path.join(self.root, d)))
            for d in runs[:-self.keep] if self.keep else runs:
                shutil.rmtree(os.path.join(self.root, d), ignore_errors=True)
        except Exception:
            pass
