#!/usr/bin/env python3
"""Verify x86-64 AP startup and optional scheduler load in a bootable ISO.

The ISO wizard runs in UEFI before the kernel starts. Extract its exact loader,
kernel and manifest, then boot them from a freshly provisioned GPT SATA image.
No installer input or existing VM is needed. COM1 and hypervisor logs are
retained in build/ci/smp; disks and writable OVMF variables are disposable.
"""

from __future__ import annotations

import argparse
import hashlib
import math
import re
import shutil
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
from smoke_x64_vmware import tool_path
from smoke_x64_vmware_installer import parse_vmrun_list, same_windows_path

REPO = Path(__file__).resolve().parents[2]
MEMORY_MIB = 1024
SERIAL_READY = "[COM1] CapyOS 64-bit serial console ready"
BOOT_COMPLETE = "=== CapyOS Initial Setup ==="
ONLINE = re.compile(r"\[smp\] online cpu=(\d+) apic=(\d+)\b")
SUMMARY = re.compile(r"\[smp\] ready online=(\d+) discovered=(\d+)\b")
LOAD_PROGRESS = re.compile(r"^\[smp-load\] progress=([0-9]+)$", re.MULTILINE)
LOAD_CPU = re.compile(
    r"^\[smp-load\] cpu=([0-9]+) completed=([0-9]+) slices=([0-9]+)$", re.MULTILINE
)
LOAD_PASS = re.compile(
    r"^\[smp-load\] pass completed=([0-9]+) migrations=([0-9]+)$", re.MULTILINE
)


def checked(command: list[str], timeout: float = 60) -> str:
    result = subprocess.run(command, timeout=timeout, capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"{Path(command[0]).name} failed ({result.returncode}): "
                           f"{result.stderr.strip() or result.stdout.strip()}")
    return result.stdout


def check_load(text: str, count: int, ready: int, boot: int) -> str:
    progress = list(LOAD_PROGRESS.finditer(text))
    stats = list(LOAD_CPU.finditer(text))
    passes = list(LOAD_PASS.finditer(text))
    if len(passes) != 1 or not ready < passes[0].start() < boot:
        raise RuntimeError("missing, duplicate or unordered scheduler load verdict")
    end = passes[0].start()
    checkpoints = [int(marker[1]) for marker in progress]
    if (len(checkpoints) < 2 or checkpoints[0] == 0
            or any(a >= b for a, b in zip(checkpoints, checkpoints[1:]))
            or any(not ready < marker.start() < end for marker in progress)):
        raise RuntimeError(f"scheduler load did not make sustained progress: {checkpoints}")
    cpus = {int(marker[1]): (int(marker[2]), int(marker[3])) for marker in stats}
    if (len(stats) != count or set(cpus) != set(range(count))
            or any(completed == 0 or slices < completed for completed, slices in cpus.values())
            or any(not ready < marker.start() < end for marker in stats)):
        raise RuntimeError(f"missing, duplicate or invalid per-CPU load statistics: {cpus}")
    completed, migrations = map(int, passes[0].groups())
    if completed != sum(stats[0] for stats in cpus.values()) or migrations == 0:
        raise RuntimeError(f"inconsistent completions or no load migration: {passes[0][0]}")
    return (f"{completed} completed, {migrations} migrations, "
            f"checkpoints={checkpoints}, CPU (completions, slices)={cpus}")


DESKTOP_MARKERS = ("[desktop-load] launched 10 menu apps",
                   "[desktop-load] Ring-3 workers completed",
                   "[desktop-load] browser rendered", "[desktop-load] cursor ready",
                   "[smoke] media-player-playlist ready")


