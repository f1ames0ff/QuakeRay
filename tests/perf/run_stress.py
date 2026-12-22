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

"""Linux stress and audit capture runner for QuakeRay (ports tests/perf/run_stress.ps1)."""

from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
from typing import Any
import uuid

PERF_DIR = Path(__file__).resolve().parent
if str(PERF_DIR) not in sys.path:
    sys.path.insert(0, str(PERF_DIR))

from machine_guard import (  # noqa: E402
    ConsoleWaiter,
    MachineGuard,
    REPO_ROOT,
    X11Controller,
    build_asset_inventory,
    default_basedir,
    display_env,
    get_active_displays,
    get_gpu_busy_processes,
    get_heavy_processes,
    get_process_ancestor_ids,
    get_stress_deadline,
    get_stress_exit_timeout,
    kill_process_gracefully,
    sha256_file,
    stage_ad_assets,
    test_stop_requested,
    test_stress_budget,
    wait_for_idle,
)

KNOWN_SAVES = ("qr_fuma_start", "qr_ad_start", "qr_gpu_heavy", "qr_swampy_start", "qr_ad_swamp", "qr_ad_dpsdrop_1")
EXPECTED_MAPS = {
    "qr_fuma_start": "ad_tfuma",
    "qr_ad_start": "start",
    "qr_gpu_heavy": "ad_swampy",
    "qr_swampy_start": "ad_swampy",
    "qr_ad_swamp": "ad_swampy",
    "qr_ad_dpsdrop_1": "ad_tears",
}
PRESET_FSR = {"quality": 2, "balanced": 3, "performance": 4, "ultra": 5}
MEDIUM_PROFILE_SETTINGS = (
    "rt_gi_level=1",
    "rt_sky_godrays=1",
    "rt_sky_godrays_quality=1",
    "rt_sky_clouds=1",
    "rt_physical_sky=1",
    "rt_physical_sun=1",
    "rt_sky_nee=1",
    "rt_denoiser=1",
    "r_particles=1",
    "r_smoke=1",
    "rt_renderscale=0",
    "rt_upscale_dlss=0",
    "rt_dtal_lod=0",
)


def validate_settings_line(
    settings_line: str,
    fsr: int,
    rt_profile: str,
    expected_vsync: int,
    expected_max_frame_latency: int,
    expected_restir: int,
    allow_profile_overrides: bool = False,
) -> None:
    if not settings_line:
        raise ValueError("Missing settings line in benchmark capture.")
    expected_clouds = 1 if rt_profile == "medium" else 0
    if (
        "vid=3840x2160@" not in settings_line
        or not re.search(rf"(?:^| )rt_upscale_fsr31={fsr}(?: |$)", settings_line)
        or not re.search(rf"(?:^| )rt_sky_clouds_quality={expected_clouds}(?: |$)", settings_line)
    ):
        raise ValueError(
            "Effective resolution/FSR/cloud quality does not match the requested target: "
            f"{settings_line}"
        )

    expected_tokens = [
        f"vsync={expected_vsync}",
        f"vid_maxframelatency={expected_max_frame_latency}",
        "fov=90",
        "rt_enable_pvs=0",
        "sv_novis=1",
        f"rt_restir={expected_restir}",
        "rt_nee_samples=2",
        "rt_restir_candidates=8",
        "rt_reflrefr_depth=8",
        "rt_dtal_groups=0",
        "rt_dtal_spacing=128",
        "r_fteparticles=0",
    ]
    if rt_profile == "medium" and not allow_profile_overrides:
        expected_tokens.extend(MEDIUM_PROFILE_SETTINGS)

    for token in expected_tokens:
        if not re.search(rf"(?:^| ){re.escape(token)}(?: |$)", settings_line):
            raise ValueError(f"Effective settings do not contain the standard '{token}'.")


def validate_profiler_windows(dump_path: Path) -> dict[str, Any]:
    lines = [line for line in dump_path.read_text(encoding="utf-8", errors="replace").splitlines() if line and not line.startswith("#")]
    rows = list(csv.DictReader(lines))
    published = [row for row in rows if re.fullmatch(r"[1-9][0-9]*", (row.get("cpu.window_id") or "").strip())]
    ids = sorted({int(row["cpu.window_id"]) for row in published})
    if len(ids) < 2:
        raise ValueError("Profiler windows did not advance during capture; rebuild or investigate publication.")
    for row in published:
        window_frames = int(row["cpu.window_frames"])
        renderer_samples = int(row["cpu.renderer_samples"])
        avg_ms = float(row["cpu.qrDrawFrame_avg_ms"])
        if window_frames <= 0 or window_frames != renderer_samples or avg_ms <= 0.0:
            raise ValueError("Profiler window has an incomplete result set or an invalid denominator.")
    return {
        "PublishedWindows": len(ids),
        "FirstWindowFrames": int(published[0]["cpu.window_frames"]),
        "FirstRendererSamples": int(published[0]["cpu.renderer_samples"]),
        "Complete": True,
    }


