import io
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

from tools import img2simg as sparse


class ConvertTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.image = root / "userdata é.img"
        self.output_dir = root / "sparse parts é"
        self.stdout = io.StringIO()
        # Allow two data blocks per part, including the worst-case headers.
        self.cap = sparse.HEADER.size + 3 * sparse.CHUNK.size + 2 * sparse.BLOCK

    def convert(self):
        with patch.object(sparse, "MAX_BYTES", self.cap), redirect_stdout(self.stdout):
            sparse.convert(self.image, self.output_dir)

    def test_sparse_round_trip_and_progress(self):
        source = b"".join(bytes([value]) * sparse.BLOCK for value in (1, 0, 3, 4, 5))
        self.image.write_bytes(source)
        with patch.object(self.stdout, "flush", wraps=self.stdout.flush) as flush:
            self.convert()
            self.assertEqual(flush.call_count, 3)
        parts = sorted(self.output_dir.iterdir())
        self.assertEqual([part.name for part in parts], [
            f"{sparse.PREFIX}{index:03d}.img" for index in range(3)
        ])
        self.assertEqual(self.stdout.getvalue().splitlines(), [
            "Part 1/3: 0.008 MB written (40.00%)",
            "Part 2/3: 0.008 MB written (80.00%)",
            "Part 3/3: 0.004 MB written (100.00%)",
            *map(str, parts),
        ])

        restored = bytearray(b"\xff" * len(source))
        for part, expected_ranges in zip(parts, [
            [(0xCAC1, 2), (0xCAC3, 3)],
            [(0xCAC3, 2), (0xCAC1, 2), (0xCAC3, 1)],
            [(0xCAC3, 4), (0xCAC1, 1)],
        ]):
            self.assertLessEqual(part.stat().st_size, self.cap)
            with part.open("rb") as stream:
                self.assertEqual(sparse.HEADER.unpack(stream.read(28)), (
                    0xED26FF3A, 1, 0, 28, 12, sparse.BLOCK, 5, len(expected_ranges), 0,
                ))
                offset = 0
                for kind, blocks in expected_ranges:
                    data_size = blocks * sparse.BLOCK if kind == 0xCAC1 else 0
                    self.assertEqual(sparse.CHUNK.unpack(stream.read(12)),
                                     (kind, 0, blocks, 12 + data_size))
                    if data_size:
                        restored[offset:offset + data_size] = stream.read(data_size)
                    offset += blocks * sparse.BLOCK
                self.assertEqual(offset, len(source))
                self.assertEqual(stream.read(), b"")
        self.assertEqual(restored, source)

    def test_alignment_and_part_count_validation(self):
        for size, error in ((0, "aligned"), (sparse.BLOCK + 1, "aligned"),
                            (2001 * sparse.BLOCK, "part numbering")):
            with self.subTest(size=size):
                with self.image.open("wb") as stream:
                    stream.truncate(size)
                with self.assertRaisesRegex(ValueError, error):
                    self.convert()
                self.assertFalse(self.output_dir.exists())

    def test_exact_capacity_uses_one_part(self):
        self.image.write_bytes(bytes(2 * sparse.BLOCK))
        self.convert()
        self.assertEqual(len(list(self.output_dir.iterdir())), 1)
        self.assertIn("Part 1/1: 0.008 MB written (100.00%)", self.stdout.getvalue())

    def test_existing_part_is_preserved(self):
        self.image.write_bytes(bytes(sparse.BLOCK))
        self.output_dir.mkdir()
        part = self.output_dir / f"{sparse.PREFIX}999.img"
        part.write_bytes(b"previous conversion")
        with self.assertRaisesRegex(FileExistsError, "Sparse part already exists"):
            self.convert()
        self.assertEqual(list(self.output_dir.iterdir()), [part])
        self.assertEqual(part.read_bytes(), b"previous conversion")

    def test_staging_path_is_exclusive(self):
        self.image.write_bytes(bytes(sparse.BLOCK))
        staging = self.output_dir / ".img2simg-staging"
        staging.mkdir(parents=True)
        with self.assertRaisesRegex(FileExistsError, "Staging path already exists"):
            self.convert()
        self.assertTrue(staging.is_dir())

    def test_part_created_during_conversion_is_preserved(self):
        self.image.write_bytes(bytes(3 * sparse.BLOCK))
        part = self.output_dir / f"{sparse.PREFIX}001.img"
        write_part = sparse.write_part

        def write_with_collision(*args):
            if not part.exists():
                part.write_bytes(b"arrived during conversion")
            write_part(*args)

        with patch.object(sparse, "write_part", write_with_collision):
            with self.assertRaisesRegex(FileExistsError, "Sparse part already exists"):
                self.convert()
        self.assertEqual(list(self.output_dir.iterdir()), [part])
        self.assertEqual(part.read_bytes(), b"arrived during conversion")

    def test_publish_failure_rolls_back_and_allows_retry(self):
        self.image.write_bytes(bytes(3 * sparse.BLOCK))
        rename = Path.rename

        def fail_on_first_part(source, destination):
            if source.name == f"{sparse.PREFIX}000.img":
                self.assertTrue((self.output_dir / f"{sparse.PREFIX}001.img").is_file())
                raise PermissionError("simulated rename failure")
            return rename(source, destination)

        with patch.object(Path, "rename", fail_on_first_part):
            with self.assertRaisesRegex(PermissionError, "simulated rename failure"):
                self.convert()
        self.assertEqual(list(self.output_dir.iterdir()), [])
        self.convert()
        self.assertEqual(len(list(self.output_dir.iterdir())), 2)


if __name__ == "__main__":
    unittest.main()
