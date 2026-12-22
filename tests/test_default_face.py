"""The header compiled into the firmware must match faces/ke_1am.json."""
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def test_default_face_header_is_up_to_date():
    spec = importlib.util.spec_from_file_location("embed", ROOT / "faces/embed.py")
    embed = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(embed)
    doc = json.loads((ROOT / "faces/ke_1am.json").read_text())
    assert (ROOT / "firmware/default_face.h").read_text() == embed.header(doc)