def _git_output(args: list[str], default: str = "") -> str:
    try:
        proc = subprocess.run(["git", "-C", str(REPO_ROOT), *args], capture_output=True, text=True, check=False)
        if proc.returncode == 0:
            return proc.stdout.strip()
    except OSError:
        pass
    return default


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run QuakeRay Linux stress/audit capture.")
    parser.add_argument("--save", default="qr_fuma_start", help="Save scenario name (default: qr_fuma_start)")
    parser.add_argument("--game", choices=("id1", "mg1", "mg3", "ad"), default="ad")
    parser.add_argument("--map", dest="map_name", default="", help="Run a single map instead of a save scenario")
    parser.add_argument("--preset", choices=("balanced", "quality", "performance", "ultra"), default="balanced")
    parser.add_argument("--rt-profile", choices=("audit", "medium"), default="audit")
    parser.add_argument("--seconds", type=int, default=10)
    parser.add_argument("--warmup", type=int, default=5)
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--max-run-seconds", type=int, default=300)
    parser.add_argument("--basedir", default="", help="Runtime build directory containing quakeray")
    parser.add_argument("--ad-dir", default="", help="Source Arcane Dimensions directory containing pak0..2.pak")
    parser.add_argument("--ad-saves-dir", default="", help="Source directory containing canonical AD .sav files")
    parser.add_argument("--fullscreen", type=int, choices=(0, 1, 2), default=2)
    parser.add_argument("--tag", default="baseline")
    parser.add_argument("--override", action="append", default=[], help="Extra console override line (repeatable)")
    parser.add_argument("--expected-vsync", type=int, choices=(1, 2, 3), default=1)
    parser.add_argument("--expected-max-frame-latency", type=int, choices=(1,), default=1)
    parser.add_argument("--expected-restir", type=int, choices=(0, 1), default=1)
    parser.add_argument("--stats-level", type=int, choices=(0, 1, 2, 3), default=0)
    parser.add_argument("--workers", type=int, default=0, help="Worker thread count override (0 = engine default)")
    parser.add_argument("--no-sound", action="store_true")
    parser.add_argument("--enable-stats-after-warmup", action="store_true")
    parser.add_argument("--scheduled", action="store_true")
    parser.add_argument("--move-during-capture", action="store_true")
    parser.add_argument("--allow-profile-overrides", action="store_true")
    parser.add_argument("--screenshot", action="store_true")
    args = parser.parse_args(argv)

    if not (2 <= args.seconds <= 25):
        parser.error("--seconds must be in 2..25")
    if not (2 <= args.warmup <= 30):
        parser.error("--warmup must be in 2..30")
    if not (1 <= args.repeats <= 2):
        parser.error("--repeats must be in 1..2")
    if not (30 <= args.max_run_seconds <= 300):
        parser.error("--max-run-seconds must be in 30..300")
    if args.workers < 0:
        parser.error("--workers must be >= 0")
    if args.enable_stats_after_warmup and args.stats_level != 3:
        parser.error("--enable-stats-after-warmup requires --stats-level 3")
    if args.scheduled and args.move_during_capture:
        parser.error("--scheduled captures cannot inject movement input")
    if args.scheduled and args.screenshot:
        parser.error("--scheduled captures do not take interactive screenshots")
    if args.map_name:
        if not re.fullmatch(r"^[A-Za-z0-9_./-]+$", args.map_name):
            parser.error(f"Invalid --map name: {args.map_name!r}")
    elif args.save not in KNOWN_SAVES:
        parser.error(f"Unknown save scenario '{args.save}'; pass --map instead.")
    return args


