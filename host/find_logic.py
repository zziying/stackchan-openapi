"""Search logic for find_face: station order, waiting for the servos to settle, centering on
an unrecognized face before judging it, and remembering where the face was last time.

Pure logic: no cv2, models or network. find_face.py injects the device and the vision; tests
inject fakes (tests/test_find_logic.py). Servo unit = 0.1 degree, frame = 320x240.
Face on the right of the frame -> yaw goes up; face at the bottom -> pitch goes down.
"""
import json
import math
import os
import time

FRAME_W, FRAME_H = 320, 240
KP = 1.5            # pixels -> servo units. The field of view is only roughly known, hence two centering steps
DEAD_ZONE = 30      # px; a face this close to the frame center counts as centered
YAW_LIMIT, PITCH_MIN, PITCH_MAX = 1280, 0, 900

# Measured: servos start ~0.2s after the command and stop 1-3 degrees short of the target,
# so "arrived" means the readback stopped changing, not that it equals the target.
SETTLE_START = 0.2
SETTLE_POLL = 0.05
SETTLE_EPS = 3
SETTLE_NEAR = 40
MAX_FACE = 170      # px. Real faces measure roughly 84-129; bigger "faces" are walls or lamps, so do not chase them
SAME_POSE = 60      # poses within this distance on both axes are the same spot; do not look twice
RING = 450          # stations are grouped in rings around the start; finish one ring before the next


def _dist(a, b):
    # pitch counts double: people move sideways more than up and down, so sweep a row first
    return math.hypot(a[0] - b[0], 2 * (a[1] - b[1]))


def order_stations(stations, start):
    """Nearest ring first; inside a ring always go to the closest station (fewer big jumps)."""
    left = list(dict.fromkeys(tuple(s) for s in stations))
    order, cur = [], tuple(start)
    while left:
        ring = min(int(_dist(s, start) // RING) for s in left)
        nxt = min((s for s in left if int(_dist(s, start) // RING) == ring),
                  key=lambda s: _dist(s, cur))
        left.remove(nxt)
        order.append(nxt)
        cur = nxt
    return order


def wait_settled(read_pos, target, sleep=time.sleep, clock=time.time, timeout=2.5):
    """Poll until two readbacks agree near the target. Returns (pos, settled)."""
    sleep(SETTLE_START)
    t_end = clock() + timeout
    prev = None
    while True:
        cur = read_pos()
        if (prev is not None
                and all(abs(cur[i] - prev[i]) <= SETTLE_EPS for i in (0, 1))
                and all(abs(cur[i] - target[i]) <= SETTLE_NEAR for i in (0, 1))):
            return cur, True
        if clock() >= t_end:
            return cur, False
        prev = cur
        sleep(SETTLE_POLL)


def _offset(bbox):
    x, y, w, h = bbox
    return x + w / 2 - FRAME_W / 2, y + h / 2 - FRAME_H / 2


def is_centered(bbox):
    dx, dy = _offset(bbox)
    return abs(dx) <= DEAD_ZONE and abs(dy) <= DEAD_ZONE


def recenter_target(pos, bbox):
    dx, dy = _offset(bbox)
    yaw = int(max(-YAW_LIMIT, min(YAW_LIMIT, pos[0] + KP * dx)))
    pitch = int(max(PITCH_MIN, min(PITCH_MAX, pos[1] - KP * dy)))
    return yaw, pitch


class NoTrace:
    def station(self, *a, **k): pass
    def frame(self, *a, **k): pass
    def note(self, *a, **k): pass
    def mark(self, *a, **k): pass
    def finish(self, *a, **k): pass


def search(dev, see, stations, *, last=None, threshold=0.5, confirm=1, trace=None,
           on_search=None, sleep=time.sleep, clock=time.time, max_recenter=2):
    """Look at the current pose first, then scan outward from where the face was last found.

    dev: move(yaw, pitch) / read_pos() / frame(), optional attribute last_jpeg (for the trace).
    see(img) -> None | {"reject": reason, ...} | {"bbox": [x,y,w,h], "score": f, "sim": f|None}
    A face that is seen but not recognized is often just cut off by the frame edge: turn to
    center it and check again, up to max_recenter steps. Oversized blobs are not chased, and
    if the identity model still sees no face after one step, there is no second step.
    confirm: consecutive matching frames required (use 2 without a face database).
    Returns {"position", "searched", "sighting"}, or None if not found.
    """
    trace = trace or NoTrace()
    moved = False

    def goto(target):
        nonlocal moved
        if not moved and on_search:
            on_search()
        moved = True
        dev.move(*target)
        pos, ok = wait_settled(dev.read_pos, target, sleep=sleep, clock=clock)
        if not ok:
            trace.note("settle_timeout", f"{target}->{pos}")
        looked.append(pos)
        return pos

    def shot():
        s = see(dev.frame())
        jpeg = getattr(dev, "last_jpeg", None)
        if s is None or s.get("reject"):
            info = {k: v for k, v in (s or {}).items() if k != "reject"}
            return None, jpeg, (s or {}).get("reject", "no_face"), info
        if max(s["bbox"][2], s["bbox"][3]) > MAX_FACE:
            return None, jpeg, "too_big", s
        ok = s.get("sim") is not None and s["sim"] >= threshold
        reason = "ok" if ok else ("identity_no_face" if s.get("sim") is None else "identity_fail")
        return (s if ok else None), jpeg, reason, s

    def look(pos):
        for step in range(max_recenter + 1):
            hit, jpeg, reason, info = shot()
            trace.frame(jpeg, reason, **info)
            if hit:
                for _ in range(confirm - 1):
                    sleep(0.3)
                    hit, jpeg, reason, info = shot()
                    trace.frame(jpeg, "confirm_" + reason, **info)
                    if not hit:
                        return None
                return pos, hit
            if "bbox" not in info or reason not in ("identity_fail", "identity_no_face"):
                return None
            if is_centered(info["bbox"]) or step == max_recenter:
                return None            # centered and still not recognized: someone else
            if step and reason == "identity_no_face":
                return None            # still no face for the identity model: false candidate
            target = recenter_target(pos, info["bbox"])
            trace.note("recenter", list(target))
            pos = goto(target)
        return None

    pos = dev.read_pos()               # an unreachable device should fail here, not after 12 stations
    looked = [pos]
    start = tuple(last) if last else pos
    plan = order_stations(([tuple(last)] if last else []) + list(stations), start)
    for st in [None] + plan:
        try:
            if st is not None:
                if any(abs(st[0] - p[0]) <= SAME_POSE and abs(st[1] - p[1]) <= SAME_POSE for p in looked):
                    continue
                trace.station(*st)
                pos = goto(st)
            hit = look(pos)
        except Exception as e:
            trace.note("error", repr(e))
            continue
        if hit:
            return {"position": hit[0], "searched": moved, "sighting": hit[1]}
    return None


def load_last(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return int(d["yaw"]), int(d["pitch"])
    except Exception:
        return None


def save_last(path, pos):
    tmp = f"{path}.tmp{os.getpid()}"
    try:
        with open(tmp, "w") as f:
            json.dump({"yaw": int(pos[0]), "pitch": int(pos[1]), "ts": round(time.time())}, f)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except Exception:
        try:
            os.remove(tmp)
        except OSError:
            pass