def boot_result(text: str, count: int, require_load: bool = False,
                require_desktop: bool = False) -> str | None:
    fault = first_failure_marker(text)
    if fault:
        raise RuntimeError(f"guest fault: {fault}")
    if require_load and "[smp-load] fail" in text:
        raise RuntimeError("guest reported a scheduler load failure")
    if require_desktop:
        if any(marker in text for marker in ("[desktop-load] fail",
               "[smoke] audio-playback-roundtrip FAIL", "[smoke] media-player-playlist FAIL")):
            raise RuntimeError("guest reported a desktop load failure")
        if not all(marker in text for marker in DESKTOP_MARKERS):
            return None
    boot = text.find(DESKTOP_MARKERS[-1] if require_desktop else BOOT_COMPLETE)
    if boot < 0:
        return None

    ready = text.find(SERIAL_READY)
    summaries = list(SUMMARY.finditer(text))
    online = list(ONLINE.finditer(text))
    if (ready < 0 or len(summaries) != 1 or not ready < summaries[0].start() < boot
            or summaries[0].groups() != (str(count), str(count))):
        raise RuntimeError(f"guest booted without the expected {count}-CPU SMP summary")
    cpus = [(int(marker[1]), int(marker[2])) for marker in online]
    if (len(cpus) != count or {cpu for cpu, _ in cpus} != set(range(count))
            or len({apic for _, apic in cpus}) != count
            or any(not ready < marker.start() < summaries[0].start() for marker in online)):
        raise RuntimeError(f"missing, duplicate or unordered CPU/APIC records: {cpus}")
    result = f"{count} CPUs online, CPU/APIC pairs={cpus}"
    if require_load:
        result += f"; {check_load(text, count, summaries[0].end(), boot)}"
    if require_desktop:
        cursor = re.search(r"\[desktop-load\] cursor-frames=(\d+) max-gap-us=(\d+)", text)
        if not cursor or int(cursor[1]) < 8 or int(cursor[2]) >= 500000:
            raise RuntimeError("missing cursor progress measurement")
        records = re.findall(r"\[desktop-load\] user-cpu=(\d+) slices=(\d+)", text)
        user_slices = {int(cpu): int(slices) for cpu, slices in records}
        if (len(records) != count - 1 or set(user_slices) != set(range(1, count))
                or any(slices == 0 for slices in user_slices.values())):
            raise RuntimeError("expected Ring-3 execution on all secondary CPUs")
        result += (f"; desktop, browser, playlist and {cursor[1]} cursor frames (max {cursor[2]} us)"
                   f"; Ring-3 slices on APs={user_slices}")
    return result


def check_http_desktop(text: str) -> None:
    fetched = text.find("[desktop-load] browser HTTP ready")
    if not 0 <= fetched < text.find("[desktop-load] browser rendered"):
        raise RuntimeError("guest did not fetch the HTTP fixture before rendering")
    cursor = re.search(r"\[desktop-load\] cursor-frames=\d+ max-gap-us=(\d+) over-budget=(\d+)", text)
    if not cursor:
        raise RuntimeError("missing HTTP cursor latency measurement")
    if int(cursor[1]) >= 16000 or int(cursor[2]):
        raise RuntimeError(f"cursor missed the 16 ms target: {cursor[1]} us, {cursor[2]} misses")
    paint = re.search(r"\[desktop-load\] max-phase-us [^\r\n]*\bpaint=(\d+)\b", text)
    if not paint or not int(paint[1]):
        raise RuntimeError("missing desktop paint measurement")
    if int(paint[1]) >= 16000:
        raise RuntimeError(f"paint missed the 16 ms target: {paint[1]} us")


def serial_text(path: Path) -> str:
    try:
        return path.read_text(encoding="latin-1")
    except FileNotFoundError:
        return ""


def wait_guest(path: Path, count: int, args: argparse.Namespace,
               running: Callable[[], bool]) -> None:
    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        if boot_result(serial_text(path), count, args.require_load, args.require_desktop) is not None:
            if not running():
                raise RuntimeError("VM stopped at the guest success marker")
            return
        if not running():
            raise RuntimeError("VM stopped before the guest success marker")
        time.sleep(0.25)
    marker = DESKTOP_MARKERS[-1] if args.require_desktop else BOOT_COMPLETE
    raise TimeoutError(f"COM1 did not reach {marker!r} in {args.timeout:g}s")