def _build_fixture_text(
    *,
    rt_profile: str,
    fsr: int,
    overrides: list[str],
    fullscreen: int,
    initial_stats_level: int,
    stats_level: int,
    enable_stats_after_warmup: bool,
    scheduled: bool,
    scheduled_warmup_frames: int,
    scheduled_capture_frames: int,
    map_command: str,
    save: str,
    run_id: str,
) -> str:
    profile_cfg = PERF_DIR / ("qr_medium.cfg" if rt_profile == "medium" else "qr_audit_max.cfg")
    profile_text = profile_cfg.read_text(encoding="utf-8", errors="replace").rstrip("\r\n")
    start_dump = "rt_stats_dump_start;" if stats_level > 0 else ""
    end_dump = "rt_stats_dump_end;" if stats_level > 0 else ""
    start_stats = f"rt_stats {stats_level};" if enable_stats_after_warmup else ""

    if scheduled:
        startup_waits = "wait;" * 30
        warmup_waits = "wait;" * scheduled_warmup_frames
        capture_waits = "wait;" * scheduled_capture_frames
        flush_waits = "wait;" * 3
        tail = "\n".join(
            [
                startup_waits,
                map_command,
                "wait;wait;",
                "cmd pext",
                "wait;" * 30,
                f"echo QR_LOADED0_{run_id}",
                "mapname",
                "menu_close",
                f"echo QR_MAP_{run_id}",
                warmup_waits,
                f"{start_stats} rt_bench start; {start_dump} echo QR_START_{run_id}".strip(),
                capture_waits,
                f"rt_bench stop; {end_dump} echo QR_STOP_{run_id}".strip(),
                flush_waits,
                f"echo QR_QUIT_{run_id}",
                "menu_main; toggleconsole; quit",
            ]
        )
    else:
        f9_command = (
            f"menu_close; echo QR_RELOAD_{run_id}"
            if map_command.startswith("map ")
            else f"load {save}; wait; menu_close; echo QR_RELOAD_{run_id}"
        )
        tail = "\n".join(
            [
                f'bind F4 "{start_stats} rt_bench start; {start_dump} echo QR_START_{run_id}"',
                f'bind F5 "rt_bench stop; {end_dump} echo QR_STOP_{run_id}"',
                'bind F6 "screenshot"',
                f'bind F7 "menu_close; mapname; vid_describecurrentmode; echo QR_EFFECTIVE_{run_id}"',
                f'bind F8 "restart; echo QR_RESTART_{run_id}"',
                f'bind F9 "{f9_command}"',
                'bind F11 "menu_main; toggleconsole; quit"',
                map_command,
                f"echo QR_LOADED0_{run_id}",
                "mapname",
                f"echo QR_MAP_{run_id}",
            ]
        )

    parts = [
        profile_text,
        f"rt_upscale_fsr31 {fsr}",
        *overrides,
        "vid_unlock",
        f"vid_fullscreen {fullscreen}",
        "vid_width 3840",
        "vid_height 2160",
        "vid_restart",
        f"rt_stats {initial_stats_level}",
        tail,
    ]
    return "\n".join(line for line in parts if line != "") + "\n"


def _write_manifest(path: Path, manifest: dict[str, Any]) -> None:
    path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def _check_foreign_activity(own_pid: int, ancestors: set[int], check_gpu: bool = True) -> None:
    excluded = ancestors | {own_pid}
    foreign = get_heavy_processes(excluded_pids=excluded)
    if foreign:
        owners = ", ".join(f"{p['pid']}:{p['comm']}" for p in foreign)
        raise RuntimeError(f"MACHINE_BUSY: foreign heavy activity contaminated this capture: {owners}")
    if check_gpu:
        gpu_busy = get_gpu_busy_processes(excluded_pids=excluded, sample_ms=250)
        if gpu_busy:
            owners = ", ".join(f"{g['pid']}:{g['comm']}={g['gpu_pct']}%" for g in gpu_busy)
            raise RuntimeError(f"MACHINE_BUSY: foreign GPU activity contaminated this capture: {owners}")


@dataclass
class _StressContext:
    exe: Path
    basedir: Path
    game_dir: Path
    console_path: Path
    config_path: Path
    output: Path
    manifest_path: Path
    manifest: dict[str, Any]
    ancestors: set[int]
    save: str
    expected_map: str
    map_mode: bool
    scheduled_warmup_frames: int
    scheduled_capture_frames: int
    minimum_capture_seconds: int
    shutdown_reserve: int


@dataclass
class _RepeatState:
    run_id: str
    label: str
    repeat: int
    run_deadline: float
    stdout_path: Path
    stderr_path: Path
    old_dumps: set[Path]
    old_screenshots: set[Path]
    old_bench_lines: int
    proc: subprocess.Popen[bytes] | None = None
    waiter: ConsoleWaiter | None = None
    win_id: str | None = None
    move_key_held: bool = False
    focus_losses: int = 0


