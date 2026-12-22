#!/usr/bin/env python3
"""Generate BRWMAN.CFG manifest for on-disk /system/bin/capybrowser.elf (P04)."""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import shutil


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        for chunk in iter(lambda: fp.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--elf", type=Path, required=True)
    ap.add_argument("--font", type=Path, required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    elf_dst = args.out_dir / "CAPYBRW.ELF"
    font_dst = args.out_dir / "NOTO.BIN"
    man_dst = args.out_dir / "BRWMAN.CFG"

    shutil.copyfile(args.elf, elf_dst)
    shutil.copyfile(args.font, font_dst)

    elf_sz = elf_dst.stat().st_size
    font_sz = font_dst.stat().st_size
    elf_sha = sha256_file(elf_dst)
    font_sha = sha256_file(font_dst)

    text = (
        "name=org.capyos.browser.gfx\n"
        f"version={args.version.strip()}\n"
        f"elf_size={elf_sz}\n"
        f"elf_sha256={elf_sha}\n"
        f"font_size={font_sz}\n"
        f"font_sha256={font_sha}\n"
    )
    man_dst.write_text(text, encoding="ascii")
    print(f"[ok] browser package staged in {args.out_dir} (elf={elf_sz}B font={font_sz}B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
