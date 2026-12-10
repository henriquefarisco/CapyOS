#!/usr/bin/env python3
"""Stage the real FunctionGemma bundle on installed CapyOS and reboot offline."""

import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import shutil
import tempfile
import threading
import time

from smoke_x64_common import (
    boot_with_session, provision_disk, resolve_ovmf_or_raise,
    resolve_qemu_binary, validate_installed_disk_artifacts,
)
from smoke_x64_flow import ensure_shell_after_login, login, maybe_run_first_boot_setup, run_cmd


ROOT = Path(__file__).resolve().parents[2]
FIXTURE_PORT = 18082
RANK_OK = "[capyai-model-smoke] ring3 no_action OK"
DELIVERY_OK = "[capyai-model] Verified FunctionGemma bundle is active."
FAILURES = (
    "no staging memory", "fetch failed", "asset integrity failed",
    "insufficient volume", "staging failed", "worker failed", "wrong rank",
)
USER = "admin"
PASSWORD = "capyai-fixture"


def boot_and_rank(args, disk, code, variables, stage):
    name = "stage" if stage else "offline"
    session = boot_with_session(
        qemu_bin=resolve_qemu_binary(args.qemu), ovmf_code=code,
        ovmf_vars_runtime=variables, disk_path=disk,
        log_path=args.logs / f"{name}.log", debugcon_log=None,
        memory_mb=1024, storage_bus="sata", verbose=args.verbose, networking=stage,
    )
    try:
        if stage:
            setup_start = time.monotonic()
            setup_result = maybe_run_first_boot_setup(
                session,
                args.boot_timeout,
                USER,
                PASSWORD,
                "us",
                module_profile="full" if args.automatic else "basic",
            )
            if args.automatic:
                if setup_result != "rebooted" or "[modules] FunctionGemma bundle ready." not in session.text_since(0):
                    raise RuntimeError(
                        f"full first-boot did not synchronously finish FunctionGemma ({setup_result})"
                    )
                print(f"[ok] authenticated Full first-boot delivery in {time.monotonic() - setup_start:.1f}s")
                return
        mode = login(session, args.boot_timeout, USER, PASSWORD, allow_desktop=True)
        ensure_shell_after_login(session, args.boot_timeout, mode)
        mark = session.marker()
        start = time.monotonic()
        if stage:
            mark = session.marker()
            session.send_line("capyai --model-stage-smoke")
        else:
            session.send_line("capyai --model-read-smoke")
        observed = session.wait_for_any(
            [RANK_OK, *("[capyai-model-smoke] " + item for item in FAILURES), "KERNEL PANIC"],
            timeout=args.stage_timeout if stage else args.boot_timeout, start_at=mark,
        )
        if observed != RANK_OK:
            raise RuntimeError(f"{name}: {observed}")
        if stage and not args.automatic and "[capyai-model-smoke] store sealed" not in session.text_since(mark):
            raise RuntimeError("model rank observed without a sealed store")
        print(f"[ok] {name} inference in {time.monotonic() - start:.1f}s")
        if not stage:
            session.wait_for(">~> ", timeout=args.boot_timeout, start_at=mark)
            check_assistant(session, args.boot_timeout)
    finally:
        session.stop()


