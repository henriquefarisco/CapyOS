# CapyOS 0.11.5+20261130

Version `0.11.5+20261130` consolidates full Hyper-V Generation 2 runtime compatibility and Intel NVMe 64-bit BAR support on top of the validated ACPI foundation introduced in `0.11.4+20261117`.

## Changes

- **Post-ExitBootServices firmware retirement & VMBus transport**: Safe post-EBS transition (`kernel_complete_post_ebs_runtime`), multi-page GPADL construction, bounded VMBus offer wait/handshake, and Hyper-V Generation 2 timer/timebase calibration.
- **StorVSC SCSI block storage**: Added `storvsc_block` backend with 512-byte direct I/O and 4 KiB read-modify-write plus `UNIT ATTENTION` retry handling, enabling encrypted `DATA` volume persistence over Hyper-V VHDX/VHD controllers alongside VMware NVMe/AHCI.
- **Intel NVMe 64-bit BAR MMIO**: Added `vmm_map_mmio_range` support in `nvme.c` so 64-bit BARs mapped above 4 GiB work cleanly on Intel/modern chipsets.
- **NetVSC / RNDIS & WinNAT networking**: Increased NetVSC receive ring capacity to 256 slots, fixed RNDIS OID/data framing, and implemented `rndis_extract_normalized_frame` to repair/fail-close `WinNAT` TCP/UDP checksum offload mismatches while never forging invalid hardware checksums.
- **SynthHID input & UEFI RTC wall-clock**: Fixed Hyper-V keyboard/mouse input decoding, report ID parsing, and input polling alongside UEFI `GetTime()` RTC priority so wall-clock advances monotonically via `x64_timebase_ticks_100hz()` without touching privileged ISA CMOS I/O ports (`0x70/0x71`) on Gen2 firmware.
- **Wizard & CLI network bootstrap**: Wired automatic DHCP/runtime network readiness into `first_boot` module provisioning and `capy wizard`, plus diagnostic inspection in `network_diag`.
- **Unit & contract test integration**: Wired `test-efi-snp`, `test-rtc`, `test_rndis` checksum/VLAN tests, `test_storvsc_block`, `test_netvsc_datapath`, `test_timebase`, `uefi-kernel-load-contract-selftest`, and Hyper-V baseline Python tests into `make test` and CI release gates.

No package ABI, handoff layout, sibling repository pin (`CapyUI v2.27.0`, `CapyCodecs v0.1.1`, `modules-capyos-base-v3-r2`), disk format, or Ed25519 trust anchor changed. This release produces the standard 12-asset signed immutable bundle without a new migration bridge (`0.11.3` remains the historical bridge tag).

## Validation

- Host unit tests (`make test`), strict source layout audit (`audit_source_layout.py --strict`), version manifest audit (`audit_version_manifest.py`), ELF kernel/UEFI build, payload budget verification, and official ISO checksum verification run via `make release-check TOOLCHAIN64=elf`.
- Live Hyper-V Generation 2 desktop, SynthHID input, StorVSC storage persistence, and NetVSC/RNDIS DHCP + HTTPS module installation verified by [Hyper-V Gen2 evidence](../operations/hyperv-gen2-desktop-rede-20261129.md) and [Intel/Hyper-V baseline notes](../operations/intel-hyperv-baseline-20261119.md).
- Protected PR checks (`Lint`, `Release gates`, `QEMU ISO smoke`, `QEMU apps-basic-roundtrip`, `Analyze (c-cpp)`, `Analyze (python)`, `CodeQL`, `OSSF Scorecard`) and post-merge CI/CodeQL on `main` and `develop`.
