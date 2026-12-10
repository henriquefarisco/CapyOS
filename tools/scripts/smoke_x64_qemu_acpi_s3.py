#!/usr/bin/env python3
"""Live QEMU/OVMF ACPI S3 Suspend-to-RAM and Resume smoke test."""

from __future__ import annotations

import argparse
import json
import socket
import sys
import time
from pathlib import Path

from smoke_x64_common import (
    boot_with_session,
    cleanup_file,
    create_runtime_ovmf_vars,
    print_log_tail,
    provision_disk,
    resolve_ovmf_or_raise,
    resolve_qemu_binary,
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
from smoke_x64_session import choose_free_port


class QmpClient:
    """Minimal line-delimited JSON QMP client for SUSPEND / system_wakeup."""

    def __init__(self, host: str, port: int, timeout: float = 20.0) -> None:
        deadline = time.monotonic() + timeout
        sock: socket.socket | None = None
        while time.monotonic() < deadline:
            try:
                sock = socket.create_connection((host, port), timeout=2.0)
                break
            except OSError:
                time.sleep(0.1)
        if sock is None:
            raise RuntimeError(f"failed to connect to QMP on {host}:{port}")
        self.sock = sock
        self.sock.settimeout(0.5)
        self._buf = ""
        self._events: list[dict] = []
        greeting = self._read_until_message(timeout=10.0)
        if "QMP" not in greeting:
            raise RuntimeError(f"unexpected QMP greeting: {greeting!r}")
        self.execute("qmp_capabilities")

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass

    def _read_until_message(self, timeout: float) -> dict:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if "\n" in self._buf:
                line, self._buf = self._buf.split("\n", 1)
                line = line.strip()
                if line:
                    return json.loads(line)
            try:
                chunk = self.sock.recv(4096)
                if not chunk:
                    raise RuntimeError("QMP socket closed unexpectedly")
                self._buf += chunk.decode("utf-8", errors="replace")
            except TimeoutError:
                continue
        raise TimeoutError("timeout waiting for QMP message")

    def execute(self, command: str) -> dict:
        payload = json.dumps({"execute": command}).encode("utf-8") + b"\n"
        self.sock.sendall(payload)
        while True:
            msg = self._read_until_message(timeout=15.0)
            if "return" in msg:
                return msg
            if "error" in msg:
                raise RuntimeError(f"QMP error executing {command}: {msg}")
            if "event" in msg:
                self._events.append(msg)

    def wait_event(self, event_name: str, timeout: float = 30.0) -> dict:
        for idx, msg in enumerate(self._events):
            if msg.get("event") == event_name:
                return self._events.pop(idx)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            remaining = max(0.5, deadline - time.monotonic())
            msg = self._read_until_message(timeout=remaining)
            if msg.get("event") == event_name:
                return msg
            if "event" in msg:
                self._events.append(msg)
        raise TimeoutError(f"timeout waiting for QMP event {event_name!r}")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="CAPYOS x64 live QEMU/OVMF ACPI S3 suspend/resume smoke test"
    )
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf", default=None)
    parser.add_argument("--memory", type=int, default=1024)
    parser.add_argument("--step-timeout", type=float, default=60.0)
    parser.add_argument("--build", action="store_true")
    parser.add_argument("--log", default="build/ci/smoke_x64_qemu_acpi_s3.log")
    parser.add_argument("--disk", default="build/ci/smoke_x64_qemu_acpi_s3.img")
    parser.add_argument("--disk-size", default="2G")
    parser.add_argument("--keep-disk", action="store_true")
    parser.add_argument("--user", default="admin")
    parser.add_argument("--password", default="admin")
    parser.add_argument("--keyboard-layout", default="us")
    parser.add_argument("--language", default="en")
    parser.add_argument("--volume-key", default="CAPYOS-SMOKE-KEY-2026-0001")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--artifact-dir", type=Path, default=Path("build"))
    return parser.parse_args()