def boot_qemu(args: argparse.Namespace, count: int, directory: Path, disk: Path) -> None:
    binary = resolve_qemu_binary(args.qemu)
    code, template = resolve_ovmf_or_raise(args.ovmf)
    log = directory / "serial.log"
    variables = create_runtime_ovmf_vars(log, template)
    command = make_qemu_cmd(binary, code, variables, disk, 0, MEMORY_MIB,
                            debugcon_log=directory / "debugcon.log", cpu_cores=count,
                            audio_hda=args.require_desktop)
    command[command.index("-serial") + 1] = f"file:{log}"
    if args.http_port:
        # SLIRP exposes just the fixture address, with unrelated egress blocked.
        command[command.index("-netdev") + 1] += (
            f",guestfwd=tcp:10.0.2.100:{args.http_port}-tcp:127.0.0.1:{args.http_port}"
        )
    print(f"[info] {checked([binary, '--version']).splitlines()[0]}; "
          f"{command[command.index('-machine') + 1]}, OVMF={code}, "
          f"{count} vCPUs, {MEMORY_MIB} MiB, SATA, restricted E1000", flush=True)
    try:
        with (directory / "qemu.log").open("wb") as output:
            with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=output,
                                  stderr=subprocess.STDOUT) as process:
                try:
                    wait_guest(log, count, args, lambda: process.poll() is None)
                finally:
                    if process.poll() is None:
                        process.terminate()
                        try:
                            process.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait(timeout=5)
    finally:
        variables.unlink(missing_ok=True)


def vmrun_command(vmrun: str, log: Path, *args: str) -> subprocess.CompletedProcess[str]:
    result = subprocess.run([vmrun, "-T", "ws", *args], capture_output=True,
                            text=True, timeout=30)
    with log.open("a", encoding="utf-8") as output:
        output.write(f"{args[0]} exit={result.returncode}\n")
        # The list output may name unrelated personal VMs.
        if args[0] != "list" or result.returncode:
            output.write(result.stdout + result.stderr)
    return result


def boot_vmware(args: argparse.Namespace, count: int, directory: Path, disk: Path) -> None:
    vmrun = args.vmrun or tool_path("vmrun")
    qemu_img = tool_path("qemu-img")
    if not vmrun or not qemu_img:
        raise FileNotFoundError("VMware validation requires vmrun and qemu-img")
    vmdk = directory / "target.vmdk"
    checked([qemu_img, "convert", "-f", "raw", "-O", "vmdk", "-o",
             "subformat=monolithicSparse", str(disk), str(vmdk)])
    vmx = directory / "capyos-smp.vmx"
    ethernet = ('ethernet0.present = "TRUE"\nethernet0.connectionType = "hostonly"\n'
                'ethernet0.virtualDev = "e1000"\nethernet0.startConnected = "TRUE"\n'
                if args.http_port else 'ethernet0.present = "FALSE"\n')
    vmx.write_text(
        '.encoding = "UTF-8"\n'
        'config.version = "8"\n'
        'virtualHW.version = "22"\n'
        'displayName = "CapyOS SMP smoke"\n'
        'guestOS = "other-64"\n'
        'firmware = "efi"\n'
        'uefi.secureBoot.enabled = "FALSE"\n'
        'efi.serialConsole.enabled = "FALSE"\n'
        'bios.bootOrder = "hdd"\n'
        f'memsize = "{MEMORY_MIB}"\n'
        f'numvcpus = "{count}"\n'
        f'cpuid.coresPerSocket = "{count}"\n'
        'sata0.present = "TRUE"\n'
        'sata0:0.present = "TRUE"\n'
        'sata0:0.fileName = "target.vmdk"\n'
        + ethernet +
        'serial0.present = "TRUE"\n'
        'serial0.startConnected = "TRUE"\n'
        'serial0.fileType = "file"\n'
        'serial0.fileName = "serial.log"\n' +
        ('sound.present = "TRUE"\nsound.virtualDev = "hdaudio"\n'
         'sound.autodetect = "TRUE"\nsound.startConnected = "TRUE"\n'
         if args.require_desktop else ''), encoding="utf-8",
    )
    print(f"[info] VMware Workstation, UEFI, {count} vCPUs, "
          f"{MEMORY_MIB} MiB, SATA, {'host-only E1000' if args.http_port else 'no NIC'}",
          flush=True)
    log = directory / "vmrun.log"
    next_poll = 0.0
    last_running = True

    def running(*, force: bool = False) -> bool:
        nonlocal next_poll, last_running
        if force or time.monotonic() >= next_poll:
            state = vmrun_command(vmrun, log, "list")
            if state.returncode:
                raise RuntimeError("vmrun list failed; see vmrun.log")
            last_running = any(same_windows_path(path, vmx)
                               for path in parse_vmrun_list(state.stdout))
            next_poll = time.monotonic() + 2
        return last_running

    try:
        result = vmrun_command(vmrun, log, "start", str(vmx), "nogui")
        if result.returncode:
            raise RuntimeError("vmrun start failed; run in a native VMware session with setuid "
                               "permitted on Linux; see vmrun.log")
        wait_guest(directory / "serial.log", count, args, running)
    finally:
        vmrun_command(vmrun, log, "stop", str(vmx), "hard")
        if running(force=True):
            raise RuntimeError(f"VMware VM still running: {vmx}")
        vmdk.unlink(missing_ok=True)


