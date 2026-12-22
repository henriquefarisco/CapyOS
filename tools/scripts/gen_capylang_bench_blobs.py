#!/usr/bin/env python3
"""Compile CapyLang benchmark .cl sources into v1 .capybc binaries and C header."""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

BENCH_SCRIPTS = (
    "snake",
    "asteroids",
    "ui_glass_demo",
    "sandbox_escape",
    "infinite_loop",
)


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def find_or_build_capyc(capylang_dir: Path) -> Path:
    for candidate in (
        capylang_dir / "target/release/capyc",
        capylang_dir / "target/debug/capyc",
    ):
        if candidate.is_file():
            return candidate
    res = subprocess.run(
        ["cargo", "build", "--bin", "capyc"],
        cwd=str(capylang_dir),
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"failed to build capyc in {capylang_dir}")
    candidate = capylang_dir / "target/debug/capyc"
    if not candidate.is_file():
        raise RuntimeError(f"capyc binary missing after build: {candidate}")
    return candidate


def format_c_array(name: str, data: bytes) -> str:
    lines = [
        f"static const unsigned char capylang_blob_{name}[] = {{",
    ]
    for off in range(0, len(data), 12):
        chunk = data[off : off + 12]
        hex_vals = ", ".join(f"0x{b:02x}" for b in chunk)
        comma = "," if off + 12 < len(data) else ""
        lines.append(f"  {hex_vals}{comma}")
    lines.append("};")
    lines.append(
        f"static const size_t capylang_blob_{name}_len = sizeof(capylang_blob_{name});"
    )
    return "\n".join(lines)


def main() -> int:
    root = repo_root()
    default_lang = root.parent / "CapyLang"
    p = argparse.ArgumentParser()
    p.add_argument("--capylang-dir", default=str(default_lang))
    p.add_argument("--out-dir", default=str(root / "build/capylang"))
    p.add_argument(
        "--out-header", default=str(root / "build/generated/capylang_bench_blobs.h")
    )
    args = p.parse_args()

    capylang_dir = Path(args.capylang_dir).resolve()
    out_dir = Path(args.out_dir).resolve()
    out_header = Path(args.out_header).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    out_header.parent.mkdir(parents=True, exist_ok=True)

    capyc = find_or_build_capyc(capylang_dir)
    header_parts = [
        "#ifndef CAPYLANG_BENCH_BLOBS_H",
        "#define CAPYLANG_BENCH_BLOBS_H",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
    ]

    for name in BENCH_SCRIPTS:
        src = capylang_dir / "benchmarks" / f"{name}.cl"
        dst = out_dir / f"{name}.capybc"
        res = subprocess.run(
            [str(capyc), "compile", str(src), "-o", str(dst), "--abi-version", "1"],
            check=False,
        )
        if res.returncode != 0:
            print(f"[gen_capylang_bench_blobs] compile failed for {src}", file=sys.stderr)
            return res.returncode
        blob = dst.read_bytes()
        header_parts.append(format_c_array(name, blob))
        header_parts.append("")

    header_parts.append("#endif /* CAPYLANG_BENCH_BLOBS_H */")
    out_header.write_text("\n".join(header_parts) + "\n", encoding="utf-8")
    print(f"[ok] generated {out_header} ({len(BENCH_SCRIPTS)} blobs)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
