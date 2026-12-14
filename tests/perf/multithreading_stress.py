#!/usr/bin/env python3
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

"""M5 multithreading validation: worker matrix, transition storm, and visual equivalence."""

from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
from datetime import datetime
import json
from pathlib import Path
import re
import shutil
import statistics
import struct
import subprocess
import sys
import time
from typing import Any
import uuid
import zlib

PERF_DIR = Path(__file__).resolve().parent
if str(PERF_DIR) not in sys.path:
    sys.path.insert(0, str(PERF_DIR))

from machine_guard import (  # noqa: E402
    MachineGuard,
    default_basedir,
    display_env,
    kill_process_gracefully,
    stage_ad_assets,
    test_stop_requested,
)

FATAL_LOG_PATTERNS = (
    re.compile(r"\bSys_Error\b", re.IGNORECASE),
    re.compile(r"QUAKE ERROR", re.IGNORECASE),
    re.compile(r"Assertion .* failed", re.IGNORECASE),
    re.compile(r"TASK STALL|Watchdog timeout", re.IGNORECASE),
    re.compile(r"\bVK_ERROR_[A-Z0-9_]+"),
    re.compile(r"\bVUID-[A-Za-z0-9_-]+"),
    re.compile(r"Vulkan call failed|FATAL:", re.IGNORECASE),
    re.compile(r"Segmentation fault|core dumped", re.IGNORECASE),
)

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
EQUIV_MAX_MAE_RGB = 18.0
EQUIV_MAX_LUMA_DELTA = 4.0
EQUIV_MAX_CALL_REL_DIFF = 0.05


def scan_logs_for_errors(console_text: str, stderr_text: str) -> list[str]:
    """Return fatal runtime/validation/stall log lines across console and stderr."""
    hits: list[str] = []
    for source, text in (("console", console_text), ("stderr", stderr_text)):
        for raw_line in text.splitlines():
            line = raw_line.strip()
            if not line:
                continue
            if any(pat.search(line) for pat in FATAL_LOG_PATTERNS):
                hits.append(f"{source}: {line}")
    return hits


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter_scanline(
    filter_type: int, raw: memoryview, prev: bytearray, bpp: int
) -> bytearray:
    row = bytearray(len(raw))
    if filter_type == 0:
        row[:] = raw
    elif filter_type == 1:
        for i, val in enumerate(raw):
            left = row[i - bpp] if i >= bpp else 0
            row[i] = (val + left) & 0xFF
    elif filter_type == 2:
        for i, val in enumerate(raw):
            row[i] = (val + prev[i]) & 0xFF
    elif filter_type == 3:
        for i, val in enumerate(raw):
            left = row[i - bpp] if i >= bpp else 0
            row[i] = (val + ((left + prev[i]) >> 1)) & 0xFF
    elif filter_type == 4:
        for i, val in enumerate(raw):
            left = row[i - bpp] if i >= bpp else 0
            up = prev[i]
            up_left = prev[i - bpp] if i >= bpp else 0
            row[i] = (val + _paeth_predictor(left, up, up_left)) & 0xFF
    else:
        raise ValueError(f"Unsupported PNG scanline filter type: {filter_type}")
    return row


def _parse_ihdr_chunk(payload: bytes, path: Path) -> tuple[int, int, int]:
    width, height, bit_depth, color_type, comp, flt, interlace = struct.unpack(">IIBBBBB", payload)
    if bit_depth != 8 or comp != 0 or flt != 0 or interlace != 0:
        raise ValueError(f"Unsupported PNG encoding in {path}")
    if color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG color_type {color_type} in {path}")
    return width, height, color_type


