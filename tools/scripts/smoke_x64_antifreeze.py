#!/usr/bin/env python3
"""Verify Etapa 14 hostile container anti-freeze, Tier 1 QoS, OOM isolation,
heartbeat hang detection, and <100 ms Force-Quit reclaim under 4 vCPUs on
both QEMU/KVM and live VMware Workstation.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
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
PASS_MARKER = "[smoke] antifreeze-container ok"
RE_OOM = re.compile(
    r"\[antifreeze\] oom-victim-killed=(\d+) core-reserve-intact=(\d+) desktop-reserve-intact=(\d+)"
)
RE_HUNG = re.compile(r"\[antifreeze\] hung-detected=(\d+)")
RE_KILL = re.compile(
    r"\[antifreeze\] force-kill-us=(\d+) leaked-pages=(\d+) leaked-processes=(\d+) leaked-tasks=(\d+)"
)
RE_LAT = re.compile(
    r"\[antifreeze\] cursor-frames=(\d+) cursor-max-gap-us=(\d+) paint-max-us=(\d+) ap-user-slices=(\d+)"
)
RE_SMP = re.compile(r"\[smp\] ready online=(\d+) discovered=(\d+)\b")


def check_text(text: str) -> str | None:
    fault = first_failure_marker(text)
    if fault:
        raise RuntimeError(f"guest fault: {fault}")
    if "[smoke] antifreeze-container FAIL" in text:
        raise RuntimeError("guest reported antifreeze failure")
    if PASS_MARKER not in text:
        return None
    smp = RE_SMP.search(text)
    if not smp or smp.groups() != (str(VCPUS), str(VCPUS)):
        raise RuntimeError(f"expected {VCPUS} SMP CPUs online, got {smp.groups() if smp else None}")
    oom = RE_OOM.search(text)
    hung = RE_HUNG.search(text)
    kill = RE_KILL.search(text)
    lat = RE_LAT.search(text)
    if not (oom and hung and kill and lat):
        raise RuntimeError("missing structured antifreeze metric markers")
    if oom.groups() != ("1", "1", "1") or hung.group(1) != "1":
        raise RuntimeError(f"OOM/hang invariants failed: oom={oom.groups()} hung={hung.groups()}")
    fk_us, lp, lpr, lt = map(int, kill.groups())
    if lp != 0 or lpr != 0 or lt != 0:
        raise RuntimeError(f"resource leak after Force-Quit: pages={lp} procs={lpr} tasks={lt}")
    if fk_us >= 100000:
        raise RuntimeError(f"Force-Quit exceeded 100 ms budget: {fk_us} us")
    cframes, cgap, paint, ap_slices = map(int, lat.groups())
    if cframes < 8 or cgap >= 16000 or paint >= 16000 or ap_slices <= 0:
        raise RuntimeError(
            f"Tier 1 responsiveness or AP slices failed: frames={cframes} "
            f"cursor_max={cgap}us paint_max={paint}us ap_slices={ap_slices}"
        )
    return (
        f"{VCPUS} CPUs, OOM/Core/Desk protected, hung detected, "
        f"force-kill={fk_us}us (0 leaks), cursor={cgap}us ({cframes} frames), "
        f"paint={paint}us, ap_slices={ap_slices}"
    )


def wait_guest(log: Path, timeout: float, running: Callable[[], bool]) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        res = check_text(serial_text(log))
        if res is not None:
            return res
        if not running():
            res = check_text(serial_text(log))
            if res is not None:
                return res
            raise RuntimeError("VM exited before antifreeze pass marker")
        time.sleep(0.25)
    raise TimeoutError(f"antifreeze timeout after {timeout:g}s")


def run_qemu(args: argparse.Namespace, directory: Path, disk: Path) -> str:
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
                    return wait_guest(log, args.timeout, lambda: proc.poll() is None)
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


def run_vmware(args: argparse.Namespace, directory: Path, disk: Path) -> str:
    vmrun = args.vmrun or tool_path("vmrun")
    qemu_img = tool_path("qemu-img")
    if not vmrun or not qemu_img:
        raise FileNotFoundError("VMware requires vmrun and qemu-img")
    vmdk = directory / "target.vmdk"
    subprocess.run([qemu_img, "convert", "-f", "raw", "-O", "vmdk", "-o",
                    "subformat=monolithicSparse", str(disk), str(vmdk)], check=True)
    vmx = directory / "capyos-antifreeze.vmx"
    vmx.write_text(
        '.encoding = "UTF-8"\nconfig.version = "8"\nvirtualHW.version = "22"\n'
        'displayName = "CapyOS Antifreeze Smoke"\nguestOS = "other-64"\n'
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
        return wait_guest(directory / "serial.log", args.timeout, running)
    finally:
        vmrun_command(vmrun, vmrun_log, "stop", str(vmx), "hard")
        if running(force=True):
            raise RuntimeError(f"VMware VM still running: {vmx}")
        vmdk.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--provider", choices=("qemu", "vmware", "both"), default="both")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf")
    parser.add_argument("--vmrun")
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()

    out = REPO / "build" / "ci" / "antifreeze"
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
                summary = run_qemu(args, directory, disk) if prov == "qemu" else run_vmware(args, directory, disk)
                print(f"[ok] {prov}: {summary}", flush=True)
            finally:
                disk.unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
