#!/usr/bin/env python3
"""Boot a disposable 4-vCPU guest and serve a slow, deterministic browser page."""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from ipaddress import IPv4Address
from pathlib import Path
import subprocess
import sys
from threading import Thread
from time import sleep

ROOT = Path(__file__).resolve().parents[2]
PORT = 18094


class Fixture(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/stage14":
            self.send_error(404)
            return
        html = (b"<html><head><title>SMP page</title><style>p{color:#293451}</style>"
                b"</head><body>" +
                b"<p class='card'><b>Desktop load</b> <a href='/next'>link</a> paragraph.</p>" * 1200 +
                b"</body></html>")
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(html)))
        self.end_headers()
        for pos in range(0, len(html), 2048):
            self.wfile.write(html[pos:pos+2048])
            self.wfile.flush()
            sleep(.035)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("provider", choices=("qemu", "vmware"))
    parser.add_argument("--vmnet1", type=IPv4Address, help="Host-only VMware adapter address")
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    vmware = args.provider == "vmware"
    if vmware and (not args.vmnet1 or not args.vmnet1.is_private or
                   args.vmnet1.is_unspecified or args.vmnet1.is_loopback):
        parser.error("VMware requires a private --vmnet1 host address")
    if args.repeat < 1:
        parser.error("--repeat must be positive")
    bind = str(args.vmnet1) if vmware else "127.0.0.1"
    guest = bind if vmware else "10.0.2.100"
    build = f"build/ci/smp-http-{args.provider}-{guest}"
    iso = f"{build}/ci/CapyOS-Smoke-Media-Player-UEFI.iso"
    subprocess.run(["make", "smp-desktop-artifact", f"SMP_DESKTOP_BUILD={build}",
                    f"SMP_DESKTOP_HTTP=http://{guest}:{PORT}/stage14"], cwd=ROOT, check=True)
    with ThreadingHTTPServer((bind, PORT), Fixture) as server:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            for _ in range(args.repeat):
                subprocess.run([sys.executable, "tools/scripts/smoke_x64_smp.py",
                                "--iso", iso, "--provider", args.provider,
                                "--require-desktop", "--http-port", str(PORT)], cwd=ROOT, check=True)
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
