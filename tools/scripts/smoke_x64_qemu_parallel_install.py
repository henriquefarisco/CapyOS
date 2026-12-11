#!/usr/bin/env python3
"""Boot the installer against a local TLS fixture and prove Range and overlap."""

from __future__ import annotations

import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path("build/ci/capypkg-parallel")
GUEST_HOST = "10.0.2.100"
PACKAGES = (
    "org.capyos.agent.core",
    "org.capyos.browser.text",
    "org.capyos.codecs.image-basic",
    "org.capyos.lang.runtime",
    "org.capyos.ui.widget-core",
    "org.capyos.ui.desktop-session",
    "org.capyos.browser.core",
    "org.capyos.ai.assistant",
    "org.capyos.benchmark.harness",
    "org.capyos.codecs.audio-wav",
)
PARTIAL_BYTES = 32768
PAYLOADS = tuple(hashlib.sha256(name.encode()).digest() * 3072 for name in PACKAGES)


class Fixture(ThreadingHTTPServer):
    def __init__(self, tls: ssl.SSLContext):
        super().__init__(("127.0.0.1", 0), Handler)
        self.tls = tls
        self.condition = threading.Condition()
        self.active = 0
        self.peak = 0
        self.first_requests: set[int] = set()
        self.ranges: list[tuple[int, int]] = []
        self.retry_package_attempts: list[float] = []

    def get_request(self):
        connection, address = super().get_request()
        return self.tls.wrap_socket(connection, server_side=True, do_handshake_on_connect=False), address

    @property
    def origin(self):
        return f"https://{GUEST_HOST}:{self.server_port}"


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        match = re.fullmatch(r"/([0-9])\.bin", self.path)
        if not match:
            self.send_error(404)
            return
        package = int(match[1])
        header = self.headers.get("Range")
        payload = PAYLOADS[package]
        start = 0
        if header:
            parsed = re.fullmatch(r"bytes=(\d+)-", header)
            if not parsed or int(parsed[1]) >= len(payload):
                self.send_error(416)
                return
            start = int(parsed[1])

        server: Fixture = self.server
        with server.condition:
            server.active += 1
            server.peak = max(server.peak, server.active)
            first = package not in server.first_requests
            if first:
                server.first_requests.add(package)
                server.condition.notify_all()
            if header:
                server.ranges.append((package, start))
            if package == 0:
                server.retry_package_attempts.append(time.monotonic())
            attempt = len(server.retry_package_attempts)
        try:
            if first and package < 4:
                with server.condition:
                    overlapping = server.condition.wait_for(
                        lambda: {0, 1, 2, 3} <= server.first_requests, timeout=12
                    )
                if not overlapping:
                    self.send_error(503)
                    return
            if package == 0 and attempt in (2, 3):
                self.send_error(503)
                return
            self.send_response(206 if start else 200)
            self.send_header("Content-Length", str(len(payload) - start))
            if start:
                self.send_header("Content-Range", f"bytes {start}-{len(payload) - 1}/{len(payload)}")
            self.end_headers()
            if package == 0 and first:
                self.wfile.write(payload[:PARTIAL_BYTES])
                self.wfile.flush()
                self.connection.shutdown(socket.SHUT_WR)
                self.close_connection = True
            else:
                self.wfile.write(payload[start:])
        finally:
            with server.condition:
                server.active -= 1

    def log_message(self, fmt, *args):
        print("[fixture]", fmt % args, flush=True)


def certificate(directory: Path, host: str = GUEST_HOST) -> tuple[ssl.SSLContext, bytes]:
    key = directory / "server-key.pem"
    cert = directory / "server.pem"
    subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
         "-subj", f"/CN={host}", "-addext", f"subjectAltName=DNS:{host},IP:{host}",
         "-keyout", str(key), "-out", str(cert)],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = tls.maximum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(cert, key)
    return tls, ssl.PEM_cert_to_DER_cert(cert.read_text())


def generate_header(server: Fixture, cert: bytes) -> None:
    index = "".join(
        f"name={name}\nversion=99.0.0\ninstall_root=/var/capypkg/{name}\n"
        f"payload_url={server.origin}/{i}.bin\npayload_size={len(payload)}\n"
        f"payload_sha256={hashlib.sha256(payload).hexdigest()}\n---\n"
        for i, (name, payload) in enumerate(zip(PACKAGES, PAYLOADS))
    )
    dest = ROOT / BUILD / "generated" / "parallel_install_fixture.h"
    dest.parent.mkdir(parents=True, exist_ok=True)
    hex_rows = "\n".join(
        "    " + ", ".join(f"0x{v:02x}" for v in cert[offset:offset + 16]) + ","
        for offset in range(0, len(cert), 16)
    )
    dest.write_text(
        "#ifdef CAPYOS_PARALLEL_INSTALL_INDEX\n"
        f"static const char parallel_install_index_url[] = {json.dumps(server.origin + '/index')};\n"
        f"static const char parallel_install_index[] = {json.dumps(index)};\n"
        "#else\n"
        f"static const unsigned char parallel_install_ca[] = {{\n{hex_rows}\n}};\n"
        "#endif\n"
    )


