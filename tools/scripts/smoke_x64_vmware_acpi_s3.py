#!/usr/bin/env python3
"""Live VMware Workstation ACPI S3 Suspend-to-RAM and Resume smoke test."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
import uuid
from pathlib import Path

from smoke_x64_common import (
    print_log_tail,
    provision_disk,
    run_build_if_requested,
    validate_installed_disk_artifacts,
)
from smoke_x64_flow import (
    ensure_shell_after_login,
    login,
    maybe_run_first_boot_setup,
    run_cmd,
    run_open_write,
    trigger_poweroff,
)
from smoke_x64_vmware_installer import (
    VmwareConsole,
    WindowsPipeConsole,
    _default_vmware_bin,
    create_vmdk,
    write_vmx,
)
from smoke_x64_vmware_installer_contract import exact_extent_size_mib


def render_s3_vmx(
    *,
    display_name: str,
    target_descriptor: Path,
    pipe_name: str,
) -> str:
    """Render an isolated UEFI+SATA+E1000+serial VMX for VMware ACPI S3 testing."""
    values = (display_name, str(target_descriptor), pipe_name)
    if any(not v or "\n" in v or "\r" in v or '"' in v for v in values):
        raise ValueError("VMX values contain unsupported characters")
    pipe_path = pipe_name if pipe_name.startswith("/") else "\\\\.\\pipe\\" + pipe_name
    return (
        '.encoding = "UTF-8"\n'
        'config.version = "8"\n'
        'virtualHW.version = "22"\n'
        f'displayName = "{display_name}"\n'
        'guestOS = "other-64"\n'
        'firmware = "efi"\n'
        'uefi.secureBoot.enabled = "FALSE"\n'
        'efi.serialConsole.enabled = "FALSE"\n'
        'acpi.s3.disable = "FALSE"\n'
        'chipset.onlineStandby = "TRUE"\n'
        'bios.bootOrder = "hdd"\n'
        'memsize = "1024"\n'
        'numvcpus = "2"\n'
        'sata0.present = "TRUE"\n'
        'sata0:0.present = "TRUE"\n'
        f'sata0:0.fileName = "{target_descriptor}"\n'
        'sata0:0.redo = ""\n'
        'ethernet0.present = "TRUE"\n'
        'ethernet0.connectionType = "nat"\n'
        'ethernet0.virtualDev = "e1000"\n'
        'ethernet0.addressType = "generated"\n'
        'serial0.present = "TRUE"\n'
        'serial0.startConnected = "TRUE"\n'
        'serial0.fileType = "pipe"\n'
        f'serial0.fileName = "{pipe_path}"\n'
        'serial0.pipe.endPoint = "server"\n'
        'serial0.tryNoRxLoss = "TRUE"\n'
        'serial0.yieldOnMsrRead = "TRUE"\n'
        'sound.present = "FALSE"\n'
        'usb.present = "FALSE"\n'
        'floppy0.present = "FALSE"\n'
        'tools.syncTime = "FALSE"\n'
    )


def _run_host_tool(
    cmd: list[str], host_log: Path, action: str, *, cmd_timeout: float = 30.0
) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(cmd, capture_output=True, text=True, check=False, timeout=cmd_timeout)
    with host_log.open("a", encoding="utf-8") as stream:
        stream.write(
            f"action={action}\ncmd={' '.join(cmd)}\nexit_code={result.returncode}\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}\n"
        )
    return result


def _trigger_vmware_wake(
    *,
    console: VmwareConsole,
    vmrun: Path,
    vmcli: Path,
    vmx: Path,
    host_log: Path,
    mark: int,
    timeout: float,
) -> None:
    """Wait briefly for guest S3 entry, inspect VMware state, then wake VM."""
    enter_deadline = time.monotonic() + 10.0
    while time.monotonic() < enter_deadline:
        text = console.text_since(mark)
        if "[ok] Resumed from ACPI S3" in text:
            return
        if "Entering ACPI S3" in text or "ACPI: entering S3" in text:
            break
        time.sleep(0.1)

    time.sleep(1.0)
    power_state = _run_host_tool([str(vmcli), str(vmx), "Power", "query"], host_log, "power-query-s3")
    state_text = (power_state.stdout + "\n" + power_state.stderr).lower()
    print(f"[info] VMware Power query after power-suspend: {power_state.stdout.strip()}", flush=True)

    # First try HID wake via MKS key event (AT set-1 Enter press+release), then Power Start/Unpause if needed.
    _run_host_tool(
        [str(vmcli), str(vmx), "MKS", "sendKeySequence", "0x1c"],
        host_log,
        "wake-mks-keyseq",
    )
    time.sleep(1.5)
    if "[ok] Resumed from ACPI S3" in console.text_since(mark):
        return

    if "suspended" in state_text or "off" in state_text:
        _run_host_tool([str(vmcli), str(vmx), "Power", "Start"], host_log, "wake-power-start")
    elif "paused" in state_text:
        _run_host_tool([str(vmcli), str(vmx), "Power", "Unpause"], host_log, "wake-power-unpause")
    else:
        _run_host_tool([str(vmcli), str(vmx), "MKS", "sendKeyEvent", "0x1c", "1"], host_log, "wake-mks-key-down")
        time.sleep(0.1)
        _run_host_tool([str(vmcli), str(vmx), "MKS", "sendKeyEvent", "0x1c", "0"], host_log, "wake-mks-key-up")
        time.sleep(1.0)
        if "[ok] Resumed from ACPI S3" not in console.text_since(mark):
            _run_host_tool([str(vmrun), "-T", "ws", "start", str(vmx), "nogui"], host_log, "wake-vmrun-start")

    console.wait_for("[ok] Resumed from ACPI S3 (resumes=1)", timeout=timeout, start_at=mark)


def _host_suspend_and_resume(
    *,
    console: VmwareConsole,
    pipe_name: str,
    vmrun: Path,
    vmx: Path,
    host_log: Path,
    resume_log: Path,
    password: str,
    volume_key: str,
    verbose: bool,
    timeout: float,
) -> WindowsPipeConsole:
    """Suspend live VMware VM via vmrun and reconnect serial after resume without reboot."""
    console.disconnect()
    print("[info] suspending disposable VMware VM via vmrun suspend hard...", flush=True)
    res = _run_host_tool([str(vmrun), "-T", "ws", "suspend", str(vmx), "hard"], host_log, "suspend-hard")
    if res.returncode != 0:
        raise RuntimeError(f"vmrun suspend failed: {res.stderr.strip() or res.stdout.strip()}")

    time.sleep(1.0)
    if os.name != "nt" and console.pipe_path.startswith("/"):
        Path(console.pipe_path).unlink(missing_ok=True)

    print("[info] resuming disposable VMware VM via vmrun start nogui...", flush=True)
    resume_res = _run_host_tool([str(vmrun), "-T", "ws", "start", str(vmx), "nogui"], host_log, "resume-start")
    if resume_res.returncode != 0:
        raise RuntimeError(f"vmrun resume start failed: {resume_res.stderr.strip() or resume_res.stdout.strip()}")

    print("[info] reconnecting serial console after VMware resume...", flush=True)
    resumed_console = WindowsPipeConsole(
        pipe_name,
        resume_log,
        secrets=(password, volume_key),
        verbose=verbose,
    )
    resumed_console.connect()
    try:
        mark = resumed_console.marker()
        resumed_console.send_line("")
        resumed_console.wait_for(">~> ", timeout=timeout, start_at=mark)
        print("[ok] VMware host-suspend resumed live shell without reboot", flush=True)
        return resumed_console
    except BaseException:
        resumed_console.disconnect()
        raise


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vmrun", type=Path, default=_default_vmware_bin("vmrun"))
    parser.add_argument("--vdiskmanager", type=Path, default=_default_vmware_bin("vmware-vdiskmanager"))
    parser.add_argument("--vmcli", type=Path, default=_default_vmware_bin("vmcli"))
    parser.add_argument("--work-root", type=Path, default=Path("build/ci/vmware-acpi-s3"))
    parser.add_argument("--mode", choices=("acpi-s3", "host-suspend"), default="acpi-s3")
    parser.add_argument("--disk-size", default="2GB")
    parser.add_argument("--step-timeout", type=float, default=120.0)
    parser.add_argument("--build", action="store_true")
    parser.add_argument("--user", default="admin")
    parser.add_argument("--password", default="admin", help="Disposable lab account only")
    parser.add_argument("--keyboard-layout", default="us")
    parser.add_argument("--language", default="en")
    parser.add_argument("--volume-key", default="CAPYOS-SMOKE-KEY-2026-0001")
    parser.add_argument("--artifact-dir", type=Path, default=Path("build"))
    parser.add_argument("--keep-vm", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    repo_root = Path(__file__).resolve().parents[2]
    safe_root = (repo_root / "build/ci").resolve()
    work_root = (repo_root / args.work_root).resolve() if not args.work_root.is_absolute() else args.work_root.resolve()
    try:
        work_root.relative_to(safe_root)
    except ValueError:
        print(f"[err] VMware scratch path must stay under {safe_root}: {work_root}", file=sys.stderr)
        return 2

    vmrun = Path(os.path.abspath(args.vmrun))
    vdiskmanager = Path(os.path.abspath(args.vdiskmanager))
    vmcli = Path(os.path.abspath(args.vmcli))
    if not all(p.is_file() for p in (vmrun, vdiskmanager, vmcli)):
        print("[err] VMware executable (vmrun/vmware-vdiskmanager/vmcli) is missing", file=sys.stderr)
        return 2

    run_id = uuid.uuid4().hex[:12]
    run_root = work_root / run_id
    run_root.mkdir(parents=True, exist_ok=False)
    pipe_name = f"capyos-s3-{run_id}" if os.name == "nt" else f"/tmp/capyos-s3-{run_id}.sock"
    target_descriptor = run_root / "target.vmdk"
    vmx = run_root / "CapyOS-ACPI-S3.vmx"
    boot1_log = safe_root / f"smoke_x64_vmware_acpi_s3_{run_id}.boot1.log"
    boot1_resume_log = safe_root / f"smoke_x64_vmware_acpi_s3_{run_id}.boot1-resume.log"
    boot2_log = safe_root / f"smoke_x64_vmware_acpi_s3_{run_id}.boot2.log"
    host_log = safe_root / f"smoke_x64_vmware_acpi_s3_{run_id}.host.log"
    boot1_log.parent.mkdir(parents=True, exist_ok=True)
    success = False

    try:
        run_build_if_requested(repo_root, args.build)
        bootx64, kernel, manifest = validate_installed_disk_artifacts(
            repo_root, artifact_dir=args.artifact_dir
        )
        target_extent = create_vmdk(vdiskmanager, target_descriptor, args.disk_size)
        extent_mib = exact_extent_size_mib(target_extent)
        provision_disk(
            repo_root=repo_root,
            disk_path=target_extent,
            disk_size=f"{extent_mib}M",
            bootx64=bootx64,
            kernel=kernel,
            manifest=manifest,
            keyboard_layout=args.keyboard_layout,
            language=args.language,
            volume_key=args.volume_key,
        )
        write_vmx(
            vmx,
            render_s3_vmx(
                display_name=f"CapyOS ACPI S3 {run_id}",
                target_descriptor=target_descriptor,
                pipe_name=pipe_name,
            ),
        )

        # Boot 1: first-boot setup -> power-status -> pre-S3 file -> suspend/resume -> post-resume file -> poweroff
        console1 = VmwareConsole(
            vmrun, vmx, pipe_name, boot1_log,
            secrets=(args.password, args.volume_key), verbose=args.verbose,
        )
        resumed_console: WindowsPipeConsole | None = None
        console1.start()
        try:
            maybe_run_first_boot_setup(
                session=console1,
                timeout=args.step_timeout,
                user=args.user,
                password=args.password,
                keyboard_layout=args.keyboard_layout,
                volume_key=args.volume_key,
            )
            mode = login(
                session=console1,
                timeout=args.step_timeout,
                user=args.user,
                password=args.password,
                allow_desktop=True,
            )
            ensure_shell_after_login(session=console1, timeout=args.step_timeout, mode=mode)

            if args.mode == "acpi-s3":
                run_cmd(console1, "power-status", args.step_timeout, expect="Suspend S3: ready")
                run_cmd(console1, "power-status", args.step_timeout, expect="resumes=0")
            else:
                run_cmd(console1, "power-status", args.step_timeout, expect="ACPI: XSDT validated")
            run_open_write(console1, "/tmp/s3_before.txt", ["s3-before-sleep"], args.step_timeout)

            if args.mode == "acpi-s3":
                mark = console1.marker()
                console1.send_line("power-suspend")
                _trigger_vmware_wake(
                    console=console1,
                    vmrun=vmrun,
                    vmcli=vmcli,
                    vmx=vmx,
                    host_log=host_log,
                    mark=mark,
                    timeout=args.step_timeout,
                )
                console1.wait_for(">~> ", timeout=args.step_timeout, start_at=mark)
                print("[ok] VMware guest resumed from ACPI S3 without reboot", flush=True)
                run_cmd(console1, "power-status", args.step_timeout, expect="resumes=1")
                active_console = console1
            else:
                resumed_console = _host_suspend_and_resume(
                    console=console1,
                    pipe_name=pipe_name,
                    vmrun=vmrun,
                    vmx=vmx,
                    host_log=host_log,
                    resume_log=boot1_resume_log,
                    password=args.password,
                    volume_key=args.volume_key,
                    verbose=args.verbose,
                    timeout=args.step_timeout,
                )
                active_console = resumed_console
                run_cmd(active_console, "power-status", args.step_timeout, expect="ACPI: XSDT validated")

            run_cmd(active_console, "print-file /tmp/s3_before.txt", args.step_timeout, expect="s3-before-sleep")
            run_open_write(active_console, "/tmp/s3_after.txt", ["s3-after-resume"], args.step_timeout)
            trigger_poweroff(active_console, args.step_timeout)
        finally:
            if resumed_console is not None:
                resumed_console.disconnect()
            console1.stop()

        # Boot 2: cold boot verifies post-resume AHCI write persisted cleanly
        console2 = VmwareConsole(
            vmrun, vmx, pipe_name, boot2_log,
            secrets=(args.password, args.volume_key), verbose=args.verbose,
        )
        console2.start()
        try:
            mk2 = console2.marker()
            console2.wait_for_any(["Usuario:", "User:"], timeout=args.step_timeout * 2, start_at=mk2)
            mode2 = login(
                session=console2,
                timeout=args.step_timeout,
                user=args.user,
                password=args.password,
                allow_desktop=True,
            )
            ensure_shell_after_login(session=console2, timeout=args.step_timeout, mode=mode2)
            run_cmd(console2, "print-file /tmp/s3_after.txt", args.step_timeout, expect="s3-after-resume")
            trigger_poweroff(console2, args.step_timeout)
        finally:
            console2.stop()

        success = True
        label = "ACPI S3" if args.mode == "acpi-s3" else "host-suspend"
        print(f"[ok] VMware {label} suspend/resume + post-resume AHCI persistence passed.")
        return 0
    except BaseException as exc:
        print(f"[err] VMware S3 smoke failed: {type(exc).__name__}: {exc}", file=sys.stderr)
        print_log_tail(boot1_log)
        print_log_tail(boot2_log)
        vmware_log = run_root / "vmware.log"
        if vmware_log.is_file():
            public_vmware_log = safe_root / f"smoke_x64_vmware_acpi_s3_{run_id}.vmware.log"
            shutil.copy2(vmware_log, public_vmware_log)
            print(f"[info] preserved VMware log at {public_vmware_log}", file=sys.stderr)
        print(f"[info] preserving VMware scratch evidence: {run_root}", file=sys.stderr)
        return 1
    finally:
        if success and not args.keep_vm:
            shutil.rmtree(run_root, ignore_errors=False)


if __name__ == "__main__":
    raise SystemExit(main())
