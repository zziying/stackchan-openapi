"""Compile and run the Arduino-free parts of the firmware on the host (cases in test_*.cpp)."""
import glob
import os
import shutil
import subprocess

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
CXX = shutil.which("clang++") or shutil.which("g++")
SOURCES = sorted(glob.glob(os.path.join(HERE, "test_*.cpp")))


@pytest.mark.skipif(CXX is None, reason="needs clang++ or g++")
@pytest.mark.parametrize("src", SOURCES, ids=[os.path.basename(s) for s in SOURCES])
def test_firmware_host_build(src, tmp_path):
    exe = tmp_path / "host_test"
    build = subprocess.run(
        [CXX, "-std=c++17", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-g", src, "-o", str(exe)],
        capture_output=True, text=True)
    assert build.returncode == 0, build.stderr[-3000:]
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    assert run.returncode == 0, (run.stdout + run.stderr)[-3000:]
