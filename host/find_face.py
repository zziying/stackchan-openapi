#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10,<3.13"
# dependencies = ["opencv-python", "mediapipe", "numpy", "requests"]
# ///
"""
One-shot face finder for StackChan.
Checks the current view, then scans outward from where the face was last found; centers on it,
then exits. MediaPipe proposes a face; with --face-db, InsightFace ArcFace decides whether it is
the right person. The search logic lives in find_logic.py.
Exit code 0 = found, 1 = not found.

Usage:
  python find_face.py                          # detect any face
  python find_face.py --face-db face.pkl       # detect + verify identity
  python find_face.py --host 192.168.0.100     # custom StackChan IP
  python find_face.py --trace trace/           # keep every frame + why it was rejected
"""
import os, sys, warnings, logging

os.environ["GLOG_minloglevel"] = "3"
os.environ["TF_CPP_MIN_LOG_LEVEL"] = "3"
os.environ["ONNXRUNTIME_LOG_LEVEL"] = "3"
warnings.filterwarnings("ignore")
logging.disable(logging.CRITICAL)

_saved_stdout = os.dup(1)
_saved_stderr = os.dup(2)
_devnull_fd = os.open(os.devnull, os.O_WRONLY)
os.dup2(_devnull_fd, 1)
os.dup2(_devnull_fd, 2)
# stderr is muted from here on, so report crashes (e.g. a missing package) on the saved one
sys.excepthook = lambda t, e, tb: os.write(_saved_stderr, f"find_face: {t.__name__}: {e}\n".encode())

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import cv2
import numpy as np
import time
import json
import pickle
import argparse
import mediapipe as mp
from mediapipe.tasks import python as mp_python
from mediapipe.tasks.python import vision

import find_logic as fl
from curl_session import get_session
from find_trace import Trace

HERE = os.path.dirname(os.path.abspath(__file__))

MODEL_PATH = os.path.join(HERE, "models", "blaze_face_short_range.tflite")
MODEL_URL = "https://storage.googleapis.com/mediapipe-models/face_detector/blaze_face_short_range/float16/latest/blaze_face_short_range.tflite"
LAST_POS = os.path.join(HERE, ".find_face_last.json")   # where the face was last found; the next scan starts there

# With a face database, MediaPipe only has to say "maybe a face here"; identity decides
CANDIDATE_CONF = 0.4
CANDIDATE_SIZE = 40
# Without one nothing else filters false positives: stricter, plus two frames in a row
MIN_CONFIDENCE = 0.5
MIN_FACE_SIZE = 60
CENTER_STEPS = 8
# Cosine similarity. Measured on one person with this camera: whole face 0.52-0.79, lower half
# covered 0.37-0.46. Raise it with --threshold if it mistakes other people for you.
IDENTITY_THRESHOLD = 0.35
SEARCH_SPEED = 1000   # 40 degrees until settled: 1.1s at speed 400, 0.6s at 1000

SEARCH_POSITIONS = [
    (0, 200),
    (-400, 200),
    (400, 200),
    (0, 400),
    (-400, 400),
    (400, 400),
    (-800, 200),
    (800, 200),
    (-800, 400),
    (800, 400),
    (0, 0),
    (0, 600),
]

session = get_session()
base_url = None
trace = fl.NoTrace()
face_recognizer = None
target_embedding = None


def ensure_model():
    import urllib.request
    if not os.path.exists(MODEL_PATH):
        os.makedirs(os.path.dirname(MODEL_PATH), exist_ok=True)
        urllib.request.urlretrieve(MODEL_URL, MODEL_PATH)


def load_face_db(path):
    global face_recognizer, target_embedding
    if not path:
        return
    with open(path, "rb") as f:
        data = pickle.load(f)
    target_embedding = data["embedding"]
    import onnxruntime as ort
    ort.set_default_logger_severity(3)
    from insightface.app import FaceAnalysis
    face_recognizer = FaceAnalysis(name="buffalo_l",
                                   allowed_modules=["detection", "recognition"],
                                   providers=["CPUExecutionProvider"])
    face_recognizer.prepare(ctx_id=0, det_size=(320, 320))


def output(data):
    trace.finish(data)
    os.write(_saved_stdout, (json.dumps(data) + "\n").encode())


def verify_identity(img):
    """Similarity of the largest face to the target, or None if the identity model sees no face."""
    faces = face_recognizer.get(img)
    if not faces:
        return None   # not the same as a low similarity
    face = max(faces, key=lambda f: (f.bbox[2] - f.bbox[0]) * (f.bbox[3] - f.bbox[1]))
    return float(np.dot(face.normed_embedding, target_embedding))


def detect(detector, img, min_conf, min_size):
    """Largest face MediaPipe sees -> (bbox|None, reason, info)."""
    rgb = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
    mp_img = mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb)
    results = detector.detect(mp_img)
    if not results.detections:
        return None, "no_face", {}
    det = max(results.detections,
              key=lambda d: d.bounding_box.width * d.bounding_box.height)
    b = det.bounding_box
    bbox = [b.origin_x, b.origin_y, b.width, b.height]
    info = {"score": round(det.categories[0].score, 2), "bbox": bbox}
    if det.categories[0].score < min_conf:
        return None, "low_conf", info
    if b.width < min_size or b.height < min_size:
        return None, "too_small", info
    return bbox, "ok", info