def _populate_stress_manifest(
    ctx: _StressContext, args: argparse.Namespace, saves: list[str], engine_pkz: Path
) -> None:
    working_changes = [line for line in _git_output(["status", "--short"]).splitlines() if line.strip()]
    manifest: dict[str, Any] = {
        "Timestamp": datetime.now().astimezone().isoformat(),
        "Revision": _git_output(["rev-parse", "HEAD"], default="unknown"),
        "WorkingChanges": working_changes,
        "Executable": str(ctx.exe),
        "ExecutableSha256": sha256_file(ctx.exe),
        "EngineAssetsSha256": sha256_file(engine_pkz),
        "Game": args.game,
        "Maps": [args.map_name] if args.map_name else [],
        "Saves": saves,
        "Presets": [args.preset],
        "RtProfile": args.rt_profile,
        "Seconds": args.seconds,
        "Warmup": args.warmup,
        "Fullscreen": args.fullscreen,
        "Repeats": args.repeats,
        "MaxRunSeconds": args.max_run_seconds,
        "StatsLevel": args.stats_level,
        "Workers": args.workers,
        "NoSound": bool(args.no_sound),
        "EnableStatsAfterWarmup": bool(args.enable_stats_after_warmup),
        "Scheduled": bool(args.scheduled),
        "ScheduledWarmupFrames": ctx.scheduled_warmup_frames,
        "ScheduledCaptureFrames": ctx.scheduled_capture_frames,
        "MoveDuringCapture": bool(args.move_during_capture),
        "AllowProfileOverrides": bool(args.allow_profile_overrides),
        "ExpectedVsync": args.expected_vsync,
        "ExpectedMaxFrameLatency": args.expected_max_frame_latency,
        "ExpectedRestir": args.expected_restir,
        "Overrides": list(args.override),
        "LoaderLayers": os.environ.get("VK_INSTANCE_LAYERS"),
        "LoaderLayersDisabled": os.environ.get("VK_LOADER_LAYERS_DISABLE"),
        "ActiveDisplays": get_active_displays(),
        "Assets": [],
    }
    asset_names = ["pak0.pak", "pak1.pak", "pak2.pak", "qray.materials.yaml", "qray.lights.yaml"]
    if not ctx.map_mode:
        asset_names.append(f"{ctx.save}.sav")
    for asset in asset_names:
        asset_path = ctx.game_dir / asset
        if asset_path.is_file():
            manifest["Assets"].append({"File": asset, "Sha256": sha256_file(asset_path)})
    _write_manifest(ctx.manifest_path, manifest)

    inventory_path = ctx.output / "assets.json"
    inventory_path.write_text(json.dumps(build_asset_inventory(ctx.basedir)), encoding="utf-8")
    manifest["AssetInventorySha256"] = sha256_file(inventory_path)
    manifest["AssetInventoryPolicy"] = 1
    _write_manifest(ctx.manifest_path, manifest)
    ctx.manifest = manifest


def _resolve_stress_paths(args: argparse.Namespace) -> tuple[Path, Path, Path, Path]:
    basedir = Path(args.basedir).resolve() if args.basedir else default_basedir().resolve()
    exe = basedir / "quakeray"
    if not exe.is_file():
        raise FileNotFoundError(f"Missing Linux runtime binary: {exe}")
    if args.game == "ad" or args.ad_dir or args.ad_saves_dir:
        stage_ad_assets(basedir, ad_dir=args.ad_dir or None, saves_dir=args.ad_saves_dir or None)

    game_dir = basedir / args.game
    game_dir.mkdir(parents=True, exist_ok=True)
    engine_pkz = basedir / "id1/qray.pkz"
    if not engine_pkz.is_file():
        raise FileNotFoundError(f"Missing engine asset archive: {engine_pkz}")
    return basedir, exe, game_dir, engine_pkz


def _resolve_stress_map(args: argparse.Namespace, game_dir: Path) -> tuple[list[str], str, bool, str]:
    saves = [args.map_name] if args.map_name else [args.save]
    save = saves[0]
    map_mode = bool(args.map_name) or save == "qr_swampy_start"
    expected_map = Path(args.map_name).name.removesuffix(".bsp") if args.map_name else EXPECTED_MAPS[save]
    if not map_mode and not (game_dir / f"{save}.sav").is_file():
        raise FileNotFoundError(f"Missing save: {game_dir / f'{save}.sav'}")
    return saves, save, map_mode, expected_map


def _init_stress_context(args: argparse.Namespace) -> _StressContext:
    shutdown_reserve = 15
    minimum_capture_seconds = args.warmup + args.seconds + shutdown_reserve
    if minimum_capture_seconds > args.max_run_seconds:
        raise ValueError("Warmup, capture and shutdown reserve cannot fit within --max-run-seconds.")

    basedir, exe, game_dir, engine_pkz = _resolve_stress_paths(args)
    saves, save, map_mode, expected_map = _resolve_stress_map(args, game_dir)
    scheduled_warmup_frames = int(math.ceil(args.warmup * 60.0)) if args.scheduled else 0
    scheduled_capture_frames = int(math.ceil(args.seconds * 60.0)) if args.scheduled else 0
    safe_tag = re.sub(r"[^a-zA-Z0-9_-]", "_", args.tag)
    output = basedir / f"audit-{safe_tag}-{datetime.now().strftime('%Y%m%d-%H%M%S')}-{uuid.uuid4().hex[:6]}"
    output.mkdir(parents=True, exist_ok=True)
    ctx = _StressContext(
        exe=exe, basedir=basedir, game_dir=game_dir, console_path=basedir / "qconsole.log",
        config_path=game_dir / "config.cfg", output=output, manifest_path=output / "manifest.json",
        manifest={}, ancestors=get_process_ancestor_ids(), save=save, expected_map=expected_map,
        map_mode=map_mode, scheduled_warmup_frames=scheduled_warmup_frames,
        scheduled_capture_frames=scheduled_capture_frames,
        minimum_capture_seconds=minimum_capture_seconds, shutdown_reserve=shutdown_reserve,
    )
    _populate_stress_manifest(ctx, args, saves, engine_pkz)
    return ctx