def check_assistant(session, timeout):
    for command, result in (
        ("capyai Oi!", "Como posso ajudar no CapyOS?"),
        ("""capyai --yes 'Crie nota.txt com "primeira" e depois acrescente "segunda".'""",
         "arquivo criado: "),
        ("""capyai --yes 'Acrescente "terceira" no arquivo anterior.'""",
         "arquivo atualizado: "),
    ):
        mark = session.marker()
        session.send_line(command)
        observed = session.wait_for_any([result, "KERNEL PANIC"], timeout=timeout, start_at=mark)
        if observed != result:
            raise RuntimeError(f"assistant: {observed}")
        session.wait_for(">~> ", timeout=timeout, start_at=mark)
    mark = session.marker()
    session.send_line("print-file nota.txt")
    session.wait_for("primeira\nsegunda\nterceira", timeout=timeout, start_at=mark,
                     ignore_line_breaks=True)
    session.wait_for(">~> ", timeout=timeout, start_at=mark)
    mark = session.marker()
    session.send_line("capyai --yes 'Copie nota.txt para copia.txt.'")
    observed = session.wait_for_any(["arquivo copiado: ", "KERNEL PANIC"],
                                    timeout=timeout, start_at=mark)
    if observed != "arquivo copiado: ":
        raise RuntimeError(f"assistant copy: {observed}")
    session.wait_for(">~> ", timeout=timeout, start_at=mark)
    mark = session.marker()
    session.send_line("print-file copia.txt")
    session.wait_for("primeira\nsegunda\nterceira", timeout=timeout, start_at=mark,
                     ignore_line_breaks=True)
    session.wait_for(">~> ", timeout=timeout, start_at=mark)
    mark = session.marker()
    session.send_line("capyai --gui-plan-smoke")
    observed = session.wait_for_any(
        [
            "[capyai-gui-plan-smoke] TaskPlan v1 3-step verified OK",
            "[capyai-gui-plan-smoke] preload FAIL",
            "[capyai-gui-plan-smoke] exec FAIL",
            "KERNEL PANIC",
        ],
        timeout=timeout,
        start_at=mark,
    )
    if observed != "[capyai-gui-plan-smoke] TaskPlan v1 3-step verified OK":
        raise RuntimeError(f"gui-plan-smoke: {observed}")
    session.wait_for("[desktop] session stopped", timeout=timeout, start_at=mark)
    session.wait_for(">~> ", timeout=timeout, start_at=mark)
    run_cmd(session, "list projetos", timeout, expect="resumo.txt")
    run_cmd(session, "print-file projetos/resumo.txt", timeout, expect="entrega pronta")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--bundle", type=Path, required=True)
    parser.add_argument("--logs", type=Path, default=Path("build/ci/capyai-model"))
    parser.add_argument("--scratch-dir", type=Path, default=Path("build"),
                        help="Existing filesystem with room for a 2 GiB disposable disk")
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--ovmf")
    parser.add_argument("--boot-timeout", type=float, default=180)
    parser.add_argument("--stage-timeout", type=float, default=900)
    parser.add_argument("--automatic", action="store_true",
                        help="Serve flattened assets and verify synchronous Full first-boot delivery")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args()
    args.bundle = args.bundle.resolve(strict=True)
    args.logs.mkdir(parents=True, exist_ok=True)
    bootx64, kernel, manifest = validate_installed_disk_artifacts(ROOT, artifact_dir=args.artifact_dir)
    code, vars_template = resolve_ovmf_or_raise(args.ovmf)
    with tempfile.TemporaryDirectory(prefix="capyos-fg-vm-", dir=args.scratch_dir.resolve(strict=True)) as work:
        scratch = Path(work)
        disk, variables = scratch / "data.img", scratch / "OVMF_VARS.fd"
        shutil.copyfile(vars_template, variables)
        provision_disk(
            repo_root=ROOT, disk_path=disk, disk_size="2G", bootx64=bootx64,
            kernel=kernel, manifest=manifest, keyboard_layout="us", language="en",
            volume_key="CAPYOS-SMOKE-KEY-2026-0001",
        )
        handler = partial(SimpleHTTPRequestHandler, directory=args.bundle)
        with ThreadingHTTPServer(("127.0.0.1", FIXTURE_PORT), handler) as server:
            serving = threading.Thread(target=server.serve_forever, daemon=True)
            serving.start()
            try:
                boot_and_rank(args, disk, code, variables, stage=True)
            finally:
                server.shutdown()
                serving.join()
        boot_and_rank(args, disk, code, variables, stage=False)
    print("[ok] FunctionGemma ranked in CapyOS ring 3 before and after an offline reboot")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