class Device:
    """What find_logic needs: turn, read back, take a frame."""
    last_jpeg = None

    def move(self, yaw, pitch, speed=SEARCH_SPEED):
        yaw = int(max(-1280, min(1280, yaw)))
        pitch = int(max(0, min(900, pitch)))
        session.get(f"{base_url}/servo",
                    params={"yaw": yaw, "pitch": pitch, "speed": speed},
                    timeout=3)

    def read_pos(self):
        data = session.get(f"{base_url}/status", timeout=3).json()
        return data["yaw"], data["pitch"]

    def frame(self):
        r = session.get(f"{base_url}/camera", timeout=5)
        r.raise_for_status()
        self.last_jpeg = r.content
        return cv2.imdecode(np.frombuffer(r.content, np.uint8), cv2.IMREAD_COLOR)


def set_face(expr):
    try:
        session.get(f"{base_url}/face", params={"expr": expr}, timeout=2)
    except Exception:
        pass


def center_on_face(dev, detector, pos):
    """Nudge until the face sits in the middle. Returns (centered, final pos)."""
    missed = 0
    for _ in range(CENTER_STEPS):
        try:
            bbox, reason, info = detect(detector, dev.frame(), CANDIDATE_CONF, CANDIDATE_SIZE)
            trace.frame(dev.last_jpeg, "center_" + reason, **info)
            if bbox is None:
                missed += 1
                if missed >= 3:
                    return False, pos
                time.sleep(0.2)
                continue
            missed = 0
            if fl.is_centered(bbox):
                return True, pos
            target = fl.recenter_target(pos, bbox)
            dev.move(*target)
            pos, _ = fl.wait_settled(dev.read_pos, target)
        except Exception as e:
            trace.note("error", repr(e))
            missed += 1
            if missed >= 3:
                return False, pos
    return False, pos


def main():
    global base_url, trace
    parser = argparse.ArgumentParser(description="StackChan face finder")
    parser.add_argument("--host", default=os.environ.get("STACKCHAN_HOST", "192.168.0.162"),
                        help="StackChan IP address (default: $STACKCHAN_HOST or 192.168.0.162)")
    parser.add_argument("--face-db", default=None,
                        help="Path to face embedding .pkl for identity verification")
    parser.add_argument("--threshold", type=float, default=IDENTITY_THRESHOLD,
                        help=f"Minimum similarity with --face-db (default: {IDENTITY_THRESHOLD})")
    parser.add_argument("--save-photo", default=None,
                        help="Save photo to this path when face is found")
    parser.add_argument("--trace", default=None, metavar="DIR",
                        help="Log each run and keep its frames in DIR (contains photos of people)")
    args = parse_args(parser)

    base_url = f"http://{args.host}"
    if args.trace:
        trace = Trace(args.trace)
    trace.mark("start")
    ensure_model()
    load_face_db(args.face_db)
    has_recognition = face_recognizer is not None
    min_conf, min_size = (CANDIDATE_CONF, CANDIDATE_SIZE) if has_recognition else (MIN_CONFIDENCE, MIN_FACE_SIZE)

    options = vision.FaceDetectorOptions(
        base_options=mp_python.BaseOptions(model_asset_path=MODEL_PATH),
        min_detection_confidence=min_conf)
    detector = vision.FaceDetector.create_from_options(options)
    trace.mark("models_loaded")

    def see(img):
        bbox, reason, info = detect(detector, img, min_conf, min_size)
        if bbox is None:
            return {"reject": reason, **info}
        sim = verify_identity(img) if has_recognition else 1.0
        return {**info, "sim": None if sim is None else round(sim, 3)}

    dev = Device()
    last = fl.load_last(LAST_POS)
    hit = fl.search(dev, see, SEARCH_POSITIONS, last=last, trace=trace,
                    threshold=args.threshold,
                    confirm=1 if has_recognition else 2,
                    on_search=lambda: set_face("doubt"))

    if hit is None:
        set_face("sleepy")
        # wait facing the place where the face usually is
        dev.move(*(last or (0, 200)), speed=300)
        detector.close()
        output({"found": False})
        return 1

    set_face("happy")
    centered, pos = center_on_face(dev, detector, hit["position"])
    detector.close()
    fl.save_last(LAST_POS, pos)
    if args.save_photo:
        try:
            cv2.imwrite(args.save_photo, dev.frame())
        except Exception as e:
            trace.note("error", repr(e))
    result = {"found": True, "search": hit["searched"],
              "position": list(pos),
              "confidence": hit["sighting"]["score"],
              "centered": centered}
    if has_recognition:
        result["similarity"] = hit["sighting"]["sim"]
    output(result)
    return 0


def parse_args(parser):
    """argparse prints to stdout/stderr, which are muted while the ML libraries load."""
    os.dup2(_saved_stdout, 1)
    os.dup2(_saved_stderr, 2)
    args = parser.parse_args()
    os.dup2(_devnull_fd, 1)
    os.dup2(_devnull_fd, 2)
    return args


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as e:   # e.g. device unreachable
        trace.finish({"crash": repr(e)})
        os.write(_saved_stderr, f"find_face: {e!r}\n".encode())
        sys.exit(2)
