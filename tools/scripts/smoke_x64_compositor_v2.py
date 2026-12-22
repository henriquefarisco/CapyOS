#!/usr/bin/env python3
"""Verify CapyDisplay 2.0 (Etapa 15) on QEMU (VirtIO-GPU 2D + GOP SSE2) and
VMware Workstation with live 8-view PNG screenshot capture and 60 FPS telemetry.
"""

from __future__ import annotations

import argparse
import json
import re
import socket
import struct
import subprocess
import tempfile
import time
import zlib
from pathlib import Path

from smoke_marker_policy import first_failure_marker
from smoke_x64_common import (
    create_runtime_ovmf_vars,
    provision_disk,
    resolve_ovmf_or_raise,
    resolve_qemu_binary,
)
from smoke_x64_session import make_qemu_cmd
from smoke_x64_qemu_usb_hid import qmp_execute
from smoke_x64_smp import extract_boot_files, serial_text, sha256, vmrun_command
from smoke_x64_vmware import tool_path
from smoke_x64_vmware_installer import parse_vmrun_list, same_windows_path

REPO = Path(__file__).resolve().parents[2]
MEMORY_MIB = 1024
VCPUS = 4
VIEWS = (
    "01-arquivos",
    "02-controle",
    "03-busca",
    "04-espacos",
    "05-aparencia",
    "06-tarefas",
    "07-menu",
    "08-dock",
)
PASS_MARKER = "[smoke] media-player-playlist ready"
RE_TELEM = re.compile(
    r"\[comp2-smoke\] backend=(\S+) paint_max_us=(\d+) p95_us=(\d+) "
    r"cursor_max_us=(\d+) dropped=(\d+) blur_hits=(\d+) smp_tiles=(\d+) "
    r"degradation=(\d+) avx2=(\d+) pass=(\d+)"
)


def ppm_to_png(ppm_path: Path, png_path: Path) -> None:
    data = ppm_path.read_bytes()
    pos = 0

    def next_token() -> bytes:
        nonlocal pos
        while pos < len(data) and data[pos] in b" \t\r\n#":
            if data[pos] == ord("#"):
                while pos < len(data) and data[pos] != ord("\n"):
                    pos += 1
            else:
                pos += 1
        start = pos
        while pos < len(data) and data[pos] not in b" \t\r\n":
            pos += 1
        return data[start:pos]

    magic = next_token()
    if magic != b"P6":
        raise RuntimeError(f"unexpected PPM format {magic!r} in {ppm_path}")
    w = int(next_token())
    h = int(next_token())
    maxv = int(next_token())
    if maxv != 255:
        raise RuntimeError(f"unsupported PPM maxval {maxv}")
    # Single whitespace byte after header maxval.
    pos += 1
    rgb = data[pos : pos + w * h * 3]
    if len(rgb) != w * h * 3:
        raise RuntimeError(f"truncated PPM body in {ppm_path}")
    raw_rows = bytearray()
    stride = w * 3
    for y in range(h):
        raw_rows.append(0)
        raw_rows.extend(rgb[y * stride : (y + 1) * stride])

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6))
        + chunk(b"IEND", b"")
    )
    png_path.parent.mkdir(parents=True, exist_ok=True)
    png_path.write_bytes(png)


def wait_and_capture(
    log: Path,
    timeout: float,
    running,
    capture_fn,
    shots_dir: Path,
    expected_backend: str | None = None,
) -> dict[str, str]:
    deadline = time.monotonic() + timeout
    captured: set[str] = set()
    while time.monotonic() < deadline:
        text = serial_text(log)
        fault = first_failure_marker(text)
        if fault:
            raise RuntimeError(f"guest fault: {fault}")
        if "[smoke] media-player-playlist FAIL" in text:
            raise RuntimeError("guest compositor v2 smoke failed")
        for view in VIEWS:
            if view not in captured and f"[comp2-smoke] view={view} ready" in text:
                capture_fn(shots_dir / f"{view}.png")
                captured.add(view)
        m = RE_TELEM.search(text)
        if m and PASS_MARKER in text:
            if len(captured) != len(VIEWS):
                raise RuntimeError(
                    f"missing view screenshots: got {sorted(captured)}"
                )
            telem = {
                "backend": m.group(1),
                "paint_max_us": int(m.group(2)),
                "p95_us": int(m.group(3)),
                "cursor_max_us": int(m.group(4)),
                "dropped": int(m.group(5)),
                "blur_hits": int(m.group(6)),
                "smp_tiles": int(m.group(7)),
                "degradation": int(m.group(8)),
                "avx2": int(m.group(9)),
                "pass": int(m.group(10)),
            }
            if expected_backend and telem["backend"] != expected_backend:
                raise RuntimeError(
                    f"expected backend={expected_backend}, got {telem['backend']}"
                )
            if telem["avx2"] != 0:
                raise RuntimeError(f"AVX2 must remain disabled, got avx2={telem['avx2']}")
            if telem["paint_max_us"] >= 16667 or telem["cursor_max_us"] >= 16000:
                raise RuntimeError(
                    f"latency budget exceeded: paint={telem['paint_max_us']}us "
                    f"cursor={telem['cursor_max_us']}us"
                )
            return telem
        if not running():
            raise RuntimeError("VM exited before compositor-v2 completion markers")
        time.sleep(0.08)
    raise TimeoutError(f"compositor-v2 timeout after {timeout:g}s (captured={sorted(captured)})")