def _parse_png_chunks(data: bytes, path: Path) -> tuple[int, int, int, bytearray]:
    if len(data) < 8 or data[:8] != PNG_SIGNATURE:
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    width = 0
    height = 0
    color_type = -1
    idat = bytearray()
    while pos + 8 <= len(data):
        chunk_len = struct.unpack(">I", data[pos : pos + 4])[0]
        chunk_type = data[pos + 4 : pos + 8]
        chunk_start = pos + 8
        chunk_end = chunk_start + chunk_len
        pos = chunk_end + 4
        if chunk_type == b"IHDR":
            width, height, color_type = _parse_ihdr_chunk(data[chunk_start:chunk_end], path)
        elif chunk_type == b"IDAT":
            idat.extend(data[chunk_start:chunk_end])
        elif chunk_type == b"IEND":
            break
    if width <= 0 or height <= 0:
        raise ValueError(f"Missing IHDR in {path}")
    return width, height, color_type, idat


def _decode_scanlines_rgb(raw: memoryview, width: int, height: int, bpp: int) -> bytes:
    stride = width * bpp
    rgb = bytearray(width * height * 3)
    prev = bytearray(stride)
    out_off = 0
    for y in range(height):
        base = y * (1 + stride)
        row = _unfilter_scanline(raw[base], raw[base + 1 : base + 1 + stride], prev, bpp)
        prev = row
        if bpp == 3:
            rgb[out_off : out_off + stride] = row
            out_off += stride
        else:
            for x in range(width):
                s = x * 4
                rgb[out_off : out_off + 3] = row[s : s + 3]
                out_off += 3
    return bytes(rgb)


def decode_png_rgb(path: Path) -> tuple[int, int, bytes]:
    """Decode an 8-bit non-interlaced RGB/RGBA PNG into packed RGB bytes."""
    width, height, color_type, idat = _parse_png_chunks(path.read_bytes(), path)
    bpp = 3 if color_type == 2 else 4
    raw = memoryview(zlib.decompress(bytes(idat)))
    expected = height * (1 + width * bpp)
    if len(raw) != expected:
        raise ValueError(f"Unexpected decompressed PNG size in {path}: {len(raw)} != {expected}")
    return width, height, _decode_scanlines_rgb(raw, width, height, bpp)


def compare_png_images(path_a: Path, path_b: Path) -> dict[str, float]:
    """Compare two RGB/RGBA PNG images and return perceptual diff metrics."""
    w_a, h_a, rgb_a = decode_png_rgb(path_a)
    w_b, h_b, rgb_b = decode_png_rgb(path_b)
    if (w_a, h_a) != (w_b, h_b):
        raise ValueError(f"Screenshot size mismatch: {(w_a, h_a)} vs {(w_b, h_b)}")

    npix = w_a * h_a
    sum_abs = 0
    sum_luma_a = 0.0
    sum_luma_b = 0.0
    max_diff = 0
    pixels_gt_8 = 0

    for i in range(0, len(rgb_a), 3):
        ra, ga, ba = rgb_a[i], rgb_a[i + 1], rgb_a[i + 2]
        rb, gb, bb = rgb_b[i], rgb_b[i + 1], rgb_b[i + 2]
        dr = abs(ra - rb)
        dg = abs(ga - gb)
        db = abs(ba - bb)
        sum_abs += dr + dg + db
        m = max(dr, dg, db)
        if m > max_diff:
            max_diff = m
        if m > 8:
            pixels_gt_8 += 1
        sum_luma_a += 0.2126 * ra + 0.7152 * ga + 0.0722 * ba
        sum_luma_b += 0.2126 * rb + 0.7152 * gb + 0.0722 * bb

    mean_luma_a = sum_luma_a / npix
    mean_luma_b = sum_luma_b / npix
    return {
        "width": float(w_a),
        "height": float(h_a),
        "mae_rgb": sum_abs / (npix * 3.0),
        "mean_luma_a": mean_luma_a,
        "mean_luma_b": mean_luma_b,
        "mean_luma_diff": abs(mean_luma_a - mean_luma_b),
        "max_channel_diff": float(max_diff),
        "pct_pixels_diff_gt_8": 100.0 * pixels_gt_8 / npix,
    }


