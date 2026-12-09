"""Collect live commands from a Hyper-V Gen2 guest on the lab VM serial pipe."""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import traceback
from pathlib import Path

from smoke_x64_auth import (
    MODULE_REBOOT_MARKERS, complete_iso_install, login, maybe_run_first_boot_setup,
    module_install_completed, require_desktop_after_login,
)
from smoke_x64_boot import require_builtin_music
from smoke_x64_helpers import ensure_shell_after_login, run_cmd, run_open_write
from smoke_x64_vmware_installer import WindowsPipeConsole, extract_recovery_key
from smoke_x64_vmware_installer_contract import sanitize_public_text


class HyperVConsole(WindowsPipeConsole):
    def wait_for_any(self, patterns, timeout, start_at=0):
        found = super().wait_for_any(patterns, timeout, start_at)
        # The English lab wizard announces the menu heading before rendering
        # all its choices. COM1 can lose a selection during that redraw.
        menu_ends = {
            "Available keyboard layouts:": "[2] br-abnt2 - Layout Brasileiro ABNT2",
            "Animated splash": "[2] Disabled",
            "Installation profile": "[3] Custom - I pick the list",
        }
        if found in menu_ends:
            self.wait_for(menu_ends[found], timeout, start_at)
        return found

    def send_firmware_line(self, text: str) -> None:
        self.send_line(text)

    def send_line(self, text: str) -> None:
        # Hyper-V COM1 can drop a burst while the EFI input loop is active.
        # Wait for the guest echo before sending each subsequent byte.
        for char in text:
            mark = self.marker()
            self.send_byte(ord(char))
            self.wait_for("*" if text in self.secrets else char, 4, start_at=mark)
        self.send_byte(13)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pipe_name")
    parser.add_argument("log", type=Path)
    parser.add_argument("--full-profile", action="store_true")
    parser.add_argument("--armed-file", type=Path)
    parser.add_argument("--install-iso", action="store_true")
    parser.add_argument("--target-size-mib", type=int, default=2048)
    parser.add_argument("--install-full", action="store_true")
    parser.add_argument("--second-boot", action="store_true")
    parser.add_argument("--exercise-promotion", action="store_true")
    args = parser.parse_args()
    password = os.environ["CAPYOS_HYPERV_LAB_PASSWORD"]
    marker = "disk-" + args.pipe_name.rsplit("-", 1)[-1][:12]
    volume_key = os.environ.get("CAPYOS_HYPERV_VOLUME_KEY", "")
    console = HyperVConsole(args.pipe_name, args.log, secrets=(password, volume_key) if volume_key else (password,))
    try:
        if args.armed_file:
            args.armed_file.touch(exist_ok=False)
        console.connect()
        if args.install_iso:
            complete_iso_install(console, 45, "us", "admin", password,
                                 expected_eligible_targets=1,
                                 target_size_mib=args.target_size_mib,
                                 splash_enabled=True)
            # The parent collects this single value in memory for the unlock prompt.
            print(extract_recovery_key(console.text()))
            return
        if args.install_full or (not args.full_profile and not args.second_boot):
            outcome = maybe_run_first_boot_setup(
                console, 35, "admin", password, "us",
                module_profile="full" if args.install_full else "basic",
                require_interactive=True, splash_enabled=True, volume_key=volume_key or None,
            )
            if args.install_full:
                if outcome != "rebooted" or not module_install_completed(console.text(), require_model=True):
                    raise RuntimeError("Full setup did not complete the module installation")
                # Gen2 may drop COM1 at reset or keep the pipe through the
                # next boot. Wait for either boundary before detaching.
                restart = max(console.text().rfind(m) for m in MODULE_REBOOT_MARKERS)
                try:
                    console.wait_for_any(["User:", "Usuario:"], 120, start_at=restart)
                except RuntimeError:
                    if not console.ended.is_set():
                        raise
                return
        mode = login(console, 25, "admin", password, allow_desktop=True)
        require_desktop_after_login(mode, args.full_profile)
        if args.full_profile and args.second_boot:
            from PIL import Image, ImageChops
            probe = Path(__file__).with_name("hyperv_display_probe.ps1")
            subprocess.run(["powershell.exe", "-NoProfile", "-File", str(probe),
                            "-Name", args.pipe_name, "-OutDir", str(args.log.parent),
                            "-Mode", "Mouse"], check=True, timeout=35)
            frames = []
            for stage in ("first", "second", "click"):
                raw = (args.log.parent / f"mouse-{stage}.rgb565").read_bytes()
                frame = Image.frombytes("RGB", (640, 480), raw[-614400:], "raw", "BGR;16")
                frame.save(args.log.parent / f"mouse-{stage}.png")
                frames.append(frame)
            movement = ImageChops.difference(frames[0], frames[1])
            for x in (160, 384):
                if not movement.crop((x-12, 200, x+30, 245)).getbbox():
                    raise RuntimeError(f"No rendered pointer movement at x={x}")
            menu = ImageChops.difference(frames[1], frames[2]).crop((378, 206, 525, 320))
            if sum(1 for pixel in menu.getdata() if any(pixel)) < 400:
                raise RuntimeError("Right click did not open a menu at the pointer")
            print("Synthetic mouse moved between both positions and opened the context menu")
        ensure_shell_after_login(console, 25, mode)
        if args.full_profile:
            require_builtin_music(console, 25)
            run_cmd(console, "net-dump-runtime", 25, expect=" dhcp=lease")
            run_cmd(console, "net-resolve github.com", 25, expect="name=github.com ipv4=")
            run_cmd(console, "pkg-fetch", 90, expect="operation completed")
            mark = console.marker()
            run_cmd(console, "pkg-list", 25, expect="Available catalog:")
            installed, catalog = console.text()[mark:].split("Available catalog:", 1)
            entry = re.compile(r" - ([\w.-]+) @ ([^\s\x1b]+)")
            available = set(entry.findall(catalog))
            missing = available - set(entry.findall(installed))
            if not available or missing:
                raise RuntimeError(f"Full package inventory incomplete: {sorted(missing)}")
        if not args.second_boot:
            run_cmd(console, "mk-file hv-check", 25, expect="[ok]")
            run_open_write(console, "hv-check", [marker], 25)
            run_cmd(console, "do-sync", 25, expect=["buffers synced", "buffers and logs synced"])
        run_cmd(console, "print-file hv-check", 25, expect=marker)
        commands = ["runtime-native show", "net-status", "net-dump-runtime",
                    "recovery-storage", "perf-fs", "info"]
        if args.exercise_promotion:
            commands.extend(("runtime-native step", "net-refresh", "net-status", "net-dump-runtime"))
        for cmd in commands:
            run_cmd(console, cmd, 25)
        if args.full_profile and args.second_boot:
            start = console.marker()
            probe = Path(__file__).with_name("hyperv_keyboard_probe.ps1")
            subprocess.run(["powershell.exe", "-NoProfile", "-File", str(probe),
                            "-Name", args.pipe_name], check=True, timeout=30)
            console.wait_for("gateway=", 25, start_at=start)
            console.wait_for(">~> ", 25, start_at=start)
            print("Synthetic keyboard executed net-gw")
    except Exception:
        detail = sanitize_public_text(traceback.format_exc(), console.secrets)
        args.log.with_suffix(".error.log").write_text(detail, encoding="utf-8")
        raise RuntimeError(f"Guest phase failed. See {args.log.with_suffix('.error.log')}") from None
    finally:
        console.disconnect()


if __name__ == "__main__":
    main()