def _build_stress_cmd(ctx: _StressContext, args: argparse.Namespace, run_id: str) -> list[str]:
    cmd = [
        str(ctx.exe), "-basedir", ".", "-game", args.game,
        "-nosteam",
        "-window", "-width", "1280", "-height", "720",
        "-condebug", "+exec", f"qs_{run_id}.cfg",
    ]
    if getattr(args, "workers", 0) > 0:
        cmd.extend(["-workers", str(args.workers)])
    if args.no_sound:
        cmd.append("-nosound")
    return cmd


def _drive_scheduled_run(
    ctx: _StressContext, args: argparse.Namespace, x11: X11Controller, state: _RepeatState
) -> None:
    assert state.proc is not None and state.waiter is not None
    state.win_id = x11.find_window_for_pid(state.proc.pid)
    if state.win_id:
        x11.force_focus(state.win_id, state.proc.pid, retries=5, sleep_s=0.2)
    state.waiter.wait_for_marker(state.proc, f"QR_START_{state.run_id}", state.run_deadline, state.stderr_path)
    _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=True)

    cap_deadline = get_stress_deadline(state.run_deadline - ctx.shutdown_reserve, args.max_run_seconds)
    next_owner_check = time.monotonic()
    while True:
        if test_stop_requested():
            raise RuntimeError("CANCELLED: owned runtime stopped; capture remains unaccepted.")
        if state.waiter.count_marker(f"QR_STOP_{state.run_id}") >= 1:
            break
        if state.proc.poll() is not None:
            raise RuntimeError(f"Runtime exited with code {state.proc.returncode} before QR_STOP_{state.run_id}")
        if time.monotonic() >= cap_deadline:
            raise RuntimeError(f"Timed out waiting for QR_STOP_{state.run_id}")
        if time.monotonic() >= next_owner_check:
            _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=True)
            next_owner_check = time.monotonic() + 1.0
        time.sleep(0.1)

    _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=True)
    state.proc.wait(timeout=max(1.0, get_stress_exit_timeout(state.run_deadline) / 1000.0))
    if state.proc.returncode != 0:
        raise RuntimeError(f"Runtime exit code {state.proc.returncode}")


def _prepare_interactive_state(
    ctx: _StressContext, x11: X11Controller, state: _RepeatState
) -> bool:
    assert state.proc is not None and state.waiter is not None and state.win_id is not None
    if not test_stress_budget(state.run_deadline, ctx.minimum_capture_seconds):
        print("Loading consumed the capture budget; this attempt is deferred.")
        if x11.force_focus(state.win_id, state.proc.pid, retries=5, sleep_s=0.2):
            x11.send_key(state.win_id, state.proc.pid, "F11")
        state.proc.wait(timeout=max(1.0, get_stress_exit_timeout(state.run_deadline) / 1000.0))
        return False

    x11.force_focus(state.win_id, state.proc.pid, retries=8, sleep_s=0.25)
    state.waiter.wait_for_marker(state.proc, "RHI: acceleration structures:", state.run_deadline, state.stderr_path)
    time.sleep(0.3)
    if not ctx.map_mode:
        x11.send_key(state.win_id, state.proc.pid, "F8")
        state.waiter.wait_for_marker(state.proc, f"QR_RESTART_{state.run_id}", state.run_deadline, state.stderr_path)
        time.sleep(0.8)
        x11.send_key(state.win_id, state.proc.pid, "F9")
        state.waiter.wait_for_marker(state.proc, f"QR_RELOAD_{state.run_id}", state.run_deadline, state.stderr_path)
        time.sleep(0.8)
        if not test_stress_budget(state.run_deadline, ctx.minimum_capture_seconds):
            print("The restart sequence consumed the capture budget; this attempt is deferred.")
            x11.send_key(state.win_id, state.proc.pid, "F11")
            state.proc.wait(timeout=max(1.0, get_stress_exit_timeout(state.run_deadline) / 1000.0))
            return False
    else:
        x11.send_key(state.win_id, state.proc.pid, "F9")
        state.waiter.wait_for_marker(state.proc, f"QR_RELOAD_{state.run_id}", state.run_deadline, state.stderr_path)
        time.sleep(0.3)
    return True


def _monitor_interactive_window(
    ctx: _StressContext, args: argparse.Namespace, x11: X11Controller, state: _RepeatState
) -> int:
    assert state.proc is not None and state.win_id is not None
    cap_deadline = get_stress_deadline(state.run_deadline - ctx.shutdown_reserve, args.seconds)
    next_owner_check = time.monotonic()
    focus_losses = 0
    focus_lost_since: float | None = None
    while time.monotonic() < cap_deadline:
        if test_stop_requested():
            break
        if not x11.owns_focus(state.proc.pid):
            if focus_lost_since is None:
                focus_lost_since = time.monotonic()
                focus_losses += 1
            x11.force_focus(state.win_id, state.proc.pid, retries=2, sleep_s=0.1)
            if (time.monotonic() - focus_lost_since) > 3.0:
                raise RuntimeError("Focus was lost during capture.")
        else:
            focus_lost_since = None

        if time.monotonic() >= next_owner_check:
            _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=False)
            next_owner_check = time.monotonic() + 1.0
        time.sleep(0.1)
    return focus_losses