def summarize_stats_dump(dump_path: Path) -> dict[str, float]:
    """Compute median call counts from a stats-*.dump CSV."""
    lines = [
        line
        for line in dump_path.read_text(encoding="utf-8", errors="replace").splitlines()
        if line and not line.startswith("#")
    ]
    rows = list(csv.DictReader(lines))
    if not rows:
        raise ValueError(f"Empty stats dump: {dump_path}")
    out: dict[str, float] = {"samples": float(len(rows))}
    for col in ("calls_geometry", "calls_raster", "calls_lights", "fps"):
        vals = [float(r[col]) for r in rows if r.get(col) not in (None, "")]
        if vals:
            out[col] = statistics.median(vals)
    return out


def _wait_lines(count: int) -> list[str]:
    lines: list[str] = []
    remaining = count
    while remaining > 0:
        chunk = min(60, remaining)
        lines.append("wait;" * chunk)
        remaining -= chunk
    return lines


def _wait_process_with_marker(
    proc: subprocess.Popen[bytes],
    console_path: Path,
    marker: str,
    timeout_s: float,
    stderr_path: Path,
) -> None:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if test_stop_requested():
            raise RuntimeError(f"CANCELLED: stop requested while awaiting marker {marker!r}")
        rc = proc.poll()
        if stderr_path.is_file():
            err_txt = stderr_path.read_text(encoding="utf-8", errors="replace")
            if re.search(r"Vulkan call failed|FATAL|Sys_Error", err_txt):
                raise RuntimeError(f"Runtime stderr error: {err_txt.strip()}")
        if rc is not None:
            console_txt = console_path.read_text(encoding="utf-8", errors="replace") if console_path.is_file() else ""
            if rc != 0:
                raise RuntimeError(f"Runtime exited with non-zero code {rc}")
            if marker not in console_txt:
                raise RuntimeError(f"Runtime exited cleanly before writing marker {marker!r}")
            return
        time.sleep(0.1)
    raise RuntimeError(f"Timed out waiting for completion marker {marker!r}")


@dataclass(frozen=True)
class ScriptRunOptions:
    game: str
    cfg_text: str
    tag: str
    timeout_s: float = 120.0
    workers: int = 0
    no_sound: bool = True


def _build_quakeray_cmd(exe: Path, game: str, cfg_name: str, workers: int, no_sound: bool) -> list[str]:
    cmd = [
        str(exe),
        "-basedir",
        ".",
        "-game",
        game,
        "-window",
        "-width",
        "1280",
        "-height",
        "720",
        "-condebug",
        "+exec",
        cfg_name,
    ]
    if workers > 0:
        cmd.extend(["-workers", str(workers)])
    if no_sound:
        cmd.append("-nosound")
    return cmd


def _collect_new_files(src_dir: Path, pattern: str, old_files: set[Path], out_dir: Path, prefix: str, sort_mtime: bool) -> list[Path]:
    fresh = [p for p in src_dir.glob(pattern) if p not in old_files]
    fresh.sort(key=(lambda p: p.stat().st_mtime) if sort_mtime else (lambda p: p.name))
    suffix = ".dump" if pattern.endswith(".dump") else ".png"
    collected: list[Path] = []
    for idx, src in enumerate(fresh):
        dst = out_dir / f"{prefix}-{idx:02d}{suffix}"
        shutil.copy2(src, dst)
        src.unlink()
        collected.append(dst)
    return collected


def _restore_transient_files(config_path: Path, cfg_path: Path, saved_config: bytes | None) -> None:
    if saved_config is not None:
        config_path.write_bytes(saved_config)
    elif config_path.is_file():
        config_path.unlink()
    if cfg_path.is_file():
        cfg_path.unlink()