def qemu_wrapper(directory: Path, port: int, first_boot_qmp: Path | None = None) -> Path:
    qemu = shutil.which("qemu-system-x86_64")
    if not qemu:
        raise FileNotFoundError("qemu-system-x86_64")
    proxy = directory / "forward.py"
    proxy.write_text(f"""import os
import select
import socket
with socket.create_connection(('127.0.0.1', {port}), timeout=10) as conn:
    conn.settimeout(None)
    readers = [0, conn]
    while True:
        readable, _, _ = select.select(readers, [], [])
        for ready in readable:
            if ready == 0:
                data = os.read(0, 16384)
                if data:
                    conn.sendall(data)
                else:
                    conn.shutdown(socket.SHUT_WR)
                    readers.remove(0)
            else:
                data = memoryview(conn.recv(16384))
                if not data:
                    raise SystemExit(0)
                while data:
                    data = data[os.write(1, data):]
""")
    wrapper = directory / "qemu-parallel"
    network = (f"user,id=net0,restrict=on,guestfwd=tcp:{GUEST_HOST}:{port}"
               f"-cmd:{sys.executable} {proxy}")
    wrapper.write_text(f"#!{sys.executable}\nimport os, sys\n"
                       f"args = [{qemu!r}, *({network!r} if arg == 'user,id=net0' else arg "
                       "for arg in sys.argv[1:])]\n"
                       f"qmp = {str(first_boot_qmp or '')!r}\n"
                       "if qmp and any(arg.endswith('.boot1.debugcon.log') for arg in args):\n"
                       "    args += ['-qmp', f'unix:{qmp},server=on,wait=off']\n"
                       "os.execv(args[0], args)\n")
    wrapper.chmod(0o700)
    return wrapper


def run(server: Fixture, qemu: Path) -> None:
    iso = BUILD / "CapyOS-Installer.UEFI.iso"
    env = os.environ.copy()
    env.pop("MAKEFLAGS", None)
    make = ["make", "-j8", f"BUILD={BUILD}", f"ISO_DIR_EFI={BUILD / 'iso-root'}",
            f"ISO_IMG_EFI={iso}", "EXTRA_CFLAGS64=-DCAPYOS_PARALLEL_INSTALL_SMOKE",
            "CAPYOS_CAPYPKG_DOWNLOAD_WORKERS=4", "CAPYAI_FG_BUNDLE_BASE="]
    with (ROOT / BUILD / "build.log").open("w") as log:
        for target in ("all64", "iso-uefi"):
            result = subprocess.run([*make, target], cwd=ROOT, env=env,
                                    stdout=log, stderr=subprocess.STDOUT, timeout=600)
            if result.returncode:
                raise RuntimeError(f"{target} failed; see {BUILD / 'build.log'}")
    print(f"[info] fixture ISO SHA-256 {hashlib.sha256((ROOT / iso).read_bytes()).hexdigest()}", flush=True)
    run_dir = BUILD / f"run-{server.server_port}"
    subprocess.run(
        [sys.executable, "tools/scripts/smoke_x64_iso_install.py", "--qemu", str(qemu), "--iso", str(iso),
         "--module-profile", "custom", "--require-module-install",
         "--modules-index-url", server.origin + "/index", "--step-timeout", "60",
         "--disk", str(run_dir / "parallel-target.img"), "--log", str(run_dir / "parallel.log")],
        cwd=ROOT, check=True, timeout=420,
    )
    evidence = (ROOT / run_dir / "parallel.boot1.log").read_text(encoding="latin-1")
    if f"Completed: {len(PACKAGES)}   Failed: 0" not in evidence:
        raise RuntimeError("expected all selected packages to complete in the installer")
    if server.peak != 4 or server.ranges != [(0, PARTIAL_BYTES)] * 3:
        raise RuntimeError(f"expected four overlapping transfers and the exact Range; "
                           f"peak={server.peak}, ranges={server.ranges}")
    attempts = server.retry_package_attempts
    if len(attempts) != 4 or any(actual < expected for actual, expected in zip(
        (later - earlier for earlier, later in zip(attempts, attempts[1:])), (1.0, 2.0, 4.0)
    )):
        raise RuntimeError(f"expected four attempts with 1/2/4 s backoff; timestamps={attempts}")
    print(f"[ok] QEMU installed {len(PACKAGES)} packages; peak HTTPS transfers={server.peak}, "
          f"resumed Range bytes={PARTIAL_BYTES}- on attempt four after 1/2/4 s backoff", flush=True)
    print(f"[ok] First-boot evidence: {run_dir / 'parallel.boot1.log'}", flush=True)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="capypkg-parallel-tls-") as temp:
        tls, cert = certificate(Path(temp))
        with Fixture(tls) as server:
            generate_header(server, cert)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                run(server, qemu_wrapper(Path(temp), server.server_port))
            finally:
                server.shutdown()
                worker.join()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