def _drive_interactive_run(
    ctx: _StressContext, args: argparse.Namespace, x11: X11Controller, state: _RepeatState
) -> tuple[bool, int]:
    assert state.proc is not None and state.waiter is not None
    state.win_id = x11.wait_for_window(state.proc, timeout_s=max(5.0, min(30.0, state.run_deadline - time.monotonic())))
    if not _prepare_interactive_state(ctx, x11, state):
        return False, 0

    assert state.win_id is not None
    time.sleep(args.warmup)
    x11.send_key(state.win_id, state.proc.pid, "F7")
    state.waiter.wait_for_marker(state.proc, f"QR_EFFECTIVE_{state.run_id}", state.run_deadline, state.stderr_path)
    if not x11.force_focus(state.win_id, state.proc.pid, retries=10, sleep_s=0.3):
        raise RuntimeError("Runtime lacks foreground focus; refusing a contaminated measurement.")

    _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=True)
    x11.send_key(state.win_id, state.proc.pid, "F4")
    state.waiter.wait_for_marker(state.proc, f"QR_START_{state.run_id}", state.run_deadline, state.stderr_path)
    if args.move_during_capture:
        x11.set_key_state(state.win_id, state.proc.pid, "d", True, require_focus=True)
        state.move_key_held = True

    if not test_stress_budget(state.run_deadline, args.seconds + ctx.shutdown_reserve):
        print("Start marker consumed the capture budget; this attempt is deferred.")
        if state.move_key_held:
            x11.set_key_state(state.win_id, state.proc.pid, "d", False, require_focus=False)
            state.move_key_held = False
        x11.send_key(state.win_id, state.proc.pid, "F5")
        x11.send_key(state.win_id, state.proc.pid, "F11")
        state.proc.wait(timeout=max(1.0, get_stress_exit_timeout(state.run_deadline) / 1000.0))
        return False, 0

    focus_losses = _monitor_interactive_window(ctx, args, x11, state)
    _check_foreign_activity(state.proc.pid, ctx.ancestors, check_gpu=True)
    if focus_losses != 0:
        raise RuntimeError(f"Capture lost runtime focus {focus_losses} time(s); refusing a contaminated measurement.")
    if state.move_key_held:
        x11.set_key_state(state.win_id, state.proc.pid, "d", False, require_focus=False)
        state.move_key_held = False

    x11.send_key(state.win_id, state.proc.pid, "F5")
    if not test_stop_requested():
        state.waiter.wait_for_marker(state.proc, f"QR_STOP_{state.run_id}", state.run_deadline, state.stderr_path)
    if args.screenshot and test_stress_budget(state.run_deadline, 10):
        x11.send_key(state.win_id, state.proc.pid, "F6")
        time.sleep(2.0)
    x11.send_key(state.win_id, state.proc.pid, "F11")
    state.proc.wait(timeout=max(1.0, get_stress_exit_timeout(state.run_deadline) / 1000.0))
    if state.proc.returncode != 0:
        raise RuntimeError(f"Runtime exit code {state.proc.returncode}")
    return True, focus_losses


def _collect_stats_dump(
    ctx: _StressContext, args: argparse.Namespace, state: _RepeatState
) -> dict[str, Any] | None:
    if args.stats_level <= 0:
        return None
    new_dumps = sorted((p for p in ctx.game_dir.glob("stats-*.dump") if p not in state.old_dumps), key=lambda p: p.stat().st_mtime)
    if not new_dumps:
        raise RuntimeError("No stats dump was generated")
    dump_src = new_dumps[-1]
    shutil.copy2(dump_src, ctx.output / f"{state.label}.dump")
    return validate_profiler_windows(dump_src) if args.stats_level == 3 else None


