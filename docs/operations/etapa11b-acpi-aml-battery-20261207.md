# Etapa 11B + 11C — Bounded ACPI AML Evaluator, EC / Battery / AC / Thermal Readout, and CapyUI Tray Integration

Date: 2026-12-07. Owners: `CapyOS` + `CapyUI`. Local engineering slice on branch `feat/capyfs-v3-merkle-extents` (`5d03a57`, dirty) + `CapyUI` `main` (`0fed391`, dirty), not a public release.

## Scope and architecture

This delivery implements the bounded ACPI 6.6 AML evaluation provider and live system-tray integration defined as the next slice after Etapa 11A (`docs/operations/etapa11-acpi-power-20261117.md`):

1. **Extended ACPI Table Discovery (`acpi_tables.h`, `acpi_tables.c`):**
   - Discovers and checksum-validates up to `16` `SSDT` tables (`ACPI_MAX_SSDTS`) and an optional `ECDT` table (`acpi_ecdt_info`) alongside `FADT`/`DSDT`.
   - Corrupt `SSDT`s or malformed `ECDT`s are rejected fail-closed without poisoning valid `FADT`/`DSDT` tables.
2. **Bounded, Allocation-Free ACPI 6.6 AML Indexer & Evaluator (`acpi_aml.h`, `acpi_aml.c`, `acpi_aml_eval.c`):**
   - Indexes `Scope`, `Device`, `ThermalZone`, `Processor`, `PowerRes`, `Name`, `Method`, `OperationRegion`, `Field`, `IndexField`, and `Alias` across `DSDT + SSDT`s (`ACPI_AML_MAX_NODES = 1024`, `ACPI_AML_MAX_TABLES = 17`) using table-relative offsets (no cached firmware pointers across CR3 switches).
   - Evaluates methods and fields with strict static budgets (`ACPI_AML_MAX_STEPS = 4096`, `ACPI_AML_MAX_CALL_DEPTH = 8`, `ACPI_AML_MAX_PKG_ELEMS = 24`), supporting `SystemIO`, `EmbeddedControl`, and fail-closed `SystemMemory` (mapped only via `map_firmware`), while rejecting hardware writes and infinite loops/divide-by-zero fail-closed.
3. **Read-Only ACPI Embedded Controller (`acpi_ec.h`, `acpi_ec.c`):**
   - Discovers EC ports from validated `ECDT` or `PNP0C09` `_CRS` (`I/O Port 0x47` / `Fixed I/O 0x4B` with End Tag `0x79`) and executes bounded `IBF`/`OBF`/`RD_EC (0x80)` polling with floating-bus (`0xFF`) detection and injectable I/O hooks for deterministic host testing.
4. **Power Device Providers & Live System Tray (`acpi_power_devices.h`, `acpi_power_devices.c`, `acpi.c`, `kernel_boot_stages.c`, `power_runtime_registry.c`, `CapyUI/src/desktop/{desktop.c,taskbar.c,taskbar_display_list.c}`):**
   - Evaluates `ACPI0003` (`_STA`, `_PSR`), `PNP0C0A` (`_STA` bit `0x10` battery presence, `_BIX`/`_BIF`, `_BST` rejecting simultaneous charging+discharging bits), and `ThermalZone` (`_TMP`, `_CRT`, `_HOT`, `_PSV` within `-100.0 C .. +200.0 C`).
   - Missing hardware is always reported as unavailable (`power-status` and boot `[acpi]` log), never fabricated.
   - `desktop_update_tray` appends `|bat:<pct>%[+|!|=]` via `acpi_power_format_tray_badge` only when real battery hardware is present and `status_valid == 1`; when no battery is present, the tray remains net-only (`net-on`/`net-wait`/`net-off`) without visual or layout regression.

## Validation

All gates below executed and passed after final edits:

