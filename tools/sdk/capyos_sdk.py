#!/usr/bin/env python3
"""CapyOS Native SDK v1 CLI (sdk-capyos-v1).

Builds freestanding Ring-3 static ELF64 x86-64 binaries against crt0.o and
libcapyos.a, packages them with SHA-256 manifests, inspects ELF64 compliance,
and summarizes benchmark logs without any Linux/POSIX runtime dependency.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

FORBIDDEN_INCLUDES = (
    "linux/",
    "sys/",
    "unistd.h",
    "pthread.h",
    "dlfcn.h",
    "fcntl.h",
    "windows.h",
    "stdio.h",
    "stdlib.h",
    "errno.h",
    "signal.h",
)

FREESTANDING_CFLAGS = [
    "-std=c11",
    "-ffreestanding",
    "-O2",
    "-Wall",
    "-Wextra",
    "-m64",
    "-march=x86-64",
    "-mtune=generic",
    "-mcmodel=small",
    "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables",
    "-fcf-protection=none",
    "-fno-pic",
    "-fno-pie",
    "-fno-plt",
    "-fno-omit-frame-pointer",
    "-fno-strict-aliasing",
    "-fno-stack-protector",
    "-msse2",
    "-mfpmath=sse",
    "-mno-mmx",
    "-mno-80387",
]

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)


def repo_root_from_script() -> Path:
    return Path(__file__).resolve().parents[2]


def scan_forbidden_includes(sources: list[Path]) -> list[str]:
    violations: list[str] = []
    for path in sources:
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in INCLUDE_RE.finditer(text):
            hdr = match.group(1).strip()
            for bad in FORBIDDEN_INCLUDES:
                if hdr == bad or hdr.startswith(bad):
                    violations.append(f"{path}: forbidden host include <{hdr}>")
    return violations


def collect_sources(target: Path) -> tuple[list[Path], list[Path]]:
    if target.is_file():
        return [target], []
    c_files = sorted(target.rglob("*.c"))
    h_files = sorted(target.rglob("*.h"))
    return c_files, h_files


def validate_elf64(path: Path) -> dict[str, object]:
    data = path.read_bytes()
    if len(data) < 64:
        raise ValueError(f"{path}: truncated ELF64 header ({len(data)} bytes)")
    e_ident = data[:16]
    if e_ident[:4] != b"\x7fELF":
        raise ValueError(f"{path}: invalid ELF magic")
    if e_ident[4] != 2 or e_ident[5] != 1:
        raise ValueError(f"{path}: expected ELF64 little-endian")
    e_type, e_machine, _ver, e_entry, e_phoff, _shoff, _flags, _ehsize, e_phentsize, e_phnum = struct.unpack_from(
        "<HHIQQQIHHH", data, 16
    )
    if e_type != 2:
        raise ValueError(f"{path}: expected ET_EXEC (2), got {e_type}")
    if e_machine != 62:
        raise ValueError(f"{path}: expected EM_X86_64 (62), got {e_machine}")
    if e_entry == 0:
        raise ValueError(f"{path}: zero e_entry")
    if e_phentsize < 56 or e_phoff + e_phentsize * e_phnum > len(data):
        raise ValueError(f"{path}: program headers out of bounds")

    pt_load = 0
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _paddr, p_filesz, p_memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", data, off
        )
        if p_type == 3:
            raise ValueError(f"{path}: dynamic interpreter PT_INTERP forbidden")
        if p_type == 2:
            raise ValueError(f"{path}: PT_DYNAMIC forbidden in static CapyOS binary")
        if p_type == 1:
            pt_load += 1
            if p_offset + p_filesz > len(data) or p_memsz < p_filesz:
                raise ValueError(f"{path}: malformed PT_LOAD segment #{idx}")
    if pt_load == 0:
        raise ValueError(f"{path}: missing PT_LOAD segments")

    sha256 = hashlib.sha256(data).hexdigest()
    return {
        "kind": "elf64",
        "path": str(path),
        "entry": hex(e_entry),
        "pt_load": pt_load,
        "size": len(data),
        "sha256": sha256,
        "static_ring3_ok": True,
    }


def parse_manifest(path: Path) -> dict[str, str]:
    fields: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            raise ValueError(f"{path}: malformed manifest line `{line}`")
        key, val = line.split("=", 1)
        fields[key.strip()] = val.strip()
    required = ("name", "version", "abi", "entry", "permissions")
    for req in required:
        if not fields.get(req):
            raise ValueError(f"{path}: missing required field `{req}`")
    if fields["abi"] != "capyos-base-v3":
        raise ValueError(f"{path}: unsupported abi `{fields['abi']}` (expected capyos-base-v3)")
    return fields


def cmd_build(args: argparse.Namespace) -> int:
    root = repo_root_from_script()
    sdk_root = Path(args.sdk_root).resolve() if args.sdk_root else (root / "sdk")
    lib_dir = Path(args.lib_dir).resolve() if args.lib_dir else (root / "build/sdk/lib")
    crt0 = lib_dir / "crt0.o"
    libcapyos = lib_dir / "libcapyos.a"
    if not crt0.is_file() or not libcapyos.is_file():
        print(
            f"[capyos-sdk] error: SDK runtime missing ({crt0}, {libcapyos}); run `make sdk-libcapyos` first",
            file=sys.stderr,
        )
        return 2

    src_target = Path(args.source).resolve()
    c_files, h_files = collect_sources(src_target)
    if not c_files:
        print(f"[capyos-sdk] error: no .c sources found under {src_target}", file=sys.stderr)
        return 2

    violations = scan_forbidden_includes(c_files + h_files)
    if violations:
        for v in violations:
            print(f"[capyos-sdk] policy reject: {v}", file=sys.stderr)
        return 3

    out_path = Path(args.output).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    inc_flags = [f"-I{sdk_root / 'include'}"]
    if src_target.is_dir():
        inc_flags.append(f"-I{src_target}")

    with tempfile.TemporaryDirectory(prefix="capyos-sdk-") as tmp:
        objs: list[str] = []
        for idx, src in enumerate(c_files):
            obj = Path(tmp) / f"obj_{idx}_{src.stem}.o"
            cc_cmd = [args.cc, *FREESTANDING_CFLAGS, *inc_flags, "-c", str(src), "-o", str(obj)]
            res = subprocess.run(cc_cmd, check=False)
            if res.returncode != 0:
                return res.returncode
            objs.append(str(obj))
        ld_cmd = [
            args.ld,
            "-nostdlib",
            "-static",
            "-z",
            "noexecstack",
            "-e",
            "_start",
            "-o",
            str(out_path),
            str(crt0),
            *objs,
            str(libcapyos),
        ]
        res = subprocess.run(ld_cmd, check=False)
        if res.returncode != 0:
            return res.returncode

    info = validate_elf64(out_path)
    print(f"[capyos-sdk] built {out_path} ({info['size']} bytes, entry={info['entry']}, sha256={info['sha256'][:16]}...)")
    return 0


def cmd_package(args: argparse.Namespace) -> int:
    elf_path = Path(args.elf).resolve()
    manifest_path = Path(args.manifest).resolve()
    out_dir = Path(args.output).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    elf_info = validate_elf64(elf_path)
    fields = parse_manifest(manifest_path)
    pkg_base = f"{fields['name']}-{fields['version']}"
    bin_name = f"{pkg_base}.bin"
    bin_path = out_dir / bin_name
    man_path = out_dir / f"{pkg_base}.manifest"
    shutil.copyfile(elf_path, bin_path)

    man_lines = [
        f"id={fields['name']}",
        f"version={fields['version']}",
        f"abi={fields['abi']}",
        "sdk_version=1.0.0",
        f"entry={fields['entry']}",
        f"permissions={fields['permissions']}",
        f"payload={bin_name}",
        f"size={elf_info['size']}",
        f"sha256={elf_info['sha256']}",
        "",
    ]
    man_path.write_text("\n".join(man_lines), encoding="utf-8")
    print(f"[capyos-sdk] packaged {man_path} -> {bin_path}")
    return 0


def cmd_inspect(args: argparse.Namespace) -> int:
    target = Path(args.target).resolve()
    if target.suffix == ".manifest":
        fields: dict[str, str] = {}
        for line in target.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                fields[k.strip()] = v.strip()
        payload = fields.get("payload", "")
        if payload:
            payload_path = target.parent / payload
            if not payload_path.is_file():
                raise ValueError(f"{target}: missing payload {payload_path}")
            digest = hashlib.sha256(payload_path.read_bytes()).hexdigest()
            if digest != fields.get("sha256", ""):
                raise ValueError(f"{target}: payload sha256 mismatch")
        print(json.dumps({"kind": "manifest", "fields": fields, "verified": True}, indent=2))
        return 0

    info = validate_elf64(target)
    print(json.dumps(info, indent=2))
    return 0


def cmd_profile(args: argparse.Namespace) -> int:
    log_path = Path(args.target).resolve()
    lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
    records: list[dict[str, str]] = []
    kv_re = re.compile(r"([A-Za-z0-9_]+)=([^\s]+)")
    for line in lines:
        if "[capy-bench]" in line or "[capylang-bench]" in line:
            rec = {m.group(1): m.group(2) for m in kv_re.finditer(line)}
            if rec:
                records.append(rec)
    print(json.dumps({"source": str(log_path), "count": len(records), "records": records}, indent=2))
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="capyos-sdk", description="CapyOS Native SDK v1 CLI")
    sub = p.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build", help="Compile freestanding static CapyOS ELF64 binary")
    p_build.add_argument("source", help="Source .c file or directory")
    p_build.add_argument("-o", "--output", required=True, help="Output .elf path")
    p_build.add_argument("--sdk-root", default=None, help="Override sdk/ root directory")
    p_build.add_argument("--lib-dir", default=None, help="Override crt0.o / libcapyos.a dir")
    p_build.add_argument("--cc", default=os.environ.get("CC64", "gcc"), help="C compiler")
    p_build.add_argument("--ld", default=os.environ.get("LD64", "ld"), help="Linker")
    p_build.set_defaults(func=cmd_build)

    p_pkg = sub.add_parser("package", help="Package ELF64 binary with SHA-256 capypkg manifest")
    p_pkg.add_argument("elf", help="Built ELF64 binary")
    p_pkg.add_argument("--manifest", required=True, help="Input app.manifest path")
    p_pkg.add_argument("-o", "--output", required=True, help="Output directory")
    p_pkg.set_defaults(func=cmd_package)

    p_insp = sub.add_parser("inspect", help="Validate ELF64 or capypkg manifest")
    p_insp.add_argument("target", help="ELF binary or .manifest file")
    p_insp.set_defaults(func=cmd_inspect)

    p_prof = sub.add_parser("profile", help="Summarize [capy-bench] telemetry from logs")
    p_prof.add_argument("target", help="Log file path")
    p_prof.set_defaults(func=cmd_profile)

    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except Exception as exc:  # noqa: BLE001
        print(f"[capyos-sdk] error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
