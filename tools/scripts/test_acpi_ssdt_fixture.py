#!/usr/bin/env python3
"""Unit tests for the pure-Python ACPI SSDT fixture generator."""
from __future__ import annotations

import struct
import tempfile
import unittest
from pathlib import Path

from acpi_ssdt_fixture import build_battery_ssdt_aml, build_battery_ssdt_table, encode_pkg_length


class AcpiSsdtFixtureTests(unittest.TestCase):
    def test_pkg_length_encoding_boundaries(self) -> None:
        self.assertEqual(encode_pkg_length(10), b"\x0B")
        self.assertEqual(encode_pkg_length(62), b"\x3F")
        p2 = encode_pkg_length(63)
        self.assertEqual(len(p2), 2)
        self.assertEqual(p2[0] & 0x30, 0)
        total2 = (p2[0] & 0x0F) | (p2[1] << 4)
        self.assertEqual(total2, 65)

    def test_ssdt_header_checksum_and_devices(self) -> None:
        table = build_battery_ssdt_table()
        sig, length, rev = struct.unpack("<4sIB", table[:9])
        self.assertEqual(sig, b"SSDT")
        self.assertEqual(length, len(table))
        self.assertEqual(rev, 2)
        self.assertEqual(sum(table) & 0xFF, 0)
        aml = build_battery_ssdt_aml()
        self.assertEqual(table[36:], aml)
        for token in (b"\\_SB_", b"PMR0", b"PMTV", b"AC0_", b"ACPI0003", b"BAT0", b"TZ00"):
            self.assertIn(token, aml)

    def test_writes_file_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "ssdt.aml"
            out.write_bytes(build_battery_ssdt_table())
            self.assertTrue(out.is_file())
            self.assertGreater(out.stat().st_size, 100)


if __name__ == "__main__":
    unittest.main()
