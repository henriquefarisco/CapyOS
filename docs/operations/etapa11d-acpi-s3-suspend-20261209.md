# Etapa 11D — ACPI S3 Suspend-to-RAM / Resume

Date: 2026-12-09. Owner: `CapyOS`. Local engineering slice on branch `feat/capyfs-v3-merkle-extents` (`5d03a57`, dirty).

## Scope and architecture

This delivery implements the ACPI S3 Suspend-to-RAM and warm-resume path building on Etapa 11A/11B/11C (`docs/operations/etapa11b-acpi-aml-battery-20261207.md`):

1. **FACS & PM1 Event Discovery (`acpi_tables.h`, `acpi_tables.c`):**
   - Extends `struct acpi_power_info` with `facs_address`, `pm1a_event`, `pm1b_event`, and `facs_valid`.
   - Parses `FIRMWARE_CTRL` / `X_FIRMWARE_CTRL`, validates the `FACS` signature (`length >= 64`), and validates `pm1a_event` / `pm1b_event` I/O registers fail-closed.
2. **S3 Planner & Runtime Orchestrator (`acpi_s3.h`, `acpi_s3.c`, `internal/acpi_s3_internal.h`, `acpi.c`):**
   - Extracts `_S3_` sleep package values (`slp_typa`, `slp_typb`), selects a safe conventional-RAM low wake page (`0x10000..0x8F000`) from the UEFI memory map, validates preconditions fail-closed, and programs `FACS` `Firmware_Waking_Vector` around suspend.
   - Exposes `acpi_s3_get_status()` and `acpi_s3_suspend()`, wiring `power-status` (`Suspend S3: ...`) and admin-gated `power-suspend` (`power_runtime_registry.c`).
3. **16->32->64 Wake Trampoline & CPU Context Save/Restore (`src/arch/x86_64/boot/s3_wake.S`):**
   - Provides the real-mode to protected-mode to long-mode wake stub (`x64_s3_wake_trampoline_start..end`) plus `x64_s3_enter_asm` and `x64_s3_resume_64`, restoring `CR0`/`CR3`/`CR4`, `GDT`, `IDT`, `TSS` (clearing busy bit), MSRs (`EFER`, `STAR`, `LSTAR`, `FMASK`, `FS_BASE`, `GS_BASE`, `KERNEL_GS_BASE`), FXSAVE state, callee-saved registers, `RSP`, and `RFLAGS`.
4. **Device & Timer Resume Hooks (`interrupts.c`, `platform_timer.c`, `ahci.c`):**
   - Adds `x64_interrupts_resume_pic()`, `x64_platform_timer_suspend()` / `x64_platform_timer_resume()`, and `ahci_resume()` (saving and restoring PCI `BAR5` / `PCI_COMMAND`, GHC AE, `CLB`/`FB`, and restarting/resetting SATA ports across S3 reset).

## Validation

All gates below executed and passed after the final edits (`TOOLCHAIN64=elf` with `x86_64-elf-gcc` 13.2.0 on Ubuntu 26.04.1 LTS):

| Gate | Environment | Observed result |
|---|---|---|
| `make -C CapyOS -j8 all64 TOOLCHAIN64=elf && make -C CapyOS iso-uefi manifest64 TOOLCHAIN64=elf` | Ubuntu 26.04.1 LTS (`x86_64-elf-gcc`) | **PASS** — exit `0` |
| `make -C CapyOS smoke-x64-qemu-acpi-s3 TOOLCHAIN64=elf` | QEMU 10.2.1 (`q35`, `-global ICH9-LPC.disable_s3=0`) + OVMF UEFI | **PASS** — `[ok] QMP observed SUSPEND event`, `[ok] QMP observed WAKEUP event`, `[ok] guest resumed to interactive shell without reboot`, post-resume `power-status` (`resumes=1`), `/tmp/s3_before.txt` intact, `/tmp/s3_after.txt` written via restored AHCI and verified after cold reboot |
| `make -C CapyOS smoke-x64-qemu-acpi-power smoke-x64-qemu-acpi-battery TOOLCHAIN64=elf` | QEMU 10.2.1 + OVMF UEFI | **PASS** — exit `0` |
| `make -C CapyOS test-acpi-power ACPI_TEST_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' TOOLCHAIN64=elf` | Host `gcc` (ASan + UBSan) | **PASS** — `[acpi-tables] 269 checks, 0 failures`, `[acpi-aml] 14 checks, 0 failures`, `[acpi-ec-bat] 41 checks, 0 failures`, `[acpi-s3] 37 checks, 0 failures`, `[taskbar-bat] 16 checks, 0 failures`, `test_acpi_ssdt_fixture.py` `Ran 3 tests OK`, `[uefi-acpi] 15 checks, 0 failures` |
| `make -C CapyOS -j8 test TOOLCHAIN64=elf` | Ubuntu 26.04.1 LTS | **PASS** — full host unit test suite (including `test_capyfs_migration_v2_to_v3` dual-mode synthetic & bundle paths) exited `0` |
| `python3 tools/scripts/audit_source_layout.py --repo CapyOS --strict` | Ubuntu 26.04.1 LTS | **PASS** — `1703` files scanned (`ahci.c` `891` lines), `Warnings: none`, exit `0` |

### Built artifacts (`TOOLCHAIN64=elf`)

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `build/capyos64.bin` | 7962128 | `ee5e6be12662148a46d0e853182da11fe68e49c725d2246df8b0db4f7372be1f` |
| `build/boot/uefi_loader.efi` | 210666 | `b16f67e2984fafe378a38ff13aa510341e4402d342c14134a15d9560c5d2427c` |
| `build/manifest.bin` | 512 | `a0c77cad3b3a73509ef2bb4f9c30b236e087b8601dba3af9d210d0c3180edccc` |
| `build/CapyOS-Installer-UEFI.iso` | 25333760 | `67ccb065e32d61e390025c6deddfb48f0651b37232251bcfc9d827319beaf1d0` |

## Limits and open hardware/hypervisor gates

- **VMware and physical-hardware S3 acceptance pending:** No VMware hypervisor (`vmrun` / `vmware`) is available on this Linux host, so official `VMware + UEFI + E1000` acceptance and bare-metal laptop S3 testing remain pending execution on a VMware-capable host.
