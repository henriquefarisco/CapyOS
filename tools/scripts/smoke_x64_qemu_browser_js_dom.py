#!/usr/bin/env python3
"""CapyOS x64 QEMU smoke for Etapa 12 sandboxed JS + DOM bridge gate."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from smoke_x64_common import (  # noqa: E402
    boot_with_session,
    cleanup_file,
    create_runtime_ovmf_vars,
    print_log_tail,
    provision_disk,
    resolve_ovmf_or_raise,
    resolve_qemu_binary,
    validate_installed_disk_artifacts,
)

READY_MARKER = "[smoke] browser-js-dom ready"
MEDIA_MARKER = "[smoke] browser-media ready"
FAILURE_MARKERS = (
    "panic:",
    "PANIC:",
    "[user_init] capyjs_smoke spawn returned without entering Ring 3.",
    "capyjs_smoke: mutable DOM case failed",
    "capyjs_smoke: document.title mutation failed",
    "capyjs_smoke: display list missing mutated DOM text",
    "capyjs_smoke: loop budget check failed",
    "capyjs_smoke: hostile JS sandbox check failed",
    "capyjs_smoke: capability check failed",
    "capyjs_smoke: ABI fail-closed check failed",
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf", default=None)
    parser.add_argument("--memory", type=int, default=512)
    parser.add_argument("--timeout", type=float, default=180.0)
    parser.add_argument("--log", default="build/ci/smoke_x64_qemu_browser_js_dom.log")
    parser.add_argument(
        "--debugcon-log",
        default="build/ci/smoke_x64_qemu_browser_js_dom.debugcon.log",
    )
    parser.add_argument("--disk", default="build/ci/smoke_x64_qemu_browser_js_dom.img")
    parser.add_argument("--disk-size", default="2G")
    parser.add_argument("--storage-bus", choices=("sata", "nvme"), default="sata")
    parser.add_argument("--keep-disk", action="store_true")
    parser.add_argument("--volume-key", default="CAPYOS-SMOKE-KEY-2026-0001")
    parser.add_argument("--keyboard-layout", default="us")
    parser.add_argument("--language", default="en")
    parser.add_argument("--verbose", action="store_true")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    log_path = (REPO_ROOT / args.log).resolve()
    debugcon_log = (REPO_ROOT / args.debugcon_log).resolve()
    disk_path = (REPO_ROOT / args.disk).resolve()
    for target in (log_path, debugcon_log, disk_path):
        target.parent.mkdir(parents=True, exist_ok=True)
    debugcon_log.write_bytes(b"")

    try:
        qemu_bin = resolve_qemu_binary(args.qemu)
        ovmf_code, ovmf_vars_template = resolve_ovmf_or_raise(args.ovmf)
        bootx64, kernel, manifest = validate_installed_disk_artifacts(REPO_ROOT)
    except FileNotFoundError as exc:
        print(f"[err] {exc}", file=sys.stderr)
        return 2

    provision_disk(
        repo_root=REPO_ROOT,
        disk_path=disk_path,
        disk_size=args.disk_size,
        bootx64=bootx64,
        kernel=kernel,
        manifest=manifest,
        keyboard_layout=args.keyboard_layout,
        language=args.language,
        volume_key=args.volume_key,
    )
    ovmf_vars_runtime = create_runtime_ovmf_vars(log_path, ovmf_vars_template)
    session = boot_with_session(
        qemu_bin=qemu_bin,
        ovmf_code=ovmf_code,
        ovmf_vars_runtime=ovmf_vars_runtime,
        disk_path=disk_path,
        log_path=log_path,
        debugcon_log=debugcon_log,
        memory_mb=args.memory,
        storage_bus=args.storage_bus,
        verbose=args.verbose,
        networking=False,
    )

    rc = 1
    try:
        print(f"[info] waiting for browser-media + browser-js-dom ready (<= {args.timeout:.0f}s)")
        session.wait_for(MEDIA_MARKER, timeout=args.timeout)
        session.wait_for(READY_MARKER, timeout=args.timeout)
        captured = session.text()
        if debugcon_log.exists():
            captured += "\n" + debugcon_log.read_text(encoding="utf-8", errors="replace")
        for marker in FAILURE_MARKERS:
            if marker in captured:
                raise RuntimeError(f"failure marker present: {marker!r}")
        print(f"[ok]   + {MEDIA_MARKER!r}")
        print(f"[ok]   + {READY_MARKER!r}")
        print("[ok] qemu-browser-js-dom smoke passed")
        rc = 0
    except (TimeoutError, RuntimeError) as exc:
        print(f"[err] qemu-browser-js-dom smoke failed: {exc}", file=sys.stderr)
        print_log_tail(log_path)
        print_log_tail(debugcon_log)
    finally:
        session.stop()
        cleanup_file(ovmf_vars_runtime)
        if not args.keep_disk:
            cleanup_file(disk_path)
    return rc


if __name__ == "__main__":
    sys.exit(main())