| Gate | Environment | Observed result |
|---|---|---|
| `make test-acpi-power ACPI_TEST_FLAGS=-fsanitize=address,undefined TOOLCHAIN64=elf` | WSL2 Ubuntu (`gcc`, ASan+UBSan) | **PASS** — `acpi_power_tests` `[acpi-tables] 269 checks, 0 failures`; `acpi_aml_tests` `[acpi-aml] 14 checks, 0 failures`; `acpi_ec_battery_tests` `[acpi-ec-bat] 41 checks, 0 failures`; `taskbar_battery_tray_tests` `[taskbar-bat] 16 checks, 0 failures`; `test_acpi_ssdt_fixture.py` `Ran 3 tests OK`; `uefi_acpi_tests` `[uefi-acpi] 15 checks, 0 failures` |
| `make -C CapyUI validate lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include` | WSL2 Ubuntu (`cc -std=c11 -Wall -Wextra -Werror -pedantic`) | **PASS** — `348` widget contract checks, decoupling check, desktop logout & media contracts, full desktop-session syntax check |
| `make -C CapyOS -j8 all64 iso-uefi manifest64 TOOLCHAIN64=elf` | WSL2 Ubuntu (`x86_64-elf-gcc`) | **PASS** — exit `0` |
| `make -C CapyOS -j8 test TOOLCHAIN64=elf` | WSL2 Ubuntu | **PASS** — full repository host test suite exited `0` |
| `python CapyOS/tools/scripts/audit_source_layout.py --repo CapyOS --strict` | Windows Python | **PASS** — `1713` files scanned, `Warnings: none`, exit `0` |
| `python CapyOS/tools/scripts/audit_version_manifest.py` | Windows Python | **PASS** — `current=0.12.1 extended=0.12.1+20261202`, exit `0` |
| `make smoke-x64-qemu-acpi-power TOOLCHAIN64=elf` (hardware absent) | WSL2 QEMU 10.2.1 + OVMF | **PASS** — 2 cold boots, setup, `AML provider: ready (DSDT + 0 SSDT)`, honest `Battery: unavailable`, `Thermal: unavailable`, persistence & clean shutdown |
| `make smoke-x64-qemu-acpi-battery TOOLCHAIN64=elf` (`-acpitable` SSDT) | WSL2 QEMU 10.2.1 + OVMF | **PASS** — 2 boots: `AML provider: ready (DSDT + 1 SSDT)`, `AC adapter: online`, live updating `SystemIO` `0x0608` battery (`98% (rem 39000 mWh)` -> `94% (rem 37500 mWh)` on boot 1; `91% (rem 36500 mWh)` -> `98% (rem 39000 mWh)` on boot 2), `Tray battery badge: bat:...`, `Thermal 0: 38.0 C (crit 100.0 C)`, persistence passed |
| `smoke_x64_vmware_acpi_power.py` (`build/etapa11b-power/vmware/acpi11b.vmx`) | Windows VMware Workstation + UEFI + E1000 | **PASS** — 2 cold boots, `AML provider: ready (DSDT + 0 SSDT)`, `AC adapter: present (status unavailable)`, honest `Battery: unavailable`, `Thermal: unavailable`, zero faults, `vmrun list` -> `Total running VMs: 0` |

### Built artifacts (`TOOLCHAIN64=elf`)

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `build/capyos64.bin` | 7920320 | `9D6C91A4296CAD68678B784DC7954EAFA562752910077C9BCF569521DEFE4AD2` |
| `build/boot/uefi_loader.efi` | 210154 | `BEC461D63B0B87AC5E9BBDB8540670AA2264A66C95DEA5296EA85C0311D32FDB` |
| `build/manifest.bin` | 512 | `9563C892D75DD7AB7125AEA27C4C4DCCECD90F3FC56A48918ED9215E669331C3` |
| `build/CapyOS-Installer-UEFI.iso` | 25292800 | `037A48E03B6B4D21B74DAB22E9063997364F426D748E4CD9BC5B1FEFB03F9BB6` |

## Limits and remaining Etapa 11 work

- **Physical real-hardware battery test deferred/bypassed:** VMware Workstation virtual hardware does not expose an ACPI `PNP0C0A` battery device; live desktop tray rendering of `bat:...` was verified through `taskbar_battery_tray_tests` (display-list + software fallback) while live AML battery/AC/thermal readout was verified in QEMU with `-acpitable` SSDT reading real `SystemIO` port `0x0608`. By explicit operator decision (`2026-12-07`), physical laptop/battery hardware testing is **bypassed/deferred for now** and tracked as an open physical-hardware pending check (never fabricated as passed).
- **Still open in Etapa 11:** 802.11 WiFi stack + WPA2/WPA3 supplicant (`smoke-x64-vmware-wifi-dhcp-roundtrip`) and ACPI S3 Suspend-to-RAM / resume path. Etapa 12 remains blocked.
- **Workspace hygiene:** Pre-existing dirty worktrees (`feat/capyfs-v3-merkle-extents`, `CapyUI`, `CapyAI`) and version manifests remain preserved and uncommitted.
