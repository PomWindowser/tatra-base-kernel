#!/usr/bin/env python3
"""Pad a flat binary to a fixed size without ever truncating it."""

import sys
from pathlib import Path

size = int(sys.argv[1], 0)
path = Path(sys.argv[2])
data = path.read_bytes()
if len(data) > size:
    raise SystemExit(f"{path} is {len(data)} bytes, larger than {size}")
path.write_bytes(data + b"\x00" * (size - len(data)))
print(f"padded {path}: {len(data)} -> {size} bytes")