def _collect_bench_frames(
    ctx: _StressContext, args: argparse.Namespace, state: _RepeatState
) -> Path:
    bench_path = ctx.game_dir / "benchmark.log"
    if not bench_path.is_file():
        raise RuntimeError(f"Missing benchmark log: {bench_path}")
    all_bench_lines = bench_path.read_text(encoding="utf-8", errors="replace").splitlines()
    new_block = all_bench_lines[state.old_bench_lines:]
    (ctx.output / f"{state.label}.bench.log").write_text("\n".join(new_block) + "\n", encoding="utf-8")

    settings_lines = [line for line in new_block if line.startswith("settings ")]
    validate_settings_line(
        settings_line=settings_lines[-1] if settings_lines else "",
        fsr=PRESET_FSR[args.preset],
        rt_profile=args.rt_profile,
        expected_vsync=args.expected_vsync,
        expected_max_frame_latency=args.expected_max_frame_latency,
        expected_restir=args.expected_restir,
        allow_profile_overrides=args.allow_profile_overrides,
    )
    console_text = ctx.console_path.read_text(encoding="utf-8", errors="replace") if ctx.console_path.is_file() else ""
    if ctx.map_mode:
        expected_marker = f'"mapname" is "{ctx.expected_map}"'
        if expected_marker not in console_text:
            raise RuntimeError(f"Unexpected map in benchmark capture (expected {expected_marker})")
    elif f"demo=maps/{ctx.expected_map}.bsp" not in "\n".join(new_block):
        raise RuntimeError(f"Unexpected map in benchmark capture (expected maps/{ctx.expected_map}.bsp)")

    sample_records = [line for line in new_block if line.startswith("frame_samples file=")]
    if not sample_records:
        raise RuntimeError("Per-frame benchmark samples are missing.")
    match = re.fullmatch(r"frame_samples file=(\S+) samples=(\d+) dropped=0", sample_records[-1].strip())
    if not match:
        raise RuntimeError(f"Per-frame benchmark samples are missing or truncated: {sample_records[-1]!r}")
    frame_path = ctx.output / f"{state.label}.frames.csv"
    shutil.copy2(ctx.game_dir / match.group(1), frame_path)
    return frame_path


def _copy_repeat_artifacts_and_record(
    ctx: _StressContext, args: argparse.Namespace, state: _RepeatState, window_checks: dict[str, Any] | None
) -> None:
    if args.screenshot:
        for image in sorted(ctx.game_dir.glob("screenshot*.png")):
            if image not in state.old_screenshots:
                shutil.copy2(image, ctx.output / f"{state.label}-{image.name}")
    if ctx.console_path.is_file():
        shutil.copy2(ctx.console_path, ctx.output / f"{state.label}.console.log")

    entry: dict[str, Any] = {
        "FocusVerified": (not args.scheduled and state.focus_losses == 0),
        "FocusLosses": state.focus_losses,
        "ScheduledCommands": bool(args.scheduled),
        "ScheduledWarmupFrames": ctx.scheduled_warmup_frames,
        "ScheduledCaptureFrames": ctx.scheduled_capture_frames,
        "Completed": True,
        "StatsLevel": args.stats_level,
    }
    if window_checks is not None:
        entry["ProfilerWindows"] = window_checks
    ctx.manifest.setdefault("CaptureChecks", {})[state.label] = entry
    _write_manifest(ctx.manifest_path, ctx.manifest)


def _collect_repeat_outputs(
    ctx: _StressContext, args: argparse.Namespace, state: _RepeatState
) -> dict[str, str]:
    window_checks = _collect_stats_dump(ctx, args, state)
    frame_path = _collect_bench_frames(ctx, args, state)
    _copy_repeat_artifacts_and_record(ctx, args, state, window_checks)

    print(f"Saved {state.label}; runtime closed before analysis.")
    return {
        "Save": ctx.save,
        "Preset": args.preset,
        "Repeat": str(state.repeat),
        "Output": str(ctx.output),
        "Frames": str(frame_path),
        "Summary": str(ctx.output / f"{state.label}.summary.json"),
    }


def _prepare_repeat_fixture(
    ctx: _StressContext, args: argparse.Namespace, label: str, run_id: str
) -> Path:
    fixture = ctx.game_dir / f"qs_{run_id}.cfg"
    fixture_text = _build_fixture_text(
        rt_profile=args.rt_profile, fsr=PRESET_FSR[args.preset], overrides=list(args.override),
        fullscreen=args.fullscreen, initial_stats_level=0 if args.enable_stats_after_warmup else args.stats_level,
        stats_level=args.stats_level, enable_stats_after_warmup=args.enable_stats_after_warmup,
        scheduled=args.scheduled, scheduled_warmup_frames=ctx.scheduled_warmup_frames,
        scheduled_capture_frames=ctx.scheduled_capture_frames,
        map_command=f"map {ctx.expected_map}" if ctx.map_mode else f"load {ctx.save}",
        save=ctx.save, run_id=run_id,
    )
    fixture.write_text(fixture_text, encoding="ascii")
    shutil.copy2(fixture, ctx.output / f"{label}.cfg")
    if ctx.console_path.is_file():
        ctx.console_path.unlink()
    return fixture