def _exec_quakeray_script(
    exe: Path,
    basedir: Path,
    out_dir: Path,
    options: ScriptRunOptions,
) -> dict[str, Any]:
    """Run quakeray with a transient script config, scan logs, and collect outputs cleanly."""
    game_dir = basedir / options.game
    game_dir.mkdir(parents=True, exist_ok=True)
    cfg_name = f"mt_{uuid.uuid4().hex[:8]}.cfg"
    cfg_path = game_dir / cfg_name
    config_path = game_dir / "config.cfg"
    console_path = basedir / "qconsole.log"
    stderr_path = out_dir / f"{options.tag}.stderr.log"
    stdout_path = out_dir / f"{options.tag}.stdout.log"

    saved_config = config_path.read_bytes() if config_path.is_file() else None
    old_dumps = set(game_dir.glob("stats-*.dump"))
    old_shots = set(game_dir.glob("screenshot*.png"))
    if console_path.is_file():
        console_path.unlink()

    cfg_path.write_text(options.cfg_text, encoding="ascii")
    proc: subprocess.Popen[bytes] | None = None
    try:
        cmd = _build_quakeray_cmd(exe, options.game, cfg_name, options.workers, options.no_sound)
        env = display_env({"SDL_VIDEODRIVER": "x11"})
        with stdout_path.open("wb") as out_f, stderr_path.open("wb") as err_f:
            proc = subprocess.Popen(cmd, cwd=str(basedir), env=env, stdout=out_f, stderr=err_f)
        _wait_process_with_marker(proc, console_path, "QR_MT_DONE", options.timeout_s, stderr_path)
    finally:
        kill_process_gracefully(proc)
        console_text = console_path.read_text(encoding="utf-8", errors="replace") if console_path.is_file() else ""
        stderr_text = stderr_path.read_text(encoding="utf-8", errors="replace") if stderr_path.is_file() else ""
        (out_dir / f"{options.tag}.console.log").write_text(console_text, encoding="utf-8")
        collected_dumps = _collect_new_files(game_dir, "stats-*.dump", old_dumps, out_dir, options.tag, True)
        collected_shots = _collect_new_files(game_dir, "screenshot*.png", old_shots, out_dir, options.tag, False)
        _restore_transient_files(config_path, cfg_path, saved_config)

    errors = scan_logs_for_errors(console_text, stderr_text)
    if errors:
        raise RuntimeError(f"Fatal errors in {options.tag}: " + "; ".join(errors[:5]))
    return {"tag": options.tag, "dumps": collected_dumps, "screenshots": collected_shots}


def _build_worker_matrix_cfg(run_token: str) -> str:
    return "\n".join(
        [
            "cl_startdemos 0",
            "stopdemo",
            "vid_vsync 3",
            "host_maxfps 0",
            "rt_stats 0",
            *_wait_lines(15),
            "map start",
            "wait;wait;",
            "cmd pext",
            *_wait_lines(20),
            "menu_close",
            "rt_stats 3",
            "rt_end_task_delay_ms 30",
            *_wait_lines(20),
            "rt_end_task_delay_ms 0",
            "rt_stats 0",
            *_wait_lines(10),
            f"echo {run_token}",
            "menu_main; toggleconsole; quit",
        ]
    ) + "\n"