def run_qemu(
    args: argparse.Namespace,
    directory: Path,
    disk: Path,
    shots_dir: Path,
    gpu_mode: str,
) -> dict[str, str]:
    binary = resolve_qemu_binary(args.qemu)
    code, template = resolve_ovmf_or_raise(args.ovmf)
    log = directory / "serial.log"
    qmp = directory / "qmp.sock"
    variables = create_runtime_ovmf_vars(log, template)
    command = make_qemu_cmd(
        binary,
        code,
        variables,
        disk,
        0,
        MEMORY_MIB,
        debugcon_log=directory / "debugcon.log",
        cpu_cores=VCPUS,
        audio_hda=True,
    )
    command[command.index("-serial") + 1] = f"file:{log}"
    if gpu_mode == "virtio":
        command += ["-vga", "none", "-device", "virtio-vga,xres=1280,yres=720"]
    command += ["-qmp", f"unix:{qmp},server=on,wait=off"]

    pending_ppms: list[tuple[Path, Path]] = []

    def capture(out_png: Path) -> None:
        out_png.parent.mkdir(parents=True, exist_ok=True)
        ppm = out_png.with_suffix(".ppm")
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
            client.settimeout(5)
            client.connect(str(qmp))
            with client.makefile("rwb") as stream:
                greeting = json.loads(stream.readline(65537))
                if "QMP" not in greeting:
                    raise RuntimeError("invalid QMP greeting")
                qmp_execute(stream, "qmp_capabilities")
                qmp_execute(stream, "screendump", {"filename": str(ppm)})
        pending_ppms.append((ppm, out_png))

    try:
        with (directory / "qemu.log").open("wb") as out:
            with subprocess.Popen(
                command, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT
            ) as proc:
                try:
                    return wait_and_capture(
                        log,
                        args.timeout,
                        lambda: proc.poll() is None,
                        capture,
                        shots_dir,
                        expected_backend="virtio-2d" if gpu_mode == "virtio" else "gop-fb",
                    )
                finally:
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=5)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            proc.wait(timeout=5)
    finally:
        for ppm, out_png in pending_ppms:
            if ppm.exists():
                ppm_to_png(ppm, out_png)
                ppm.unlink(missing_ok=True)
        variables.unlink(missing_ok=True)
        qmp.unlink(missing_ok=True)