def _execute_and_collect_repeat(
    ctx: _StressContext, args: argparse.Namespace, x11: X11Controller, state: _RepeatState
) -> tuple[dict[str, str] | None, float | None, bool]:
    cmd = _build_stress_cmd(ctx, args, state.run_id)
    with state.stdout_path.open("wb") as out_f, state.stderr_path.open("wb") as err_f:
        state.proc = subprocess.Popen(cmd, cwd=str(ctx.basedir), env=display_env(), stdout=out_f, stderr=err_f)
    assert state.waiter is not None
    state.waiter.wait_for_marker(state.proc, f"QR_LOADED0_{state.run_id}", state.run_deadline, state.stderr_path)
    state.waiter.wait_for_marker(state.proc, f"QR_MAP_{state.run_id}", state.run_deadline, state.stderr_path)

    if args.scheduled:
        _drive_scheduled_run(ctx, args, x11, state)
    else:
        completed, state.focus_losses = _drive_interactive_run(ctx, args, x11, state)
        if not completed:
            return None, state.run_deadline, True
    if test_stop_requested():
        raise RuntimeError("CANCELLED: owned runtime stopped; capture remains unaccepted.")

    return _collect_repeat_outputs(ctx, args, state), state.run_deadline, False


def _cleanup_repeat(
    ctx: _StressContext, x11: X11Controller, state: _RepeatState, label: str, saved_config: bytes | None
) -> None:
    if state.move_key_held and state.win_id is not None and state.proc is not None:
        try:
            x11.set_key_state(state.win_id, state.proc.pid, "d", False, require_focus=False)
        except Exception:
            pass
    kill_process_gracefully(state.proc)
    if ctx.console_path.is_file():
        shutil.copy2(ctx.console_path, ctx.output / f"{label}.console.log")
    if saved_config is not None:
        ctx.config_path.write_bytes(saved_config)
    elif ctx.config_path.is_file():
        ctx.config_path.unlink()


def _run_single_repeat(
    ctx: _StressContext, args: argparse.Namespace, x11: X11Controller, repeat: int, run_deadline: float | None
) -> tuple[dict[str, str] | None, float | None, bool]:
    if not test_stress_budget(run_deadline, ctx.minimum_capture_seconds):
        print("Runtime budget reached; remaining repeats are deferred.")
        return None, run_deadline, True
    wait_for_idle(deadline=run_deadline, excluded_pids=ctx.ancestors)
    if not test_stress_budget(run_deadline, ctx.minimum_capture_seconds):
        print("Runtime budget reached; remaining repeats are deferred.")
        return None, run_deadline, True

    run_id = uuid.uuid4().hex[:8]
    raw_label = f"{args.game}-{args.map_name}-{args.preset}-{repeat}" if args.map_name else f"{ctx.save}-{args.preset}-{repeat}"
    label = re.sub(r"[^A-Za-z0-9_.-]", "_", raw_label)
    saved_config = ctx.config_path.read_bytes() if ctx.config_path.is_file() else None
    bench_path = ctx.game_dir / "benchmark.log"
    fixture = _prepare_repeat_fixture(ctx, args, label, run_id)

    if not test_stress_budget(run_deadline, ctx.minimum_capture_seconds):
        if fixture.is_file():
            fixture.unlink()
        print("Preparation consumed the capture budget; remaining repeats are deferred.")
        return None, run_deadline, True
    if run_deadline is None:
        run_deadline = time.monotonic() + args.max_run_seconds

    state = _RepeatState(
        run_id=run_id, label=label, repeat=repeat, run_deadline=run_deadline,
        stdout_path=ctx.output / f"{label}.stdout.log", stderr_path=ctx.output / f"{label}.stderr.log",
        old_dumps=set(ctx.game_dir.glob("stats-*.dump")),
        old_screenshots=set(ctx.game_dir.glob("screenshot*.png")),
        old_bench_lines=len(bench_path.read_text(encoding="utf-8", errors="replace").splitlines()) if bench_path.is_file() else 0,
        waiter=ConsoleWaiter(ctx.console_path),
    )
    try:
        return _execute_and_collect_repeat(ctx, args, x11, state)
    finally:
        _cleanup_repeat(ctx, x11, state, label, saved_config)
        if fixture.is_file():
            fixture.unlink()


def run_stress(args: argparse.Namespace) -> list[dict[str, str]]:
    ctx = _init_stress_context(args)
    results: list[dict[str, str]] = []
    run_deadline: float | None = None

    with MachineGuard(), X11Controller() as x11:
        for repeat in range(1, args.repeats + 1):
            item, run_deadline, stop_early = _run_single_repeat(ctx, args, x11, repeat, run_deadline)
            if item is not None:
                results.append(item)
            if stop_early:
                break

    analyzer = PERF_DIR / "analyze_stress.py"
    for capture in results:
        proc = subprocess.run([sys.executable, str(analyzer), capture["Frames"], "--json", capture["Summary"]], check=False)
        if proc.returncode != 0:
            raise RuntimeError(f"Capture validation failed for {capture['Frames']}; see the frame samples.")

    for capture in results:
        print(
            f"PASS save={capture['Save']} preset={capture['Preset']} "
            f"repeat={capture['Repeat']} output={capture['Output']} summary={capture['Summary']}"
        )
    return results


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    run_stress(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
