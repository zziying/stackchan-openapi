"""find_logic offline: fake device, fake vision, no models.

The fake world copies measured behaviour: a face is about 110px wide; when the frame edge cuts
it off, detection passes but identity fails; the first readback after a servo command has not
moved yet; servos stop slightly short of the target; frames taken while moving are blurry.
"""
import json
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "host"))
import find_logic as fl  # noqa: E402

STATIONS = [(0, 200), (-400, 200), (400, 200), (0, 400), (-400, 400), (400, 400),
            (-800, 200), (800, 200), (-800, 400), (800, 400), (0, 0), (0, 600)]


class World:
    """Servos + camera + a face. k = pixels per servo unit (only roughly known, so both ends are tested)."""

    def __init__(self, face=None, pos=(0, 200), k=0.667, impostor=False, bad_frames=()):
        self.face, self.k, self.impostor = face, k, impostor
        self.pos, self.target = list(pos), list(pos)
        self.steps_left = 0
        self.moves, self.blurry_frames, self.frames = [], 0, 0
        self.bad_frames = set(bad_frames)
        self.t = 0.0

    # --- device ---
    def move(self, yaw, pitch):
        self.moves.append((yaw, pitch))
        self.target = [yaw, pitch]
        self.steps_left = 4          # first readback: not moving yet; then 3 to arrive

    def read_pos(self):
        if self.steps_left == 4:
            self.steps_left = 3      # command just arrived
        elif self.steps_left > 0:
            self.steps_left -= 1
            for i in (0, 1):
                rest = self.target[i] - (15 if self.target[i] > self.pos[i] else -15)   # stops 15 short
                remaining = rest - self.pos[i]
                self.pos[i] += remaining / (self.steps_left + 1)
        return int(self.pos[0]), int(self.pos[1])

    def frame(self):
        self.frames += 1
        if self.frames in self.bad_frames:
            raise IOError("HTTP 500")
        moving = self.steps_left > 0
        self.blurry_frames += moving
        return (self.pos[0], self.pos[1], moving)

    def sleep(self, dt):
        self.t += dt

    def clock(self):
        self.t += 0.08               # one /status takes about 80ms
        return self.t

    # --- vision ---
    def see(self, img):
        yaw, pitch, moving = img
        if moving or self.face is None:
            return None
        cx = 160 + (self.face[0] - yaw) * self.k
        cy = 120 - (self.face[1] - pitch) * self.k
        x0, y0, x1, y1 = cx - 55, cy - 55, cx + 55, cy + 55
        fx = max(0, min(x1, 320) - max(x0, 0)) / 110
        fy = max(0, min(y1, 240) - max(y0, 0)) / 110
        if fx * fy < 0.45:
            return None
        whole = fx * fy > 0.999
        x0, y0 = max(x0, 0), max(y0, 0)      # boxes do not extend past the left/top edge
        sim = 0.2 if self.impostor else (0.7 if whole else 0.35)
        return {"bbox": [int(x0), int(y0), int(x1 - x0), int(y1 - y0)],
                "score": 0.9 if whole else 0.6, "sim": sim}


class Notes:
    def __init__(self):
        self.stations, self.frames, self.notes = [], [], []

    def station(self, yaw, pitch, readback=None):
        self.stations.append((yaw, pitch))

    def frame(self, jpeg, reason, **info):
        self.frames.append(reason)

    def note(self, kind, text):
        self.notes.append((kind, text))


def run(world, last=None, stations=STATIONS, **kw):
    return fl.search(world, world.see, stations, last=last, trace=Notes(),
                     sleep=world.sleep, clock=world.clock, **kw)


# ---------- station order ----------

def test_order_goes_nearest_first_and_keeps_every_station():
    order = fl.order_stations(STATIONS, start=(380, 190))
    assert order[0] == (400, 200)
    assert sorted(order) == sorted(STATIONS)
    jumps = [abs(a[0] - b[0]) for a, b in zip(order, order[1:])]
    assert max(jumps) <= 800          # a naive order jumps up to 1600


# ---------- settling ----------

def test_settle_waits_for_motion_to_start_and_stop():
    w = World()
    w.move(400, 200)
    pos, ok = fl.wait_settled(w.read_pos, (400, 200), sleep=w.sleep, clock=w.clock)
    assert ok and w.steps_left == 0
    assert abs(pos[0] - 400) <= 40    # slightly short still counts as arrived


def test_settle_times_out_when_servo_never_arrives():
    w = World()
    pos, ok = fl.wait_settled(lambda: (0, 200), (800, 200), sleep=w.sleep, clock=w.clock, timeout=1.0)
    assert not ok and pos == (0, 200)