def extract_boot_files(iso: Path, directory: Path) -> tuple[Path, Path, Path]:
    xorriso = tool_path("xorriso")
    if not xorriso:
        raise FileNotFoundError("xorriso is required to extract the ISO artifacts")
    bootx64, kernel, manifest = (directory / name for name in
                                 ("BOOTX64.EFI", "capyos64.bin", "manifest.bin"))
    checked([xorriso, "-osirrox", "on", "-indev", str(iso),
             "-extract", "/EFI/BOOT/BOOTX64.EFI", str(bootx64),
             "-extract", "/boot/capyos64.bin", str(kernel),
             "-extract", "/boot/manifest.bin", str(manifest)])
    return bootx64, kernel, manifest


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--provider", choices=("qemu", "vmware", "both"), default="both")
    parser.add_argument("--cpus", type=int, choices=(1, 2, 4), nargs="+",
                        help="Default: QEMU 1/2/4 vCPUs and VMware 2/4 vCPUs")
    parser.add_argument("--require-load", action="store_true",
                        help="Require scheduler stress results from an instrumented kernel at 4 vCPUs")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf", help="Explicit path to OVMF_CODE.fd")
    parser.add_argument("--vmrun")
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--require-desktop", action="store_true",
                        help="Require desktop, browser, cursor and audio under SMP load")
    parser.add_argument("--http-port", type=int,
                        help="Expose the controlled host HTTP fixture on this port")
    args = parser.parse_args()
    if args.http_port is not None and (not args.require_desktop or not 1 <= args.http_port <= 65535):
        parser.error("--http-port requires --require-desktop and a valid TCP port")
    args.require_load = args.require_load or args.require_desktop
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be finite and positive")
    if args.require_load and args.cpus and set(args.cpus) != {4}:
        parser.error("--require-load requires a 4-vCPU guest")
    providers = {"qemu": boot_qemu, "vmware": boot_vmware}
    out = REPO / "build" / "ci" / "smp"
    out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=out))
    failed = False
    try:
        iso = args.iso.resolve(strict=True)
        iso_digest = sha256(iso)
        print(f"[info] ISO SHA-256 {iso_digest}: {iso}", flush=True)
        print(f"[info] evidence: {run}", flush=True)
        if args.provider in ("vmware", "both") and (vmware := tool_path("vmware")):
            print(f"[info] {checked([vmware, '-v']).strip()}", flush=True)
        with tempfile.TemporaryDirectory(dir=run) as extracted:
            bootx64, kernel, manifest = extract_boot_files(iso, Path(extracted))
            if sha256(iso) != iso_digest:
                raise RuntimeError("ISO changed during extraction")
            print(f"[info] kernel SHA-256 {sha256(kernel)}", flush=True)
            for name, boot in providers.items():
                if args.provider not in (name, "both"):
                    continue
                defaults = (4,) if args.require_load else (1, 2, 4) if name == "qemu" else (2, 4)
                for count in dict.fromkeys(args.cpus or defaults):
                    directory = run / f"{name}-{count}"
                    directory.mkdir()
                    disk = directory / "target.img"
                    try:
                        provision_disk(repo_root=REPO, disk_path=disk, disk_size="2G",
                                       bootx64=bootx64, kernel=kernel, manifest=manifest,
                                       keyboard_layout="us", language="en",
                                       volume_key="CAPYOS-SMOKE-KEY-2026-0001")
                        boot(args, count, directory, disk)
                        captured = serial_text(directory / "serial.log")
                        result = boot_result(captured, count, args.require_load, args.require_desktop)
                        if result is None:
                            raise RuntimeError("guest success marker lost during shutdown")
                        if args.http_port:
                            check_http_desktop(captured)
                        detail = "" if args.require_desktop else ", initial setup reached"
                        print(f"[ok] {name}: {result}{detail}", flush=True)
                    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
                        print(f"[err] {name}-{count}: {error}; evidence: {directory}",
                              file=sys.stderr)
                        failed = True
                    finally:
                        disk.unlink(missing_ok=True)
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        print(f"[err] {error}; evidence: {run}", file=sys.stderr)
        return 1
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
