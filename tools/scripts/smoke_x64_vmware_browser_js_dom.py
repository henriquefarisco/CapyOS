#!/usr/bin/env python3
"""Live VMware Workstation Etapa 12 sandboxed JS + DOM bridge gate."""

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
from smoke_x64_vmware_acpi_s3 import render_s3_vmx
from smoke_x64_vmware_installer import (
    VmwareConsole,
    _default_vmware_bin,
    create_vmdk,
    write_vmx,
)
from smoke_x64_vmware_installer_contract import exact_extent_size_mib

READY_MARKER = "[smoke] browser-js-dom ready"
MEDIA_MARKER = "[smoke] browser-media ready"
FAILURE_MARKERS = (
    "panic:",
    "PANIC:",
    "[user_init] capyjs_smoke spawn returned without entering Ring 3.",
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vmrun", type=Path, default=_default_vmware_bin("vmrun"))
    parser.add_argument(
        "--vdiskmanager",
        type=Path,
        default=_default_vmware_bin("vmware-vdiskmanager"),
    )
    parser.add_argument(
        "--work-root", type=Path, default=Path("build/ci/vmware-browser-js-dom")
    )
    parser.add_argument("--disk-size", default="2GB")
    parser.add_argument("--step-timeout", type=float, default=120.0)
    parser.add_argument("--build", action="store_true")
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
        f"capyos-jsdom-{run_id}"
        if os.name == "nt"
        else f"/tmp/capyos-jsdom-{run_id}.sock"
    )
    target_descriptor = run_root / "target.vmdk"
    vmx = run_root / "CapyOS-JS-DOM.vmx"
    boot_log = safe_root / f"smoke_x64_vmware_browser_js_dom_{run_id}.boot.log"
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
                display_name=f"CapyOS JS DOM {run_id}",
                target_descriptor=target_descriptor,
                pipe_name=pipe_name,
            ),
        )

        console = VmwareConsole(
            vmrun,
            vmx,
            pipe_name,
            boot_log,
            secrets=(args.volume_key,),
            verbose=args.verbose,
        )
        console.start()
        try:
            console.wait_for(READY_MARKER, timeout=args.step_timeout)
            captured = console.text()
            for marker in FAILURE_MARKERS:
                if marker in captured:
                    raise RuntimeError(f"failure marker detected: {marker}")
            if MEDIA_MARKER not in captured:
                raise RuntimeError(f"missing media marker: {MEDIA_MARKER!r}")
        finally:
            console.stop()

        success = True
        print(f"[ok]   + {MEDIA_MARKER!r}")
        print(f"[ok]   + {READY_MARKER!r}")
        print("[ok] vmware-browser-js-dom smoke passed.")
        return 0
    except BaseException as exc:
        print(
            f"[err] VMware browser-js-dom smoke failed: {type(exc).__name__}: {exc}",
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