def _build_transition_cfg(cycles: int, has_ad: bool, run_token: str) -> str:
    lines = [
        "cl_startdemos 0",
        "stopdemo",
        "vid_vsync 3",
        "host_maxfps 0",
        *_wait_lines(15),
    ]
    id1_seq = [
        ("map start", True, 12),
        ("restart", True, 10),
        ("map e1m1", True, 12),
        ("disconnect; menu_main", False, 8),
        ("map start", True, 12),
    ]
    ad_seq = [
        ("load qr_fuma_start", True, 12),
        ("restart", True, 10),
        ("load qr_ad_start", True, 12),
        ("load qr_ad_swamp", True, 12),
        ("disconnect; menu_main", False, 8),
    ]
    seq = ad_seq if has_ad else id1_seq
    fsr_modes = (2, 3, 4, 3)

    for i in range(cycles):
        cmd, needs_pext, wait_n = seq[i % len(seq)]
        stats_val = 3 if (i % 2 == 0) else 0
        fsr_val = fsr_modes[i % len(fsr_modes)]
        no_tex = 1 if (i % 4 == 1) else 0
        lines.extend(
            [
                f"rt_stats {stats_val}",
                f"rt_upscale_fsr31 {fsr_val}",
                f"rt_no_textures {no_tex}",
                cmd,
            ]
        )
        if needs_pext:
            lines.extend(["wait;wait;", "cmd pext", *_wait_lines(wait_n), "menu_close"])
        else:
            lines.extend(_wait_lines(wait_n))

    lines.extend(
        [
            "rt_no_textures 0",
            "rt_stats 0",
            *_wait_lines(6),
            f"echo {run_token}",
            "menu_main; toggleconsole; quit",
        ]
    )
    return "\n".join(lines) + "\n"


def _build_visual_equiv_cfg(map_cmd: str, run_token: str) -> str:
    return "\n".join(
        [
            "cl_startdemos 0",
            "stopdemo",
            "vid_vsync 3",
            "host_maxfps 0",
            "rt_stats 0",
            "rt_stats_interval 0.1",
            "rt_upscale_fsr31 3",
            "rt_denoiser 1",
            "rt_gi_level 1",
            "rt_no_textures 0",
            *_wait_lines(30),
            map_cmd,
            "wait;wait;",
            "cmd pext",
            *_wait_lines(35),
            "menu_close",
            "host_framerate 0.0166667",
            *_wait_lines(25),
            "screenshot",
            *_wait_lines(20),
            "rt_stats 3",
            "rt_stats_dump_start",
            *_wait_lines(30),
            "rt_stats_dump_end",
            *_wait_lines(20),
            "rt_stats 0",
            "rt_no_textures 1",
            *_wait_lines(30),
            "screenshot",
            *_wait_lines(20),
            "rt_stats 3",
            "rt_stats_dump_start",
            *_wait_lines(30),
            "rt_stats_dump_end",
            *_wait_lines(20),
            "rt_stats 0",
            "+right",
            *_wait_lines(12),
            "-right",
            "+forward",
            *_wait_lines(12),
            "-forward",
            "rt_no_textures 0",
            *_wait_lines(25),
            "screenshot",
            *_wait_lines(20),
            "rt_no_textures 1",
            *_wait_lines(25),
            "screenshot",
            *_wait_lines(20),
            "host_framerate 0",
            "rt_no_textures 0",
            "rt_stats 0",
            f"echo {run_token}",
            "menu_main; toggleconsole; quit",
        ]
    ) + "\n"