def run_vmware(
    args: argparse.Namespace,
    directory: Path,
    disk: Path,
    shots_dir: Path,
) -> dict[str, str]:
    vmrun = args.vmrun or tool_path("vmrun")
    vmcli = tool_path("vmcli")
    qemu_img = tool_path("qemu-img")
    if not vmrun or not vmcli or not qemu_img:
        raise FileNotFoundError("VMware requires vmrun, vmcli, and qemu-img")
    vmdk = directory / "target.vmdk"
    subprocess.run(
        [qemu_img, "convert", "-f", "raw", "-O", "vmdk", "-o",
         "subformat=monolithicSparse", str(disk), str(vmdk)],
        check=True,
    )
    vmx = directory / "capyos-comp2.vmx"
    vmx.write_text(
        '.encoding = "UTF-8"\nconfig.version = "8"\nvirtualHW.version = "22"\n'
        'displayName = "CapyOS Compositor v2 Smoke"\nguestOS = "other-64"\n'
        'firmware = "efi"\nuefi.secureBoot.enabled = "FALSE"\n'
        'efi.serialConsole.enabled = "FALSE"\nbios.bootOrder = "hdd"\n'
        f'memsize = "{MEMORY_MIB}"\nnumvcpus = "{VCPUS}"\ncpuid.coresPerSocket = "{VCPUS}"\n'
        'sata0.present = "TRUE"\nsata0:0.present = "TRUE"\nsata0:0.fileName = "target.vmdk"\n'
        'ethernet0.present = "FALSE"\nserial0.present = "TRUE"\n'
        'serial0.startConnected = "TRUE"\nserial0.fileType = "file"\nserial0.fileName = "serial.log"\n'
        'sound.present = "TRUE"\nsound.virtualDev = "hdaudio"\nsound.autodetect = "TRUE"\nsound.startConnected = "TRUE"\n'
        'svga.present = "TRUE"\nsvga.vramSize = "33554432"\n',
        encoding="utf-8",
    )
    vmrun_log = directory / "vmrun.log"
    shots_dir.mkdir(parents=True, exist_ok=True)
    next_poll = 0.0
    last_running = True

    def running(*, force: bool = False) -> bool:
        nonlocal next_poll, last_running
        if force or time.monotonic() >= next_poll:
            state = vmrun_command(vmrun, vmrun_log, "list")
            if state.returncode:
                raise RuntimeError("vmrun list failed")
            last_running = any(
                same_windows_path(p, vmx) for p in parse_vmrun_list(state.stdout)
            )
            next_poll = time.monotonic() + 2.0
        return last_running

    def capture(out_png: Path) -> None:
        res = subprocess.run(
            [str(vmcli), str(vmx), "MKS", "captureScreenshot", str(out_png)],
            capture_output=True,
            text=True,
            timeout=15,
        )
        if res.returncode != 0 or not out_png.is_file() or out_png.stat().st_size == 0:
            raise RuntimeError(
                f"VMware MKS captureScreenshot failed: rc={res.returncode} {res.stderr}"
            )

    try:
        res = vmrun_command(vmrun, vmrun_log, "start", str(vmx), "nogui")
        if res.returncode:
            raise RuntimeError("vmrun start failed")
        return wait_and_capture(
            directory / "serial.log", args.timeout, running, capture, shots_dir,
            expected_backend="gop-fb",
        )
    finally:
        vmrun_command(vmrun, vmrun_log, "stop", str(vmx), "hard")
        if running(force=True):
            raise RuntimeError(f"VMware VM still running: {vmx}")
        vmdk.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--provider", choices=("qemu", "vmware", "both"), default="both")
    parser.add_argument("--gpu", choices=("virtio", "gop", "both"), default="virtio")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf")
    parser.add_argument("--vmrun")
    parser.add_argument("--timeout", type=float, default=160)
    args = parser.parse_args()

    out = REPO / "build" / "ci" / "compositor-v2"
    out.mkdir(parents=True, exist_ok=True)
    shots_root = out / "screenshots"
    run = Path(tempfile.mkdtemp(prefix="run-", dir=out))
    iso = args.iso.resolve(strict=True)
    print(f"[info] ISO SHA-256 {sha256(iso)}: {iso}", flush=True)

    with tempfile.TemporaryDirectory(dir=run) as extracted:
        bootx64, kernel, manifest = extract_boot_files(iso, Path(extracted))
        providers = ("qemu", "vmware") if args.provider == "both" else (args.provider,)
        for prov in providers:
            if prov == "qemu":
                modes = ("virtio", "gop") if args.gpu == "both" else (args.gpu,)
                for gmode in modes:
                    d = run / f"qemu-{gmode}"
                    d.mkdir()
                    disk = d / "target.img"
                    try:
                        provision_disk(
                            repo_root=REPO, disk_path=disk, disk_size="2G",
                            bootx64=bootx64, kernel=kernel, manifest=manifest,
                            keyboard_layout="us", language="pt-BR",
                            volume_key="CAPYOS-SMOKE-KEY-2026-0001",
                        )
                        t = run_qemu(args, d, disk, shots_root / f"qemu-{gmode}", gmode)
                        print(f"[ok] qemu-{gmode}: {t}", flush=True)
                    finally:
                        disk.unlink(missing_ok=True)
            else:
                d = run / "vmware"
                d.mkdir()
                disk = d / "target.img"
                try:
                    provision_disk(
                        repo_root=REPO, disk_path=disk, disk_size="2G",
                        bootx64=bootx64, kernel=kernel, manifest=manifest,
                        keyboard_layout="us", language="pt-BR",
                        volume_key="CAPYOS-SMOKE-KEY-2026-0001",
                    )
                    t = run_vmware(args, d, disk, shots_root / "vmware")
                    print(f"[ok] vmware: {t}", flush=True)
                finally:
                    disk.unlink(missing_ok=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
