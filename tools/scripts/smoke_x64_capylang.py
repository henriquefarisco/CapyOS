#!/usr/bin/env python3
"""Verify Etapa 16 Ring-3 CapyLang Host VM v1 container sandbox, error/fuel
containment, and deterministic game benchmarks (Snake & Asteroids) on live
QEMU/KVM and VMware Workstation.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import tempfile
import time
from collections.abc import Callable
from pathlib import Path

from smoke_marker_policy import first_failure_marker
from smoke_x64_common import (
    create_runtime_ovmf_vars,
    provision_disk,
    resolve_ovmf_or_raise,
    resolve_qemu_binary,
)
from smoke_x64_session import make_qemu_cmd
from smoke_x64_smp import extract_boot_files, serial_text, sha256, vmrun_command
from smoke_x64_vmware import tool_path
from smoke_x64_vmware_installer import parse_vmrun_list, same_windows_path

REPO = Path(__file__).resolve().parents[2]
MEMORY_MIB = 1024
VCPUS = 4

PASS_CONTAINER = "[smoke] capylang-container ok"
PASS_BENCH = "[smoke] capylang-bench-games ok"

RE_CONTAINER = re.compile(
    r"\[capylang-container\] ok ui=1012 sandbox=V0016 fuel=V0007 container=(\d+) tier=(\d+)"
)
RE_GAMES = re.compile(
    r"\[capylang-bench\] snake_checksum=810709806 snake_draws=812 "
    r"asteroids_checksum=1756891456 asteroids_draws=1151 ok"
)
RE_CAPY_BENCH = re.compile(
    r"\[capy-bench\] name=capylang-games frames=(\d+) elapsed_us=(\d+) "
    r"avg_frame_us=(\d+) max_frame_us=(\d+) checksum=(\d+) container=(\d+) "
    r"tier=(\d+) rss_pages=(\d+)"
)


def check_text(text: str, mode: str) -> dict[str, object] | None:
    fault = first_failure_marker(text)
    if fault:
        raise RuntimeError(f"guest fault: {fault}")
    if "[capylang-container] fail" in text or "[capylang-bench] fail" in text:
        raise RuntimeError("guest reported CapyLang runtime failure")

    need_container = mode in ("container", "all")
    need_bench = mode in ("bench-games", "all")

    if need_container and PASS_CONTAINER not in text:
        return None
    if need_bench and PASS_BENCH not in text:
        return None

    report: dict[str, object] = {
        "schema": "capy-benchmark-report-v1",
        "mode": mode,
        "vcpus": VCPUS,
        "memory_mib": MEMORY_MIB,
    }
    if need_container:
        cm = RE_CONTAINER.search(text)
        if not cm:
            raise RuntimeError("missing [capylang-container] invariant marker")
        cid, tier = map(int, cm.groups())
        if tier != 2:
            raise RuntimeError(f"expected Tier 2 App Container, got tier={tier}")
        report["container"] = {
            "ui_glass_demo": 1012,
            "sandbox_escape_code": "V0016",
            "infinite_loop_code": "V0007",
            "container_id": cid,
            "tier": tier,
        }
    if need_bench:
        if not RE_GAMES.search(text):
            raise RuntimeError("missing deterministic Snake/Asteroids checksum marker")
        bm = RE_CAPY_BENCH.search(text)
        if not bm:
            raise RuntimeError("missing [capy-bench] telemetry line")
        frames, elapsed_us, avg_us, max_us, chk, cid, tier, rss = map(int, bm.groups())
        report["games"] = {
            "snake_checksum": 810709806,
            "snake_draws": 812,
            "asteroids_checksum": 1756891456,
            "asteroids_draws": 1151,
            "frames": frames,
            "elapsed_us": elapsed_us,
            "avg_frame_us": avg_us,
            "max_frame_us": max_us,
            "checksum": chk,
            "container_id": cid,
            "tier": tier,
            "rss_pages": rss,
        }
    return report


def wait_guest(log: Path, mode: str, timeout: float,
               running: Callable[[], bool]) -> dict[str, object]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        res = check_text(serial_text(log), mode)
        if res is not None:
            return res
        if not running():
            res = check_text(serial_text(log), mode)
            if res is not None:
                return res
            raise RuntimeError(f"VM exited before CapyLang pass marker:\n{serial_text(log)[-1200:]}")
        time.sleep(0.25)
    raise TimeoutError(f"capylang timeout after {timeout:g}s:\n{serial_text(log)[-1200:]}")


def run_qemu(args: argparse.Namespace, directory: Path, disk: Path) -> dict[str, object]:
    binary = resolve_qemu_binary(args.qemu)
    code, template = resolve_ovmf_or_raise(args.ovmf)
    log = directory / "serial.log"
    variables = create_runtime_ovmf_vars(log, template)
    command = make_qemu_cmd(
        binary, code, variables, disk, 0, MEMORY_MIB,
        debugcon_log=directory / "debugcon.log", cpu_cores=VCPUS, audio_hda=True,
    )
    command[command.index("-serial") + 1] = f"file:{log}"
    try:
        with (directory / "qemu.log").open("wb") as out:
            with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out,
                                  stderr=subprocess.STDOUT) as proc:
                try:
                    return wait_guest(log, args.mode, args.timeout, lambda: proc.poll() is None)
                finally:
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            proc.wait(timeout=5)
    finally:
        variables.unlink(missing_ok=True)


def run_vmware(args: argparse.Namespace, directory: Path, disk: Path) -> dict[str, object]:
    vmrun = args.vmrun or tool_path("vmrun")
    qemu_img = tool_path("qemu-img")
    if not vmrun or not qemu_img:
        raise FileNotFoundError("VMware requires vmrun and qemu-img")
    vmdk = directory / "target.vmdk"
    subprocess.run([qemu_img, "convert", "-f", "raw", "-O", "vmdk", "-o",
                    "subformat=monolithicSparse", str(disk), str(vmdk)], check=True)
    vmx = directory / "capyos-capylang.vmx"
    vmx.write_text(
        '.encoding = "UTF-8"\nconfig.version = "8"\nvirtualHW.version = "22"\n'
        'displayName = "CapyOS CapyLang Smoke"\nguestOS = "other-64"\n'
        'firmware = "efi"\nuefi.secureBoot.enabled = "FALSE"\n'
        'efi.serialConsole.enabled = "FALSE"\nbios.bootOrder = "hdd"\n'
        f'memsize = "{MEMORY_MIB}"\nnumvcpus = "{VCPUS}"\ncpuid.coresPerSocket = "{VCPUS}"\n'
        'sata0.present = "TRUE"\nsata0:0.present = "TRUE"\nsata0:0.fileName = "target.vmdk"\n'
        'ethernet0.present = "FALSE"\nserial0.present = "TRUE"\n'
        'serial0.startConnected = "TRUE"\nserial0.fileType = "file"\nserial0.fileName = "serial.log"\n'
        'sound.present = "TRUE"\nsound.virtualDev = "hdaudio"\nsound.autodetect = "TRUE"\nsound.startConnected = "TRUE"\n',
        encoding="utf-8",
    )
    vmrun_log = directory / "vmrun.log"
    next_poll = 0.0
    last_running = True

    def running(*, force: bool = False) -> bool:
        nonlocal next_poll, last_running
        if force or time.monotonic() >= next_poll:
            state = vmrun_command(vmrun, vmrun_log, "list")
            if state.returncode:
                raise RuntimeError("vmrun list failed")
            last_running = any(same_windows_path(p, vmx) for p in parse_vmrun_list(state.stdout))
            next_poll = time.monotonic() + 2.0
        return last_running

    try:
        res = vmrun_command(vmrun, vmrun_log, "start", str(vmx), "nogui")
        if res.returncode:
            raise RuntimeError("vmrun start failed")
        return wait_guest(directory / "serial.log", args.mode, args.timeout, running)
    finally:
        vmrun_command(vmrun, vmrun_log, "stop", str(vmx), "hard")
        if running(force=True):
            raise RuntimeError(f"VMware VM still running: {vmx}")
        vmdk.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--provider", choices=("qemu", "vmware", "both"), default="both")
    parser.add_argument("--mode", choices=("container", "bench-games", "all"), default="all")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf")
    parser.add_argument("--vmrun")
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()

    out = REPO / "build" / "ci" / "capylang"
    out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=out))
    iso = args.iso.resolve(strict=True)
    print(f"[info] ISO SHA-256 {sha256(iso)}: {iso}", flush=True)
    with tempfile.TemporaryDirectory(dir=run) as extracted:
        bootx64, kernel, manifest = extract_boot_files(iso, Path(extracted))
        providers = ("qemu", "vmware") if args.provider == "both" else (args.provider,)
        for prov in providers:
            directory = run / prov
            directory.mkdir()
            disk = directory / "target.img"
            try:
                provision_disk(
                    repo_root=REPO, disk_path=disk, disk_size="2G",
                    bootx64=bootx64, kernel=kernel, manifest=manifest,
                    keyboard_layout="us", language="en",
                    volume_key="CAPYOS-SMOKE-KEY-2026-0001",
                )
                report = run_qemu(args, directory, disk) if prov == "qemu" else run_vmware(args, directory, disk)
                report["provider"] = prov
                report["iso_sha256"] = sha256(iso)
                rep_path = out / f"report-{prov}-{args.mode}.json"
                rep_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
                print(f"[ok] {prov} ({args.mode}): {json.dumps(report)} -> {rep_path}", flush=True)
            finally:
                disk.unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