def _check_visual_equivalence(res_a: dict[str, Any], res_b: dict[str, Any]) -> dict[str, Any]:
    labels = ["static_textured", "static_gray_unlit", "motion_textured", "motion_gray_unlit"]
    if len(res_a["screenshots"]) != 4 or len(res_b["screenshots"]) != 4:
        raise RuntimeError(
            f"Expected 4 screenshots per worker count, got {len(res_a['screenshots'])} vs {len(res_b['screenshots'])}"
        )

    image_metrics: dict[str, dict[str, float]] = {}
    for label, shot_a, shot_b in zip(labels, res_a["screenshots"], res_b["screenshots"], strict=True):
        metrics = compare_png_images(shot_a, shot_b)
        image_metrics[label] = metrics
        if metrics["mae_rgb"] > EQUIV_MAX_MAE_RGB:
            raise RuntimeError(f"Visual equivalence MAE too high in {label}: {metrics['mae_rgb']:.2f}")
        if metrics["mean_luma_diff"] > EQUIV_MAX_LUMA_DELTA:
            raise RuntimeError(f"Mean luma drift too high in {label}: {metrics['mean_luma_diff']:.2f}")

    if len(res_a["dumps"]) < 2 or len(res_b["dumps"]) < 2:
        raise RuntimeError(
            f"Expected at least 2 stats dumps per worker count, got {len(res_a['dumps'])} vs {len(res_b['dumps'])}"
        )

    stats_metrics: dict[str, Any] = {}
    for idx, label in enumerate(("static_textured", "static_gray_unlit")):
        sa = summarize_stats_dump(res_a["dumps"][idx])
        sb = summarize_stats_dump(res_b["dumps"][idx])
        if sa.get("calls_geometry", 0.0) <= 0.0 or sb.get("calls_geometry", 0.0) <= 0.0:
            raise RuntimeError(
                f"Capture stayed in UI-only/console mode (calls_geometry <= 0) in {label}: "
                f"{sa.get('calls_geometry', 0.0)} vs {sb.get('calls_geometry', 0.0)}"
            )
        for key in ("calls_geometry", "calls_lights"):
            va = sa.get(key, 0.0)
            vb = sb.get(key, 0.0)
            rel = abs(va - vb) / max(1.0, abs(va))
            if rel > EQUIV_MAX_CALL_REL_DIFF:
                raise RuntimeError(f"Scene submission {key} mismatch in {label}: {va} vs {vb}")
        stats_metrics[label] = {"workers_1": sa, "workers_32": sb}

    return {"images": image_metrics, "stats": stats_metrics}


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run M5 multithreading validation matrix on QuakeRay.")
    parser.add_argument("--basedir", default="", help="Runtime build directory containing quakeray")
    parser.add_argument("--ad-dir", default="", help="Source Arcane Dimensions directory")
    parser.add_argument("--ad-saves-dir", default="", help="Source directory containing canonical AD .sav files")
    parser.add_argument("--workers-list", default="1,2,4,8,16,32", help="Comma-separated worker counts to test")
    parser.add_argument("--transition-cycles", type=int, default=20, help="Number of map/save/menu transition cycles")
    parser.add_argument("--visual-equiv", action="store_true", help="Run workers=1 vs workers=32 visual equivalence")
    parser.add_argument("--skip-worker-matrix", action="store_true", help="Skip per-worker startup/delay checks")
    parser.add_argument("--no-sound", action="store_true", help="Pass -nosound to quakeray")
    parser.add_argument("--tag", default="m5", help="Output directory tag")
    args = parser.parse_args(argv)
    if args.transition_cycles < 0:
        parser.error("--transition-cycles must be >= 0")
    return args


def _run_worker_matrix(exe: Path, basedir: Path, out_dir: Path, args: argparse.Namespace) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    workers = [int(x.strip()) for x in args.workers_list.split(",") if x.strip()]
    for w in workers:
        opts = ScriptRunOptions(
            game="id1",
            cfg_text=_build_worker_matrix_cfg("QR_MT_DONE"),
            tag=f"workers-{w}",
            timeout_s=90.0,
            workers=w,
            no_sound=args.no_sound,
        )
        _exec_quakeray_script(exe, basedir, out_dir, opts)
        results.append({"workers": w, "status": "PASS"})
        print(f"[M5] worker_matrix -workers {w}: PASS")
    return results


