"""Split a block-aligned raw userdata image into Android sparse v1 files."""

import argparse
import shutil
import struct
import sys
from fnmatch import fnmatch
from pathlib import Path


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


def check_output(directory):
    for entry in directory.iterdir():
        if fnmatch(entry.name, PREFIX + "*.img"):
            raise FileExistsError(f"Sparse part already exists: {entry}")


def publish_parts(parts, directory):
    published = []
    try:
        # Publish 000 last so an interrupted conversion fails flash preflight.
        for part in reversed(parts):
            destination = directory / part.name
            try:
                destination.lstat()
            except FileNotFoundError:
                pass
            else:
                raise FileExistsError(f"Sparse part already exists: {destination}")
            part.rename(destination)
            published.append(destination)
    except BaseException:
        for destination in reversed(published):
            destination.unlink(missing_ok=True)
        raise


def convert(image, directory):
    total, extra = divmod(image.stat().st_size, BLOCK)
    if not total or extra:
        raise ValueError(f"Expected a nonempty image aligned to {BLOCK} bytes")
    # Reserve space for a leading skip, RAW and a trailing skip.
    capacity = (MAX_BYTES - HEADER.size - 3 * CHUNK.size) // BLOCK
    part_count = (total + capacity - 1) // capacity
    if part_count > 1000:
        raise ValueError("Image exceeds the 000-999 part numbering range")
    directory.mkdir(parents=True, exist_ok=True)

    # An exclusive staging directory keeps concurrent conversions from
    # publishing to the same output directory.
    staging = directory / ".img2simg-staging"
    try:
        staging.mkdir()
    except FileExistsError as error:
        raise FileExistsError(f"Staging path already exists: {staging}") from error
    try:
        check_output(directory)
        parts = []
        with image.open("rb") as source:
            for index, start in enumerate(range(0, total, capacity)):
                blocks = min(capacity, total - start)
                part = staging / f"{PREFIX}{index:03d}.img"
                with part.open("xb") as output:
                    write_part(source, output, start, blocks, total)
                    megabytes = output.tell() / 1_000_000
                parts.append(part)
                # Round down so only the final part reports 100%.
                percent = (10_000 * (start + blocks) // total) / 100
                print(f"Part {index + 1}/{part_count}: {megabytes:.3f} MB written "
                      f"({percent:.2f}%)", flush=True)
            if source.read(1):
                raise ValueError("Input image grew during conversion")
        check_output(directory)
        publish_parts(parts, directory)
    finally:
        shutil.rmtree(staging)
    for part in parts:
        print(directory / part.name)


if __name__ == "__main__":
    # Redirected Windows stdout may use a code page that cannot encode a path.
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("output_dir", type=Path, nargs="?", default=Path.cwd())
    args = parser.parse_args()
    try:
        convert(args.image, args.output_dir)
    except (OSError, ValueError, EOFError) as error:
        parser.error(str(error))
    except KeyboardInterrupt:
        parser.exit(130, "Conversion interrupted\n")
