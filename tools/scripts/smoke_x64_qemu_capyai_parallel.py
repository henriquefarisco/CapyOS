#!/usr/bin/env python3
"""Verify the full 149-entry FunctionGemma delivery over isolated HTTPS."""

from __future__ import annotations

import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from smoke_x64_qemu_parallel_install import (
    GUEST_HOST, ROOT, certificate, qemu_wrapper,
)
from smoke_x64_qemu_usb_hid import qmp_execute

BUILD = Path("build/ci/capyai-parallel")
PART_COUNT = 149
RESUME_AT = 96 * 1024 + 13
PACKAGES = (
    "org.capyos.ai.assistant", "org.capyos.agent.core",
    "org.capyos.browser.text", "org.capyos.lang.runtime",
)
PACKAGE_PATHS = tuple(f"/package-{i}.bin" for i in range(len(PACKAGES)))
ROUNDS = 4
ENTRY = re.compile(r'\{"([^"]+)", (\d+)u, "[0-9a-f]{64}"\}')
LIVE_RATE = re.compile(r"Rate: [1-9]\d* (?:KiB|B)/s\s+ETA: \d")


def sample_bytes(index: int, size: int) -> bytes:
    pattern = bytes((index + i) % 256 for i in range(256))
    return (pattern * ((size + 255) // 256))[:size]


def make_catalog(original: Path, output: Path) -> dict[str, bytes]:
    text = original.read_text()
    identity = hashlib.sha256(b"CapyOS FunctionGemma HTTPS smoke fixture v1").hexdigest()
    text = re.sub(r'(#define CAPY_FG_CATALOG_ID )"[^"]+"', rf'\1"{identity}"', text)
    text = re.sub(r'(#define CAPY_FG_CATALOG_DIR )"[^"]+"', rf'\1"fg-qa-{identity[:16]}"', text)
    remote: dict[str, bytes] = {}
    count = 0

    def replace(entry: re.Match) -> str:
        nonlocal count
        path, length = entry.groups()
        index = count
        count += 1
        if path.startswith("selector-full-v2/"):
            # Exercise the real embedded selector bytes and their canonical hashes.
            return entry[0]
        size = (128 * 1024 + 3 if index == 0 else
                int(length) if index == 1 else 512 * 1024 if index < 4 else 72 * 1024 + 13 + index)
        data = sample_bytes(index, size)
        remote["/" + path.replace("/", "-")] = data
        return f'{{"{path}", {size}u, "{hashlib.sha256(data).hexdigest()}"}}'

    text = ENTRY.sub(replace, text)
    if count != PART_COUNT or len(remote) != PART_COUNT - 2:
        raise RuntimeError(f"unexpected FunctionGemma catalog: {count} parts, {len(remote)} remote")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(text)
    return remote


class ModelFixture(ThreadingHTTPServer):
    def __init__(self, tls, remote: dict[str, bytes], host: str):
        super().__init__(("127.0.0.1" if host == GUEST_HOST else host, 0), ModelHandler)
        self.host = host
        self.tls = tls
        self.remote = remote
        self.condition = threading.Condition()
        self.active = 0
        self.peak = 0
        self.requests: dict[str, int] = {}
        self.resumes: list[tuple[str, int]] = []
        self.first_batch = set(list(remote)[:ROUNDS])
        self.cut = next(iter(remote))
        self.packages = {path: sample_bytes(i, 512 * 1024) for i, path in enumerate(PACKAGE_PATHS)}
        self.package_requests: set[str] = set()

    def get_request(self):
        connection, address = super().get_request()
        return self.tls.wrap_socket(connection, server_side=True, do_handshake_on_connect=False), address

    @property
    def origin(self):
        return f"https://{self.host}:{self.server_port}"


class ModelHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle(self):
        try:
            self.connection.do_handshake()
        except ssl.SSLError as exc:
            print(f"[fixture] TLS handshake failed: {exc.reason or exc}", flush=True)
            return
        super().handle()

    def do_GET(self):
        server: ModelFixture = self.server
        if self.path in server.packages:
            with server.condition:
                server.package_requests.add(self.path)
                server.condition.notify_all()
                ready = server.condition.wait_for(lambda: len(server.package_requests) == ROUNDS, timeout=12)
            if not ready:
                self.send_error(503)
                return
            payload = server.packages[self.path]
            self.send_response(200)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.paced_write(payload)
            return
        data = server.remote.get(self.path)
        if data is None:
            self.send_error(404)
            return
        start = 0
        header = self.headers.get("Range")
        if header:
            parsed = re.fullmatch(r"bytes=(\d+)-", header)
            if not parsed or int(parsed[1]) >= len(data):
                self.send_error(416)
                return
            start = int(parsed[1])

        with server.condition:
            server.active += 1
            server.peak = max(server.active, server.peak)
            first = self.path not in server.requests
            server.requests[self.path] = server.requests.get(self.path, 0) + 1
            if header:
                server.resumes.append((self.path, start))
            server.condition.notify_all()
        try:
            if first and self.path in server.first_batch:
                with server.condition:
                    overlapping = server.condition.wait_for(
                        lambda: server.first_batch <= server.requests.keys(), timeout=12
                    )
                if not overlapping:
                    self.send_error(503)
                    return
            self.send_response(206 if start else 200)
            self.send_header("Content-Length", str(len(data) - start))
            if start:
                self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
            self.end_headers()
            if self.path == server.cut and first:
                self.wfile.write(data[:RESUME_AT])
                self.wfile.flush()
                self.connection.shutdown(socket.SHUT_WR)
                self.close_connection = True
            else:
                if self.path in server.first_batch:
                    self.paced_write(data[start:])
                else:
                    self.wfile.write(data[start:])
        finally:
            with server.condition:
                server.active -= 1

    def paced_write(self, payload: bytes) -> None:
        # Keep the first requests observable long enough for ETA sampling
        # and screen capture on the slower hypervisor.
        for at in range(0, len(payload), 32768):
            self.wfile.write(payload[at:at + 32768])
            time.sleep(0.15)

    def log_message(self, fmt, *args):
        if self.path == self.server.cut or self.path in self.server.packages:
            print(f"[fixture] {fmt % args}", flush=True)


def trust_headers(fixture: ModelFixture, cert: bytes, generated: Path) -> None:
    hex_rows = "\n".join(
        "    " + ", ".join(f"0x{value:02x}" for value in cert[offset:offset + 16]) + ","
        for offset in range(0, len(cert), 16)
    )

    def decl(name: str) -> str:
        return f"static const unsigned char {name}[] = {{\n{hex_rows}\n}};\n"

    (generated / "functiongemma_fixture_tls.h").write_text(decl("functiongemma_fixture_ca"))
    index = "".join(
        f"name={name}\nversion=99.0.0\ninstall_root=/var/capypkg/{name}\n"
        f"payload_url={fixture.origin}{path}\npayload_size={len(fixture.packages[path])}\n"
        f"payload_sha256={hashlib.sha256(fixture.packages[path]).hexdigest()}\n---\n"
        for name, path in zip(PACKAGES, PACKAGE_PATHS)
    )
    (generated / "parallel_install_fixture.h").write_text(
        "#ifdef CAPYOS_PARALLEL_INSTALL_INDEX\n"
        f"static const char parallel_install_index_url[] = {json.dumps(fixture.origin + '/index')};\n"
        f"static const char parallel_install_index[] = {json.dumps(index)};\n"
        "#else\n" + decl("parallel_install_ca") + "#endif\n"
    )


def capture_qemu_panel(qmp: Path, run_dir: Path, stop: threading.Event) -> None:
    # QEMU writes debugcon directly. The serial harness buffers its own log.
    log = run_dir / "parallel.boot1.debugcon.log"
    for tag, heading in (("packages", "Installing modules"), ("model", "FunctionGemma")):
        while not stop.wait(0.10):
            if not qmp.exists() or not log.exists():
                continue
            _, seen, view = log.read_text(encoding="latin-1").rpartition(f"\n{heading}\n")
            if not seen or "Workers: 4/4" not in view or not LIVE_RATE.search(view):
                continue
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(4)
                client.connect(str(qmp))
                with client.makefile("rwb") as stream:
                    if "QMP" not in json.loads(stream.readline(65537)):
                        raise RuntimeError("invalid QMP greeting")
                    qmp_execute(stream, "qmp_capabilities")
                    path = run_dir / f"download-{tag}.ppm"
                    previous = None
                    # Avoid sampling while a set of dirty rectangles is being painted.
                    for _ in range(10):
                        qmp_execute(stream, "screendump", {"filename": str(path)})
                        current = path.read_bytes()
                        if current == previous:
                            break
                        previous = current
                        time.sleep(0.02)
                    else:
                        path.unlink()
                        raise RuntimeError(f"unstable QEMU framebuffer during {tag} capture")
            break


def exercise(fixture: ModelFixture, build: Path, qemu: Path | None, qmp: Path) -> None:
    iso = build / "CapyOS-Installer.UEFI.iso"
    env = os.environ.copy()
    env.pop("MAKEFLAGS", None)
    flags = "-DCAPYOS_FUNCTIONGEMMA_PARALLEL_SMOKE -DCAPYOS_PARALLEL_INSTALL_SMOKE"
    make = [
        "make", "-j8", f"BUILD={build}", f"ISO_DIR_EFI={build / 'iso-root'}", f"ISO_IMG_EFI={iso}",
        f"EXTRA_CFLAGS64={flags}", "CAPYOS_CAPYPKG_DOWNLOAD_WORKERS=4",
        f"CAPYAI_FG_BUNDLE_BASE={fixture.origin}/",
    ]
    with (ROOT / build / "build.log").open("w") as log:
        for target in ("all64", "iso-uefi"):
            result = subprocess.run([*make, target], cwd=ROOT, env=env,
                                    stdout=log, stderr=subprocess.STDOUT, timeout=600)
            if result.returncode:
                raise RuntimeError(f"{target} failed; see {build / 'build.log'}")
    with (ROOT / iso).open("rb") as artifact:
        print(f"[info] fixture ISO SHA-256 {hashlib.file_digest(artifact, 'sha256').hexdigest()}", flush=True)
    run_dir = build / f"run-{fixture.server_port}"
    common = ["--iso", str(iso), "--module-profile", "full", "--require-module-install",
              "--modules-index-url", fixture.origin + "/index", "--step-timeout", "90"]
    if qemu is not None:
        harness = ["tools/scripts/smoke_x64_iso_install.py", "--qemu", str(qemu),
                   "--disk", str(run_dir / "disk.img"), "--log", str(run_dir / "parallel.log")]
    else:
        harness = ["tools/scripts/smoke_x64_vmware_installer.py", "--network", "hostonly",
                   "--capture-download-ui", "--work-root", str(run_dir / "vm"),
                   "--evidence", str(run_dir / "evidence.manifest")]
    stop = threading.Event()
    capture = threading.Thread(target=capture_qemu_panel, args=(qmp, ROOT / run_dir, stop)) if qemu else None
    if capture:
        capture.start()
    try:
        subprocess.run([sys.executable, *harness, *common], cwd=ROOT, check=True, timeout=650)
    finally:
        stop.set()
        if capture:
            capture.join()
    suffix = "ppm" if qemu else "png"
    for tag in ("packages", "model"):
        path = ROOT / run_dir / f"download-{tag}.{suffix}"
        if not path.is_file() or path.stat().st_size < 1024:
            raise RuntimeError(f"missing framebuffer capture: {path}")
    first_boot = run_dir / "parallel.boot1.log"
    if qemu is None:
        first_boot = next((ROOT / run_dir).glob("smoke_x64_vmware_installer_*.boot1.log"))
    evidence = (ROOT / first_boot).read_text(encoding="latin-1")
    package_view, model_view = re.split(r"(?m)^FunctionGemma\s*$", evidence, maxsplit=1)
    for view, name in ((package_view, "packages"), (model_view, "chunks")):
        if "Workers: 4/4" not in view:
            raise RuntimeError(f"{name}: no full worker count in the download panel")
        if not LIVE_RATE.search(view):
            raise RuntimeError(f"{name}: no measured rate and ETA in the download panel")
        if not re.search(r"Downloading \[.*?\] \d+% \d+/\d+ KiB", view):
            raise RuntimeError(f"{name}: no per-item byte count and bar")
    if not re.search(r"(?m)^Chunk \d+/149", model_view):
        raise RuntimeError("no per-chunk rows in the model panel")
    if "(149/149 parts)" not in evidence or "[modules] FunctionGemma bundle ready." not in evidence:
        raise RuntimeError("the installer did not seal all 149 catalog entries")
    if fixture.requests.keys() != fixture.remote.keys():
        raise RuntimeError(f"missing model parts: {fixture.remote.keys() - fixture.requests.keys()}")
    if fixture.peak != ROUNDS or fixture.resumes != [(fixture.cut, RESUME_AT)]:
        raise RuntimeError(f"unexpected overlap or Range: peak={fixture.peak}, resumes={fixture.resumes}")
    if sum(fixture.requests.values()) != len(fixture.remote) + 1:
        raise RuntimeError("completed parts were requested again")
    print(f"[ok] {PART_COUNT} verified chunks ({len(fixture.remote)} HTTPS, 2 embedded), "
          f"{fixture.peak} concurrent transfers, resumed Range bytes={RESUME_AT}-, "
          f"reboot persisted; log: {first_boot}", flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--catalog", type=Path, required=True)
    parser.add_argument("--catalog-only", type=Path)
    parser.add_argument("--vmware", action="store_true")
    args = parser.parse_args()
    if args.catalog_only:
        make_catalog(args.catalog, args.catalog_only)
        return 0

    build = BUILD / "vmware" if args.vmware else BUILD
    host = GUEST_HOST
    if args.vmware:
        vmnet = json.loads(subprocess.check_output(["ip", "-j", "-4", "addr", "show", "vmnet1"]))
        addresses = [info["local"] for adapter in vmnet for info in adapter["addr_info"]]
        if len(addresses) != 1:
            raise RuntimeError("VMware gate requires one IPv4 address on host-only vmnet1")
        host = addresses[0]
    generated = ROOT / build / "generated"
    remote = make_catalog(args.catalog, generated / "functiongemma_fixture_catalog.h")
    with tempfile.TemporaryDirectory(prefix="capyai-parallel-tls-") as temp:
        directory = Path(temp)
        tls, cert = certificate(directory, host)
        with ModelFixture(tls, remote, host) as fixture:
            trust_headers(fixture, cert, generated)
            serving = threading.Thread(target=fixture.serve_forever, daemon=True)
            serving.start()
            try:
                qmp = directory / "download-qmp"
                qemu = None if args.vmware else qemu_wrapper(directory, fixture.server_port, qmp)
                exercise(fixture, build, qemu, qmp)
            finally:
                fixture.shutdown()
                serving.join()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
