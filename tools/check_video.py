#!/usr/bin/env python3
"""Reject files that playvideo.tat cannot open before they reach the image.

The check is structural only: RIFF/AVI containers, a video stream whose frames
use BI_RGB, BI_RLE8 or MJPEG, and an optional 8/16-bit PCM audio stream.
"""

import struct
import sys
from pathlib import Path

COMPRESSIONS = {0: "BI_RGB", 1: "BI_RLE8", 0x47504A4D: "MJPEG"}


def fail(message):
    print(f"check_video: {message}", file=sys.stderr)
    raise SystemExit(1)


def walk(data, start, end):
    """Yield (id, data_start, size) for the chunks between start and end."""
    pos = start
    while pos + 8 <= end:
        tag = data[pos:pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        body = pos + 8
        if body + size > end:
            fail("truncated chunk at offset %d" % pos)
        yield tag, body, size
        pos = body + size + (size & 1)


def check(path):
    if path.suffix.lower() != ".avi":
        fail(f"{path.name} is not a .avi file")
    data = path.read_bytes()
    if len(data) < 24 or data[0:4] != b"RIFF" or data[8:12] != b"AVI ":
        fail(f"{path.name} is not a RIFF AVI")
    riff_size = struct.unpack_from("<I", data, 4)[0]
    if riff_size < 16 or riff_size + 8 > len(data):
        fail(f"{path.name} is shorter than its RIFF header claims")
    riff_end = riff_size + 8
    if data[12:16] != b"LIST" or data[20:24] != b"hdrl":
        fail(f"{path.name} has no hdrl list")
    hdrl_size = struct.unpack_from("<I", data, 16)[0]
    if hdrl_size < 4 or 20 + hdrl_size > riff_end:
        fail(f"{path.name}: hdrl list size is invalid")

    streams = {}
    stream_type = None
    has_video = has_audio = False
    has_movi = False
    has_hdrl = False

    def scan(start, end):
        nonlocal stream_type, has_video, has_audio, has_movi, has_hdrl
        for tag, body, size in walk(data, start, end):
            if tag == b"LIST":
                if size < 4:
                    fail(f"{path.name}: LIST chunk is too short")
                kind = data[body:body + 4]
                if kind == b"hdrl":
                    has_hdrl = True
                elif kind == b"movi":
                    has_movi = True
                elif kind == b"strl":
                    stream_type = None
                scan(body + 4, body + size)
            elif tag == b"strh":
                if size < 4:
                    fail(f"{path.name}: strh chunk is too short")
                stream_type = data[body:body + 4].decode("latin1", "replace")
            elif tag == b"strf" and stream_type in ("vids", "auds"):
                if stream_type == "vids":
                    if size < 40:
                        fail(f"{path.name}: video strf is too short")
                    width, height = struct.unpack_from("<ii", data, body + 4)
                    bits = struct.unpack_from("<H", data, body + 14)[0]
                    codec = struct.unpack_from("<I", data, body + 16)[0]
                    if width <= 0 or width > 4096 or height == 0 or \
                       height < -4096 or height > 4096:
                        fail(f"{path.name}: video stream has unsupported size")
                    if codec not in COMPRESSIONS:
                        fail(f"{path.name}: unsupported codec 0x{codec:08x}")
                    if codec == 0x47504A4D and height <= 0:
                        fail(f"{path.name}: MJPEG stream has invalid height")
                    if codec == 0:
                        if bits not in (8, 24, 32):
                            fail(f"{path.name}: unsupported BI_RGB depth {bits}")
                        if bits == 8:
                            used = struct.unpack_from("<I", data, body + 32)[0]
                            if not used or used > 256:
                                used = 256
                            if size < 40 + used * 4:
                                fail(f"{path.name}: 8-bit video palette is truncated")
                    if codec == 1 and bits != 8:
                        fail(f"{path.name}: BI_RLE8 must be 8-bit")
                    streams.setdefault("video", COMPRESSIONS[codec])
                    has_video = True
                else:
                    if size < 16:
                        fail(f"{path.name}: audio strf is too short")
                    fmt, channels = struct.unpack_from("<HH", data, body)
                    rate = struct.unpack_from("<I", data, body + 4)[0]
                    bits = struct.unpack_from("<H", data, body + 14)[0]
                    if fmt != 1:
                        fail(f"{path.name}: audio stream is not PCM")
                    if channels not in (1, 2) or rate == 0 or bits not in (8, 16):
                        fail(f"{path.name}: audio stream is not 8/16-bit mono or stereo PCM")
                    streams.setdefault("audio", f"PCM {rate} Hz {bits}-bit")
                    has_audio = True

    scan(12, riff_end)
    if not has_hdrl:
        fail(f"{path.name} has no hdrl list")
    if not has_video:
        fail(f"{path.name} has no video stream")
    if not has_movi:
        fail(f"{path.name} has no movi list")
    summary = ", ".join(f"{k}={v}" for k, v in streams.items())
    print(f"videos: {path.name} ok ({summary})")
    return data


def main():
    if len(sys.argv) < 2:
        fail("usage: check_video.py <file.avi> [...]")
    for name in sys.argv[1:]:
        check(Path(name))


if __name__ == "__main__":
    main()
