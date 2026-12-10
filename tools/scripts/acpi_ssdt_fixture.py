#!/usr/bin/env python3
"""Pure-Python ACPI 6.6 SSDT binary generator for QEMU -acpitable validation.

Builds a valid checksummed SSDT exposing:
- \\_SB_.AC0_ (ACPI0003 AC adapter, _PSR -> 1)
- \\_SB_.BAT0 (PNP0C0A Control Method Battery, _STA=0x1F, _BIF, _BIX,
  and _BST reading live ICH9/q35 ACPI PM timer SystemIO port 0x0608)
- \\_SB_.TZ00 (ThermalZone, _TMP=3112 dK / 38.0 C, _CRT=3732 dK, _PSV=3532 dK)
"""
from __future__ import annotations

import argparse
import struct
from pathlib import Path


def encode_pkg_length(payload_len: int) -> bytes:
    """Encode an ACPI AML PkgLength covering the header bytes + payload_len."""
    if payload_len + 1 <= 63:
        return bytes([payload_len + 1])
    if payload_len + 2 <= 4095:
        total = payload_len + 2
        return bytes([0x40 | (total & 0x0F), (total >> 4) & 0xFF])
    if payload_len + 3 <= 1048575:
        total = payload_len + 3
        return bytes([0x80 | (total & 0x0F), (total >> 4) & 0xFF, (total >> 12) & 0xFF])
    total = payload_len + 4
    return bytes([
        0xC0 | (total & 0x0F),
        (total >> 4) & 0xFF,
        (total >> 12) & 0xFF,
        (total >> 20) & 0xFF,
    ])


def wrap_pkg(prefix: bytes, body: bytes) -> bytes:
    return prefix + encode_pkg_length(len(body)) + body


def aml_int(value: int) -> bytes:
    if value == 0:
        return b"\x00"
    if value == 1:
        return b"\x01"
    if value <= 0xFF:
        return bytes([0x0A, value])
    if value <= 0xFFFF:
        return b"\x0B" + struct.pack("<H", value)
    if value <= 0xFFFFFFFF:
        return b"\x0C" + struct.pack("<I", value)
    return b"\x0E" + struct.pack("<Q", value)


def aml_str(text: str) -> bytes:
    return b"\x0D" + text.encode("ascii") + b"\x00"


def aml_name(name4: str, value_aml: bytes) -> bytes:
    assert len(name4) == 4
    return b"\x08" + name4.encode("ascii") + value_aml


def aml_package(elements: list[bytes]) -> bytes:
    body = bytes([len(elements)]) + b"".join(elements)
    return wrap_pkg(b"\x12", body)


def aml_method(name4: str, arg_count: int, body: bytes) -> bytes:
    assert len(name4) == 4 and 0 <= arg_count <= 7
    inner = name4.encode("ascii") + bytes([arg_count]) + body
    return wrap_pkg(b"\x14", inner)


