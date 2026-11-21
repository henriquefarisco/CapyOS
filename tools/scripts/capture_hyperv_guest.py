"""Collect live commands from a Hyper-V Gen2 guest on the lab VM serial pipe."""
from __future__ import annotations

import argparse
import traceback
from pathlib import Path
import os

from smoke_x64_auth import login, maybe_run_first_boot_setup
from smoke_x64_helpers import ensure_shell_after_login, run_cmd, run_open_write
from smoke_x64_vmware_installer import WindowsPipeConsole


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
    parser.add_argument("--second-boot", action="store_true")
    parser.add_argument("--exercise-promotion", action="store_true")
    args = parser.parse_args()
    password = os.environ["CAPYOS_HYPERV_LAB_PASSWORD"]
    marker = "disk-" + args.pipe_name.rsplit("-", 1)[-1][:12]
    console = HyperVConsole(args.pipe_name, args.log, secrets=(password,))
    try:
        console.connect()
        if not args.second_boot:
            maybe_run_first_boot_setup(console, 25, "admin", password, "us")
        mode = login(console, 25, "admin", password, allow_desktop=True)
        ensure_shell_after_login(console, 25, mode)
        if not args.second_boot:
            run_cmd(console, "mk-file hv-check", 25, expect="[ok]")
            run_open_write(console, "hv-check", [marker], 25)
            run_cmd(console, "do-sync", 25, expect=["buffers synced", "buffers and logs synced"])
        run_cmd(console, "print-file hv-check", 25, expect=marker)
        commands = ["runtime-native show", "net-status", "net-dump-runtime",
                    "recovery-storage", "info"]
        if args.exercise_promotion:
            commands.extend(("runtime-native step", "net-refresh", "net-status", "net-dump-runtime"))
        for cmd in commands:
            run_cmd(console, cmd, 25)
    except Exception:
        args.log.with_suffix(".error.log").write_text(traceback.format_exc(), encoding="utf-8")
        raise
    finally:
        console.disconnect()


if __name__ == "__main__":
    main()
