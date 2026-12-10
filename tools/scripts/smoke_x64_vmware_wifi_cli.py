#!/usr/bin/env python3
"""Live VMware Workstation WiFi fail-closed + NAT DHCP CLI gate."""

from __future__ import annotations

import argparse
import os
import shutil
import sys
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
    trigger_poweroff,
)
from smoke_x64_vmware_acpi_s3 import render_s3_vmx
from smoke_x64_vmware_installer import (
    VmwareConsole,
    _default_vmware_bin,
    create_vmdk,
    write_vmx,
)
from smoke_x64_vmware_installer_contract import exact_extent_size_mib


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vmrun", type=Path, default=_default_vmware_bin("vmrun"))
    parser.add_argument(
        "--vdiskmanager",
        type=Path,
        default=_default_vmware_bin("vmware-vdiskmanager"),
    )
    parser.add_argument(
        "--work-root", type=Path, default=Path("build/ci/vmware-wifi-cli")
    )
    parser.add_argument("--disk-size", default="2GB")
    parser.add_argument("--step-timeout", type=float, default=120.0)
    parser.add_argument("--build", action="store_true")
    parser.add_argument("--user", default="admin")
    parser.add_argument("--password", default="admin")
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
    work_root = (
        (repo_root / args.work_root).resolve()
        if not args.work_root.is_absolute()
        else args.work_root.resolve()
    )
    try:
        work_root.relative_to(safe_root)
    except ValueError:
        print(
            f"[err] VMware scratch path must stay under {safe_root}: {work_root}",
            file=sys.stderr,
        )
        return 2

    vmrun = Path(os.path.abspath(args.vmrun))
    vdiskmanager = Path(os.path.abspath(args.vdiskmanager))
    if not vmrun.is_file() or not vdiskmanager.is_file():
        print("[err] VMware executable is missing", file=sys.stderr)
        return 2

    run_id = uuid.uuid4().hex[:12]
    run_root = work_root / run_id
    run_root.mkdir(parents=True, exist_ok=False)
    pipe_name = (
        f"capyos-wifi-{run_id}"
        if os.name == "nt"
        else f"/tmp/capyos-wifi-{run_id}.sock"
    )
    target_descriptor = run_root / "target.vmdk"
    vmx = run_root / "CapyOS-WiFi-CLI.vmx"
    boot_log = safe_root / f"smoke_x64_vmware_wifi_cli_{run_id}.boot.log"
    boot_log.parent.mkdir(parents=True, exist_ok=True)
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
                display_name=f"CapyOS WiFi CLI {run_id}",
                target_descriptor=target_descriptor,
                pipe_name=pipe_name,
            ),
        )

        console = VmwareConsole(
            vmrun,
            vmx,
            pipe_name,
            boot_log,
            secrets=(args.password, args.volume_key),
            verbose=args.verbose,
        )
        console.start()
        try:
            maybe_run_first_boot_setup(
                session=console,
                timeout=args.step_timeout,
                user=args.user,
                password=args.password,
                keyboard_layout=args.keyboard_layout,
                volume_key=args.volume_key,
            )
            mode = login(
                session=console,
                timeout=args.step_timeout,
                user=args.user,
                password=args.password,
                allow_desktop=True,
            )
            ensure_shell_after_login(
                session=console, timeout=args.step_timeout, mode=mode
            )

            run_cmd(
                console,
                "wifi-status",
                args.step_timeout,
                expect="WiFi adapter: unavailable",
            )
            run_cmd(
                console,
                "wifi-scan",
                args.step_timeout,
                expect="WiFi adapter unavailable.",
            )
            run_cmd(
                console,
                "net-status",
                args.step_timeout,
                expect="192.168.187.",
            )
            trigger_poweroff(console, args.step_timeout)
        finally:
            console.stop()

        success = True
        print("[ok] VMware WiFi CLI fail-closed + NAT DHCP roundtrip passed.")
        return 0
    except BaseException as exc:
        print(
            f"[err] VMware WiFi CLI smoke failed: {type(exc).__name__}: {exc}",
            file=sys.stderr,
        )
        print_log_tail(boot_log)
        print(f"[info] preserving VMware scratch evidence: {run_root}", file=sys.stderr)
        return 1
    finally:
        if success and not args.keep_vm:
            shutil.rmtree(run_root, ignore_errors=False)


if __name__ == "__main__":
    raise SystemExit(main())
