# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#

"""Unit tests for M5 multithreading validation helpers and runner --workers flags."""

from __future__ import annotations

from pathlib import Path
import struct
import tempfile
import unittest
import zlib

import multithreading_stress as ms
import run_place
import run_stress


def _write_test_png(path: Path, width: int, height: int, rgba_pixels: list[tuple[int, int, int, int]]) -> None:
    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw.extend(rgba_pixels[y * width + x])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"".join(
        [
            ms.PNG_SIGNATURE,
            chunk(b"IHDR", ihdr),
            chunk(b"IDAT", zlib.compress(bytes(raw))),
            chunk(b"IEND", b""),
        ]
    )
    path.write_bytes(png)


class MultithreadingStressTests(unittest.TestCase):
    def test_worker_flag_parsing(self) -> None:
        self.assertEqual(run_place.parse_args([]).workers, 0)
        self.assertEqual(run_place.parse_args(["--workers", "8"]).workers, 8)
        self.assertEqual(run_stress.parse_args([]).workers, 0)
        self.assertEqual(run_stress.parse_args(["--workers", "16"]).workers, 16)
        mt_args = ms.parse_args(["--workers-list", "1,4,32", "--transition-cycles", "20", "--visual-equiv"])
        self.assertEqual(mt_args.workers_list, "1,4,32")
        self.assertEqual(mt_args.transition_cycles, 20)
        self.assertTrue(mt_args.visual_equiv)

    def test_scan_logs_for_errors(self) -> None:
        self.assertEqual(ms.scan_logs_for_errors("loaded start\nRHI ok\n", "normal info\n"), [])
        hits = ms.scan_logs_for_errors(
            "TASK STALL in draw\nVUID-VkCmd-bad something\n",
            "Sys_Error: assert failed\n",
        )
        self.assertEqual(len(hits), 3)

    def test_png_decode_and_compare(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p1 = Path(tmp) / "a.png"
            p2 = Path(tmp) / "b.png"
            _write_test_png(p1, 2, 2, [(100, 120, 140, 255)] * 4)
            _write_test_png(p2, 2, 2, [(102, 120, 140, 255)] * 4)
            diff = ms.compare_png_images(p1, p2)
            self.assertAlmostEqual(diff["mae_rgb"], 2.0 / 3.0, places=5)
            self.assertEqual(diff["max_channel_diff"], 2.0)
            self.assertEqual(diff["pct_pixels_diff_gt_8"], 0.0)

    def test_check_visual_equivalence_and_dump_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shots_a = []
            shots_b = []
            for idx in range(4):
                pa = root / f"a{idx}.png"
                pb = root / f"b{idx}.png"
                _write_test_png(pa, 2, 2, [(80, 90, 100, 255)] * 4)
                _write_test_png(pb, 2, 2, [(81, 90, 100, 255)] * 4)
                shots_a.append(pa)
                shots_b.append(pb)
            da = root / "a.dump"
            db = root / "b.dump"
            da.write_text("# hdr\ncalls_geometry,calls_lights,fps\n100,20,120.0\n", encoding="utf-8")
            db.write_text("# hdr\ncalls_geometry,calls_lights,fps\n100,20,240.0\n", encoding="utf-8")
            res = ms._check_visual_equivalence(
                {"screenshots": shots_a, "dumps": [da, da]},
                {"screenshots": shots_b, "dumps": [db, db]},
            )
            self.assertEqual(len(res["images"]), 4)
            self.assertIn("static_textured", res["stats"])

            bad_dump = root / "bad.dump"
            bad_dump.write_text("# hdr\ncalls_geometry,calls_lights,fps\n0,0,240.0\n", encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "UI-only/console mode"):
                ms._check_visual_equivalence(
                    {"screenshots": shots_a, "dumps": [bad_dump, bad_dump]},
                    {"screenshots": shots_b, "dumps": [bad_dump, bad_dump]},
                )


if __name__ == "__main__":
    unittest.main()
