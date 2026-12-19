#!/usr/bin/env python3
"""Fetch and verify the Russian microWakeWord model used by the experimental build."""
from __future__ import annotations

import hashlib
import pathlib
import urllib.request

URL = "https://raw.githubusercontent.com/olegchumakov/microwakeword-models/main/alisa/alisa_mww.tflite"
EXPECTED_SIZE = 86640
EXPECTED_GIT_BLOB_SHA1 = "72bebc3679b40029b9f79cc93572bb52f44d9a1e"
DESTINATION = pathlib.Path(__file__).resolve().parents[1] / "audio" / "wake_words" / "alisa_mww.tflite"


def git_blob_sha1(data: bytes) -> str:
    return hashlib.sha1(b"blob " + str(len(data)).encode() + bytes([0]) + data).hexdigest()


def main() -> None:
    request = urllib.request.Request(URL, headers={"User-Agent": "xiaozhi-alisa-build"})
    with urllib.request.urlopen(request, timeout=30) as response:
        data = response.read()

    if len(data) != EXPECTED_SIZE:
        raise SystemExit(f"Model size mismatch: expected {EXPECTED_SIZE}, got {len(data)}")
    if data[4:8] != b"TFL3":
        raise SystemExit("Downloaded file is not a TensorFlow Lite model (missing TFL3 magic)")
    actual_sha = git_blob_sha1(data)
    if actual_sha != EXPECTED_GIT_BLOB_SHA1:
        raise SystemExit(f"Model integrity check failed: expected {EXPECTED_GIT_BLOB_SHA1}, got {actual_sha}")

    DESTINATION.parent.mkdir(parents=True, exist_ok=True)
    DESTINATION.write_bytes(data)
    print(f"Verified Russian wake-word model: {DESTINATION} ({len(data)} bytes, git blob {actual_sha})")


if __name__ == "__main__":
    main()
