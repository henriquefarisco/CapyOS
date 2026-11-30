#!/usr/bin/env python3
"""Shared helpers for CapyOS x64 smoke flows."""

from __future__ import annotations

import re
import time

from smoke_x64_session import SmokeSession, text_contains_pattern

SHELL_PROMPT_TOKEN = "\0CAPYOS_SHELL_PROMPT\0"
SHELL_PROMPT_RE = re.compile(
    r"(?:^|[\r\n])[^\s@>]+@[^\s@>]+>[^\r\n]*> "
)


def _contains_shell_prompt(text: str) -> bool:
    return SHELL_PROMPT_RE.search(text) is not None


def _primary_text_since(session: SmokeSession, start_at: object) -> str:
    serial_text_since = getattr(session, "serial_text_since", None)
    if callable(serial_text_since):
        return str(serial_text_since(start_at))
    return session.text_since(start_at)


def _text_after_command_echo(text: str, command: str) -> str | None:
    """Return output after the echoed command, tolerating console wrapping.

    The serial reader is asynchronous.  A prompt that was already on screen can
    therefore land just after ``marker()`` and must not be mistaken for the
    prompt produced by the command being submitted.
    """
    wrapped_command = r"[\r\n]*".join(re.escape(char) for char in command)
    match = re.search(wrapped_command, text)
    if match is None:
        return None
    return text[match.end():]


def _wait_for_primary_any(
    session: SmokeSession,
    patterns: list[str],
    *,
    timeout: float,
    start_at: object,
    ignore_line_breaks: bool = False,
    command_echo: str | None = None,
) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = _primary_text_since(session, start_at)
        if command_echo is not None:
            text = _text_after_command_echo(text, command_echo)
            if text is None:
                time.sleep(0.05)
                continue
        for pattern in patterns:
            if pattern == SHELL_PROMPT_TOKEN:
                matched = _contains_shell_prompt(text)
            else:
                matched = text_contains_pattern(
                    text, pattern, ignore_line_breaks=ignore_line_breaks
                )
            if matched:
                return pattern
        proc = getattr(session, "proc", None)
        if proc is not None and proc.poll() is not None:
            raise RuntimeError(f"VM exited early with code {proc.returncode}")
        time.sleep(0.05)

    text = _primary_text_since(session, start_at)
    if command_echo is not None:
        text = _text_after_command_echo(text, command_echo)
        if text is None:
            raise TimeoutError(f"timeout waiting for command echo: {command_echo!r}")
    for pattern in patterns:
        if pattern == SHELL_PROMPT_TOKEN:
            matched = _contains_shell_prompt(text)
        else:
            matched = text_contains_pattern(
                text, pattern, ignore_line_breaks=ignore_line_breaks
            )
        if matched:
            return pattern
    raise TimeoutError(f"timeout waiting for patterns: {patterns!r}")


def run_cmd(
    session: SmokeSession,
    cmd: str,
    timeout: float,
    expect: str | list[str] | tuple[str, ...] | None = None,
    expect_optional: bool = False,
    expect_ignore_line_breaks: bool = False,
) -> None:
    mk = session.marker()
    session.send_line(cmd)
    if expect:
        try:
            if isinstance(expect, (list, tuple)):
                patterns = list(expect)
                patterns.append(SHELL_PROMPT_TOKEN)
                found = _wait_for_primary_any(
                    session,
                    patterns,
                    timeout=timeout,
                    start_at=mk,
                    ignore_line_breaks=expect_ignore_line_breaks,
                    command_echo=cmd,
                )
                if found == SHELL_PROMPT_TOKEN and not expect_optional:
                    raise RuntimeError(
                        f"command {cmd!r} returned to the shell before "
                        f"expected output {list(expect)!r}"
                    )
            elif expect_optional:
                _wait_for_primary_any(
                    session,
                    [expect, SHELL_PROMPT_TOKEN],
                    timeout=timeout,
                    start_at=mk,
                    ignore_line_breaks=expect_ignore_line_breaks,
                    command_echo=cmd,
                )
            elif expect_ignore_line_breaks:
                session.wait_for(
                    expect,
                    timeout=timeout,
                    start_at=mk,
                    ignore_line_breaks=True,
                )
            else:
                found = _wait_for_primary_any(
                    session,
                    [expect, SHELL_PROMPT_TOKEN],
                    timeout=timeout,
                    start_at=mk,
                    ignore_line_breaks=expect_ignore_line_breaks,
                    command_echo=cmd,
                )
                if found == SHELL_PROMPT_TOKEN:
                    raise RuntimeError(
                        f"command {cmd!r} returned to the shell before "
                        f"expected output {expect!r}"
                    )
        except TimeoutError:
            if not expect_optional:
                raise
            if _contains_shell_prompt(_primary_text_since(session, mk)):
                return
    if _contains_shell_prompt(_primary_text_since(session, mk)):
        return
    _wait_for_primary_any(
        session,
        [SHELL_PROMPT_TOKEN],
        timeout=timeout,
        start_at=mk,
        command_echo=cmd,
    )