def main() -> int:
    parsed = parse_args()
    repo_root = Path(__file__).resolve().parents[2]
    log_base = (repo_root / parsed.log).resolve()
    disk_path = (repo_root / parsed.disk).resolve()
    boot1_log = log_base.with_name(log_base.stem + ".boot1" + log_base.suffix)
    boot2_log = log_base.with_name(log_base.stem + ".boot2" + log_base.suffix)
    boot1_dbg = log_base.with_name(log_base.stem + ".boot1.debugcon.log")
    boot2_dbg = log_base.with_name(log_base.stem + ".boot2.debugcon.log")

    qemu_bin = resolve_qemu_binary(parsed.qemu)
    ovmf_code, ovmf_vars_template = resolve_ovmf_or_raise(parsed.ovmf)
    ovmf_vars_runtime: Path | None = None

    try:
        run_build_if_requested(repo_root, parsed.build)
        bootx64, kernel, manifest = validate_installed_disk_artifacts(
            repo_root, artifact_dir=parsed.artifact_dir
        )
        provision_disk(
            repo_root=repo_root,
            disk_path=disk_path,
            disk_size=parsed.disk_size,
            bootx64=bootx64,
            kernel=kernel,
            manifest=manifest,
            keyboard_layout=parsed.keyboard_layout,
            language=parsed.language,
            volume_key=parsed.volume_key,
        )
        ovmf_vars_runtime = create_runtime_ovmf_vars(log_base, ovmf_vars_template)

        # Boot 1: setup -> write pre-S3 file -> power-suspend -> QMP SUSPEND ->
        # QMP system_wakeup -> QMP WAKEUP -> resume in same session ->
        # verify pre-S3 file -> write post-S3 file -> poweroff.
        qmp_port = choose_free_port()
        session = boot_with_session(
            qemu_bin=qemu_bin,
            ovmf_code=ovmf_code,
            ovmf_vars_runtime=ovmf_vars_runtime,
            disk_path=disk_path,
            log_path=boot1_log,
            debugcon_log=boot1_dbg,
            memory_mb=parsed.memory,
            storage_bus="sata",
            verbose=parsed.verbose,
            qmp_port=qmp_port,
            enable_s3=True,
        )
        qmp: QmpClient | None = None
        try:
            qmp = QmpClient("127.0.0.1", qmp_port)
            maybe_run_first_boot_setup(
                session=session,
                timeout=parsed.step_timeout,
                user=parsed.user,
                password=parsed.password,
                keyboard_layout=parsed.keyboard_layout,
            )
            mode = login(
                session=session,
                timeout=parsed.step_timeout,
                user=parsed.user,
                password=parsed.password,
                allow_desktop=True,
            )
            ensure_shell_after_login(
                session=session,
                timeout=parsed.step_timeout,
                mode=mode,
            )

            run_cmd(session, "power-status", parsed.step_timeout,
                    expect="Suspend S3: ready")
            run_cmd(session, "power-status", parsed.step_timeout,
                    expect="resumes=0")
            run_open_write(session, "/tmp/s3_before.txt", ["s3-before-sleep"],
                           parsed.step_timeout)

            mark = session.marker()
            session.send_line("power-suspend")
            qmp.wait_event("SUSPEND", timeout=30.0)
            print("[ok] QMP observed SUSPEND event", flush=True)
            time.sleep(0.5)
            qmp.execute("system_wakeup")
            qmp.wait_event("WAKEUP", timeout=30.0)
            print("[ok] QMP observed WAKEUP event", flush=True)

            session.wait_for("[ok] Resumed from ACPI S3 (resumes=1)",
                             timeout=parsed.step_timeout, start_at=mark)
            session.wait_for(">~> ", timeout=parsed.step_timeout, start_at=mark)
            print("[ok] guest resumed to interactive shell without reboot",
                  flush=True)

            run_cmd(session, "power-status", parsed.step_timeout,
                    expect="resumes=1")
            run_cmd(session, "print-file /tmp/s3_before.txt",
                    parsed.step_timeout, expect="s3-before-sleep")
            run_open_write(session, "/tmp/s3_after.txt", ["s3-after-resume"],
                           parsed.step_timeout)
            trigger_poweroff(session, parsed.step_timeout)
        finally:
            if qmp is not None:
                qmp.close()
            session.stop()

        # Boot 2: cold reboot verifies AHCI write persisted cleanly after S3 resume.
        session2 = boot_with_session(
            qemu_bin=qemu_bin,
            ovmf_code=ovmf_code,
            ovmf_vars_runtime=ovmf_vars_runtime,
            disk_path=disk_path,
            log_path=boot2_log,
            debugcon_log=boot2_dbg,
            memory_mb=parsed.memory,
            storage_bus="sata",
            verbose=parsed.verbose,
        )
        try:
            mk = session2.marker()
            session2.wait_for_any(["Usuario:", "User:"],
                                  timeout=parsed.step_timeout * 4, start_at=mk)
            mode2 = login(
                session=session2,
                timeout=parsed.step_timeout,
                user=parsed.user,
                password=parsed.password,
                allow_desktop=True,
            )
            ensure_shell_after_login(
                session=session2,
                timeout=parsed.step_timeout,
                mode=mode2,
            )
            run_cmd(session2, "print-file /tmp/s3_after.txt",
                    parsed.step_timeout, expect="s3-after-resume")
            trigger_poweroff(session2, parsed.step_timeout)
        finally:
            session2.stop()

        print("[ok] smoke x64 ACPI S3 suspend/resume + post-resume AHCI persistence passed.")
        return 0
    except Exception as exc:
        print(f"[err] S3 smoke failed: {exc}", file=sys.stderr)
        print_log_tail(boot1_log)
        print_log_tail(boot2_log)
        return 1
    finally:
        cleanup_file(ovmf_vars_runtime)
        if not parsed.keep_disk:
            cleanup_file(disk_path)


if __name__ == "__main__":
    raise SystemExit(main())