def _run_transition_storms(
    exe: Path, basedir: Path, out_dir: Path, args: argparse.Namespace, has_ad: bool
) -> list[dict[str, Any]]:
    results: list[dict[str, Any]] = []
    _exec_quakeray_script(
        exe,
        basedir,
        out_dir,
        ScriptRunOptions(
            game="id1",
            cfg_text=_build_transition_cfg(args.transition_cycles, False, "QR_MT_DONE"),
            tag="transitions-id1-32w",
            timeout_s=180.0,
            workers=32,
            no_sound=args.no_sound,
        ),
    )
    results.append({"game": "id1", "cycles": args.transition_cycles, "workers": 32, "status": "PASS"})
    print(f"[M5] transition_storm id1 ({args.transition_cycles} cycles, 32w): PASS")

    if has_ad:
        _exec_quakeray_script(
            exe,
            basedir,
            out_dir,
            ScriptRunOptions(
                game="ad",
                cfg_text=_build_transition_cfg(args.transition_cycles, True, "QR_MT_DONE"),
                tag="transitions-ad-32w",
                timeout_s=240.0,
                workers=32,
                no_sound=args.no_sound,
            ),
        )
        results.append({"game": "ad", "cycles": args.transition_cycles, "workers": 32, "status": "PASS"})
        print(f"[M5] transition_storm ad ({args.transition_cycles} cycles, 32w): PASS")

    delay_cycles = min(4, args.transition_cycles)
    delay_cfg = "rt_end_task_delay_ms 15\n" + _build_transition_cfg(delay_cycles, False, "QR_MT_DONE") + "rt_end_task_delay_ms 0\n"
    _exec_quakeray_script(
        exe,
        basedir,
        out_dir,
        ScriptRunOptions(
            game="id1",
            cfg_text=delay_cfg,
            tag="transitions-id1-2w-delay",
            timeout_s=120.0,
            workers=2,
            no_sound=args.no_sound,
        ),
    )
    results.append({"game": "id1", "cycles": delay_cycles, "workers": 2, "delay_ms": 15, "status": "PASS"})
    print("[M5] transition_storm id1 (4 cycles, 2w + delay): PASS")
    return results


def _run_visual_equiv_suite(
    exe: Path, basedir: Path, out_dir: Path, args: argparse.Namespace, has_ad: bool
) -> dict[str, Any]:
    game = "ad" if has_ad else "id1"
    map_cmd = "load qr_fuma_start" if has_ad else "map e1m1"
    cfg = _build_visual_equiv_cfg(map_cmd, "QR_MT_DONE")
    res_1 = _exec_quakeray_script(
        exe, basedir, out_dir,
        ScriptRunOptions(game=game, cfg_text=cfg, tag="equiv-1w", timeout_s=150.0, workers=1, no_sound=args.no_sound),
    )
    res_32 = _exec_quakeray_script(
        exe, basedir, out_dir,
        ScriptRunOptions(game=game, cfg_text=cfg, tag="equiv-32w", timeout_s=150.0, workers=32, no_sound=args.no_sound),
    )
    metrics = _check_visual_equivalence(res_1, res_32)
    print("[M5] visual_equivalence (1w vs 32w, textured + gray, static + motion): PASS")
    return metrics


def run_multithreading_stress(args: argparse.Namespace) -> Path:
    basedir = Path(args.basedir).resolve() if args.basedir else default_basedir().resolve()
    exe = basedir / "quakeray"
    if not exe.is_file():
        raise FileNotFoundError(f"Missing Linux runtime binary: {exe}")
    if args.ad_dir or args.ad_saves_dir:
        stage_ad_assets(basedir, ad_dir=args.ad_dir or None, saves_dir=args.ad_saves_dir or None)

    has_ad = (basedir / "ad" / "qr_fuma_start.sav").is_file() and (basedir / "ad" / "pak0.pak").is_file()
    out_dir = basedir / f"mt-stress-{args.tag}-{datetime.now().strftime('%Y%m%d-%H%M%S')}"
    out_dir.mkdir(parents=True, exist_ok=True)
    summary: dict[str, Any] = {"worker_matrix": [], "transitions": [], "visual_equivalence": {}}

    with MachineGuard():
        if not args.skip_worker_matrix:
            summary["worker_matrix"] = _run_worker_matrix(exe, basedir, out_dir, args)
        if args.transition_cycles > 0:
            summary["transitions"] = _run_transition_storms(exe, basedir, out_dir, args, has_ad)
        if args.visual_equiv:
            summary["visual_equivalence"] = _run_visual_equiv_suite(exe, basedir, out_dir, args, has_ad)

    summary_path = out_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"[M5] ALL CHECKS PASSED -> {summary_path}")
    return summary_path


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    run_multithreading_stress(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
