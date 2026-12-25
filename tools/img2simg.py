"""Split a block-aligned raw userdata image into Android sparse v1 files."""

import argparse
import struct
from pathlib import Path
from tempfile import TemporaryDirectory


HEADER = struct.Struct("<I4H4I")
CHUNK = struct.Struct("<2H2I")
RAW = 0xCAC1
DONT_CARE = 0xCAC3
BLOCK = 4096
MAX_BYTES = 700_000_000  # Keep complete parts below liuqin's 805306368-byte fastboot limit.
PREFIX = "userdata-root.sparse."


def write_part(source, output, start, blocks, total):
    # Other parts own the skipped blocks. Write even all-zero input as RAW
    # so old data on the target cannot survive inside this part's range.
    tail = total - start - blocks
    count = 1 + int(start > 0) + int(tail > 0)
    output.write(HEADER.pack(0xED26FF3A, 1, 0, HEADER.size, CHUNK.size,
                             BLOCK, total, count, 0))
    if start:
        output.write(CHUNK.pack(DONT_CARE, 0, start, CHUNK.size))

    remaining = blocks * BLOCK
    output.write(CHUNK.pack(RAW, 0, blocks, CHUNK.size + remaining))
    while remaining:
        data = source.read(min(remaining, 1024 * 1024))
        if not data:
            raise EOFError("Input image ended early")
        output.write(data)
        remaining -= len(data)

    if tail:
        output.write(CHUNK.pack(DONT_CARE, 0, tail, CHUNK.size))


def convert(image, directory):
    total, extra = divmod(image.stat().st_size, BLOCK)
    if not total or extra:
        raise ValueError(f"Expected a nonempty image aligned to {BLOCK} bytes")
    # Reserve space for a leading skip, RAW and a trailing skip.
    capacity = (MAX_BYTES - HEADER.size - 3 * CHUNK.size) // BLOCK
    if total > 1000 * capacity:
        raise ValueError("Image exceeds the 000-999 part numbering range")
    directory.mkdir(parents=True, exist_ok=True)
    if any(directory.glob(PREFIX + "*.img")):
        raise ValueError("Use an output directory without existing sparse parts")

    # Publish 000 last so an interrupted conversion fails flash preflight.
    with TemporaryDirectory(dir=directory) as staging:
        parts = []
        with image.open("rb") as source:
            for index, start in enumerate(range(0, total, capacity)):
                part = Path(staging) / f"{PREFIX}{index:03d}.img"
                with part.open("xb") as output:
                    write_part(source, output, start, min(capacity, total - start), total)
                parts.append(part)
        for part in reversed(parts):
            part.rename(directory / part.name)
        for part in parts:
            print(directory / part.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("output_dir", type=Path, nargs="?", default=Path.cwd())
    args = parser.parse_args()
    try:
        convert(args.image, args.output_dir)
    except (OSError, ValueError, EOFError) as error:
        parser.error(str(error))