def build_battery_ssdt_aml() -> bytes:
    """Return raw AML bytecode for the battery/AC/thermal SSDT."""
    # OperationRegion(PMR0, SystemIO, 0x0608, 4)
    opreg = b"\x5B\x80" + b"PMR0" + bytes([0x01]) + aml_int(0x0608) + aml_int(4)
    # Field(PMR0, DWordAcc(3), NoLock) { PMTV, 32 }
    field = wrap_pkg(b"\x5B\x81", b"PMR0" + bytes([0x03]) + b"PMTV" + bytes([32]))

    # Device(AC0_) { Name(_HID, "ACPI0003") Name(_STA, 0x0F) Method(_PSR, 0) { Return(1) } }
    ac_body = (
        aml_name("_HID", aml_str("ACPI0003"))
        + aml_name("_STA", aml_int(0x0F))
        + aml_method("_PSR", 0, b"\xA4\x01")
    )
    ac_dev = wrap_pkg(b"\x5B\x82", b"AC0_" + ac_body)

    # Device(BAT0) { Name(_HID, EISA PNP0C0A = 0x0A0CD041) Name(_STA, 0x1F) ... }
    bif = aml_package([
        aml_int(0),          # Power Unit: mWh/mW
        aml_int(50000),      # Design Capacity
        aml_int(40000),      # Last Full Charge Capacity
        aml_int(1),          # Battery Technology: rechargeable
        aml_int(11400),      # Design Voltage (mV)
        aml_int(2000),       # Design Capacity of Warning
        aml_int(500),        # Design Capacity of Low
        aml_int(1),
        aml_int(1),
        aml_str("CAPYBAT0"),
        aml_str("0001"),
        aml_str("LION"),
        aml_str("CapyOS-Lab"),
    ])
    bix = aml_package([
        aml_int(0),          # Revision
        aml_int(0),          # Power Unit: mWh
        aml_int(50000),      # Design Capacity
        aml_int(40000),      # Last Full Charge Capacity
        aml_int(1),          # Technology
        aml_int(11400),      # Design Voltage
        aml_int(2000),       # Warning
        aml_int(500),        # Low
        aml_int(12),         # Cycle Count
        aml_int(98000),      # Accuracy
        aml_int(1000),       # Max sampling time
        aml_int(500),        # Min sampling time
        aml_int(500),        # Max averaging interval
        aml_int(250),        # Min averaging interval
        aml_int(100),        # Granularity 1
        aml_int(100),        # Granularity 2
        aml_str("CAPYBAT0"),
        aml_str("0001"),
        aml_str("LION"),
        aml_str("CapyOS-Lab"),
    ])
    # _BST reads live 24-bit PM timer at 0x0608:
    # ShiftRight(PMTV, 21, Local1)
    # And(Local1, 0x0F, Local1)
    # Multiply(Local1, 500, Local1)
    # Subtract(40000, Local1, Local1)
    # Store(Package(4){1, 8500, 0, 11100}, Local0)
    # Store(Local1, Index(Local0, 2, NullName))
    # Return(Local0)
    bst_body = (
        b"\x7A" + b"PMTV" + aml_int(21) + b"\x61"
        + b"\x7B\x61" + aml_int(0x0F) + b"\x61"
        + b"\x77\x61" + aml_int(500) + b"\x61"
        + b"\x74" + aml_int(40000) + b"\x61\x61"
        + b"\x70" + aml_package([aml_int(1), aml_int(8500), aml_int(0), aml_int(11100)]) + b"\x60"
        + b"\x70\x61\x88\x60" + aml_int(2) + b"\x00"
        + b"\xA4\x60"
    )
    bat_body = (
        aml_name("_HID", aml_int(0x0A0CD041))
        + aml_name("_STA", aml_int(0x1F))
        + aml_name("_BIF", bif)
        + aml_name("_BIX", bix)
        + aml_method("_BST", 0, bst_body)
    )
    bat_dev = wrap_pkg(b"\x5B\x82", b"BAT0" + bat_body)

    # ThermalZone(TZ00) { Method(_TMP) { Return(3112) } Name(_CRT, 3732) Name(_PSV, 3532) }
    tz_body = (
        aml_method("_TMP", 0, b"\xA4" + aml_int(3112))
        + aml_name("_CRT", aml_int(3732))
        + aml_name("_PSV", aml_int(3532))
    )
    tz_node = wrap_pkg(b"\x5B\x85", b"TZ00" + tz_body)

    sb_scope = wrap_pkg(b"\x10", b"\\_SB_" + opreg + field + ac_dev + bat_dev + tz_node)
    return sb_scope


def build_battery_ssdt_table() -> bytes:
    """Return a complete checksummed ACPI SSDT table."""
    aml = build_battery_ssdt_aml()
    total_len = 36 + len(aml)
    header = bytearray(struct.pack(
        "<4sIBB6s8sI4sI",
        b"SSDT",
        total_len,
        2,              # ACPI revision
        0,              # checksum placeholder
        b"CAPYOS",
        b"CAPYBAT ",
        1,
        b"CAPY",
        1,
    ))
    raw = bytearray(header + aml)
    raw[9] = (-sum(raw)) & 0xFF
    assert sum(raw) & 0xFF == 0
    return bytes(raw)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="Output SSDT .aml path")
    args = parser.parse_args()
    data = build_battery_ssdt_table()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(data)
    print(f"[ok] wrote ACPI SSDT fixture ({len(data)} bytes) to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