def run_cmd_expect_prompt(
    session: SmokeSession,
    cmd: str,
    timeout: float,
    prompt: str,
    expect: str | None = None,
    require_command_echo: bool = False,
) -> None:
    mk = session.marker()
    session.send_line(cmd)
    if expect:
        session.wait_for(expect, timeout=timeout, start_at=mk)
    if require_command_echo:
        found = _wait_for_primary_any(session, [prompt, SHELL_PROMPT_TOKEN],
                                      timeout=timeout, start_at=mk, command_echo=cmd)
        if found == SHELL_PROMPT_TOKEN:
            raise RuntimeError(f"command {cmd!r} returned to the shell before editor prompt {prompt!r}")
    else:
        session.wait_for(prompt, timeout=timeout, start_at=mk)


def ensure_shell_after_login(session: SmokeSession, timeout: float, mode: str) -> str:
    if mode == "shell":
        return mode
    print("[info] desktop autostart detected; exiting to CLI for smoke commands")
    mk = session.marker()
    session.send_byte(0x9D)
    session.wait_for("[desktop] session stopped", timeout=timeout, start_at=mk)
    session.wait_for(">~> ", timeout=timeout, start_at=mk)
    return "shell"


def run_open_write(
    session: SmokeSession, filename: str, lines: list[str], timeout: float
) -> None:
    mk = session.marker()
    session.send_line(f"open {filename}")
    session.wait_for("open> ", timeout=timeout, start_at=mk)
    for line in lines:
        mk = session.marker()
        session.send_line(line)
        session.wait_for("open> ", timeout=timeout, start_at=mk)
    mk = session.marker()
    session.send_line(".wq")
    session.wait_for_any(["file saved", "arquivo salvo"], timeout=timeout, start_at=mk)
    _wait_for_primary_any(session, [SHELL_PROMPT_TOKEN], timeout=timeout,
                          start_at=mk, command_echo=".wq")


def wait_for_vm_exit(session: SmokeSession, timeout: float) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if session.proc is not None and session.proc.poll() is not None:
            return
        time.sleep(0.1)
    raise TimeoutError("timeout waiting VM process to exit")


def vm_has_exited(session: SmokeSession) -> bool:
    return session.proc is not None and session.proc.poll() is not None


def trigger_reboot(session: SmokeSession, timeout: float) -> bool:
    reboot_markers = ("Reiniciando...", "Rebooting...")
    for _ in range(4):
        if vm_has_exited(session):
            return True
        mk = session.marker()
        try:
            session.send_line("shutdown-reboot")
        except OSError:
            return vm_has_exited(session) or any(marker in session.tail() for marker in reboot_markers)
        try:
            session.wait_for_any(reboot_markers, timeout=8.0, start_at=mk)
            return True
        except RuntimeError as exc:
            if "code 0" in str(exc):
                return True
            raise
        except OSError:
            return vm_has_exited(session) or any(marker in session.tail() for marker in reboot_markers)
        except TimeoutError:
            if vm_has_exited(session):
                return True
            try:
                session.wait_for("> ", timeout=8.0, start_at=mk)
            except TimeoutError:
                if vm_has_exited(session):
                    return True
                pass
    return False


def trigger_poweroff(session: SmokeSession, timeout: float) -> bool:
    poweroff_markers = ("Desligando...", "Powering off...", "Apagando...")
    for _ in range(4):
        if vm_has_exited(session):
            return True
        mk = session.marker()
        try:
            session.send_line("shutdown-off")
        except OSError:
            return vm_has_exited(session) or any(marker in session.tail() for marker in poweroff_markers)
        try:
            session.wait_for_any(poweroff_markers, timeout=8.0, start_at=mk)
            try:
                wait_for_vm_exit(session, timeout=timeout)
            except TimeoutError:
                if any(marker in session.tail() for marker in poweroff_markers):
                    return True
                raise
            return True
        except RuntimeError as exc:
            if "code 0" in str(exc):
                return True
            raise
        except OSError:
            return vm_has_exited(session) or any(marker in session.tail() for marker in poweroff_markers)
        except TimeoutError:
            if vm_has_exited(session):
                return True
            try:
                session.wait_for("> ", timeout=8.0, start_at=mk)
            except TimeoutError:
                if vm_has_exited(session):
                    return True
                pass
    return False


def wait_and_send(session: SmokeSession, pattern: str, value: str, timeout: float) -> None:
    if pattern not in session.tail(1200):
        mk = session.marker()
        session.wait_for(pattern, timeout=timeout, start_at=mk)
    session.send_line(value)