def test_recenter_target_turns_toward_the_face_and_clamps():
    # face at the bottom right: yaw up, pitch down
    assert fl.recenter_target((0, 200), [220, 150, 80, 80]) == (150, 95)
    assert fl.recenter_target((1250, 20), [240, 160, 80, 80]) == (1280, 0)


# ---------- search ----------

def test_face_dead_ahead_is_found_without_moving():
    w = World(face=(0, 200))
    r = run(w)
    assert r["searched"] is False and w.moves == [] and r["sighting"]["sim"] == 0.7


def test_face_stuck_between_two_stations_is_found():
    """Between two stations both views cut the face off, so identity fails at both."""
    w = World(face=(-200, 200))
    r = run(w)
    assert r is not None and r["searched"] is True
    assert abs(r["position"][0] - (-200)) <= 60
    assert r["sighting"]["sim"] == 0.7


@pytest.mark.parametrize("k", [0.55, 0.8])
def test_gap_face_is_found_even_if_pixel_scale_is_off(k):
    w = World(face=(-230, 260), k=k)
    r = run(w)
    assert r is not None and r["sighting"]["sim"] == 0.7


def test_starts_from_the_last_known_position():
    w = World(face=(600, 300), pos=(0, 200))
    r = run(w, last=(590, 290))
    assert r is not None
    assert w.moves[0] == (590, 290) and len(w.moves) == 1


def test_never_shoots_while_the_head_is_still_turning():
    w = World(face=(-800, 400))
    assert run(w) is not None
    assert w.blurry_frames == 0


def test_does_not_revisit_the_pose_it_started_from():
    w = World(face=None, pos=(10, 195))
    assert run(w) is None
    assert (0, 200) not in w.moves
    assert len(w.moves) == len(STATIONS) - 1


def test_someone_else_gives_up_and_terminates():
    """An unknown face is chased a few steps per station at most, never forever."""
    w = World(face=(0, 200), impostor=True)
    assert run(w) is None
    assert len(w.moves) <= len(STATIONS) * 3


def test_camera_error_at_one_station_does_not_end_the_search():
    w = World(face=(400, 200), bad_frames={1, 2})
    r = run(w)
    assert r is not None


def test_no_identity_db_needs_two_frames():
    """Without a face database one frame is not enough."""
    calls = []
    w = World(face=(0, 200))

    def see_once(img):
        calls.append(1)
        s = w.see(img)
        return s if len(calls) == 1 else None    # a "face" in the first frame only = false positive

    r = fl.search(w, see_once, [], trace=Notes(), sleep=w.sleep, clock=w.clock, confirm=2)
    assert r is None and len(calls) == 2


# ---------- last position ----------

def test_last_position_roundtrip_and_garbage(tmp_path):
    p = str(tmp_path / "state.json")
    assert fl.load_last(p) is None
    fl.save_last(p, (412, 187))
    assert fl.load_last(p) == (412, 187)
    assert os.listdir(tmp_path) == ["state.json"]      # atomic write leaves no temp file
    with open(p, "w") as f:
        f.write("{not json")
    assert fl.load_last(p) is None
    with open(p, "w") as f:
        json.dump({"yaw": "x"}, f)
    assert fl.load_last(p) is None


# ---------- false candidates ----------

class Wall(World):
    """A wall with a lamp: reported as a half-frame "face" while the identity model sees nothing."""

    def __init__(self, bbox, **kw):
        super().__init__(face=None, **kw)
        self.ghost = bbox

    def see(self, img):
        if img[2]:
            return None
        return {"bbox": list(self.ghost), "score": 0.55, "sim": None}


def test_giant_blob_is_not_chased():
    w = Wall([0, 36, 182, 182])
    notes = Notes()
    r = fl.search(w, w.see, STATIONS, trace=notes, sleep=w.sleep, clock=w.clock)
    assert r is None
    assert len(w.moves) == len(STATIONS) - 1      # one look per station, no chasing
    assert set(notes.frames) == {"too_big"}


def test_face_sized_ghost_is_chased_once_not_twice():
    """A face-sized false positive deserves one step; if there is still no face, no second one."""
    w = Wall([0, 77, 75, 75])
    r = fl.search(w, w.see, [(400, 200)], trace=Notes(), sleep=w.sleep, clock=w.clock)
    assert r is None
    assert len(w.moves) == 1 + 2          # 1 step here + go to (400,200) + 1 step there
