# Etapa 11E — IEEE 802.11 + WPA2-PSK/WPA3-SAE + RTL8821CE + VMware Workstation Linux Validation

Date: 2026-12-10. Owner: `CapyOS`. Local engineering slice on branch `feat/etapa11-vmware-linux-and-wifi`.

## Scope and architecture

This delivery completes the software 802.11 / WPA2-PSK / WPA3-SAE stack, Realtek RTL8821CE PCIe driver, ring-3 `capywpa` binary, and native Linux VMware Workstation 26.0.1 acceptance gates building on Etapa 11D (`docs/operations/etapa11d-acpi-s3-suspend-20261209.md`):

1. **IEEE 802.11 MAC & CCMP-128 (`wifi.h`, `wifi_80211.h`, `wifi_80211.c`, `wifi_ccmp.c`, `wifi_core.c`):**
   - Implements RSN IE parsing/serialization (WPA2-PSK, WPA2-PSK-SHA256, WPA3-SAE), Beacon/ProbeResponse scanning, Open & SAE Authentication frames, Association Request/Response, Deauthentication, and LLC/SNAP Ethernet II encapsulation/decapsulation (`ToDS`/`FromDS`).
   - Implements RFC 3610 AES-128-CCM (CCMP-128) encryption and decryption via BearSSL constant-time AES (`br_aes_ct_cbcenc_*`) with AAD masking and strict 48-bit packet-number (PN) replay protection (`-2` replay drop, `-1` MIC error with zeroized plaintext buffer).
   - Implements controller state machine (`wifi_scan`, `wifi_connect`, `wifi_disconnect`, `wifi_poll`, `wifi_poll_eth`, `wifi_send_eth`) with wipe-on-disconnect secret hygiene and L2 delivery callback integration (`net_stack_receive_frame`).

2. **WPA2-PSK, WPA3-SAE & EAPOL 4-Way Supplicant (`wifi_wpa.h`, `wpa_crypto.c`, `wpa3_sae.c`, `wpa_supplicant.c`):**
   - `wpa_crypto.c`: BearSSL-backed PBKDF2-HMAC-SHA1 (4096 iterations), IEEE 802.11i PRF-384, IEEE 802.11-2016 KDF-SHA256-384, HMAC-SHA1-128, RFC 4493 AES-128-CMAC, and RFC 3394 AES-128 Key Wrap/Unwrap with constant-time IV verification.
   - `wpa3_sae.c`: NIST P-256 (Group 19) Dragonfly Hunting-and-Pecking PWE derivation (`HMAC-SHA256` + `KDF-SHA256`) and BearSSL `br_ec_p256_m31` Commit/Confirm scalar/element exchange with reflection-attack and invalid-scalar rejection.
   - `wpa_supplicant.c`: Complete EAPOL-Key 4-way handshake (Msg 1..4) with monotonic replay counter validation, constant-time MIC verification (`HMAC-SHA1-128` for WPA2-PSK, `AES-128-CMAC` for WPA3-SAE / WPA2-SHA256), and RFC 3394 GTK KDE unwrapping.

3. **Realtek RTL8821CE PCIe Driver, Network Stack & CLI (`rtl8821ce.h`, `rtl8821ce.c`, `net_probe.h`, `net_probe.c`, `stack_driver.c`, `network_bootstrap.c`, `network_wifi.c`, `network.c`):**
   - Probes PCI class `0x02` subclass `0x80` for Realtek `0x10EC:0xC821` (RTL8821CE), `0xB822` (RTL8822BE), and `0xC822` (RTL8822CE), maps BAR2 MMIO, powers on the Realtek MAC FSM, initializes 16-entry RX/TX DMA rings, and reports unsupported PCIe wireless chips (e.g., Intel `iwlwifi`) fail-closed.
   - Adds `NET_NIC_KIND_WIFI_RTL8821CE` (`rtl8821ce-wifi`) strictly as a fallback behind wired NICs in `net_probe_first_supported()` so existing wired VMware E1000/VMXNET3, QEMU, and Hyper-V datapaths remain unchanged.
   - Adds shell commands `wifi-status`, `wifi-scan`, `wifi-connect`, and `wifi-disconnect` (localized PT/EN/ES, admin-gated connect/disconnect).

4. **Standalone Ring-3 Supplicant & Linux VMware Workstation Validation (`userland/bin/capywpa/capywpa.c`, `tools/scripts/smoke_x64_vmware_*.py`):**
   - Builds `build/userland/bin/capywpa/capywpa.elf` (`make capywpa-elf`) linking `capylibc`, freestanding `<string.h>`, BearSSL crypto objects, and the portable WiFi modules.
   - Ports `smoke_x64_vmware_installer_contract.py`, `smoke_x64_update_ab_contract.py`, `smoke_x64_vmware_installer.py`, `smoke_x64_vmware_acpi_power.py`, `smoke_x64_vmware_installer_no_uart.py`, and `smoke_x64_vmware_update_ab.py` to native Linux (`AF_UNIX` serial stream sockets, POSIX VMware binary lookup preserving symlink `argv[0]` via `os.path.abspath`, `/etc/vmware/vmnet8` paths, and `vmrun` exit code `255` tolerance) while preserving Windows named-pipe behavior.
   - Adds disposable `tools/scripts/smoke_x64_vmware_acpi_s3.py` (`--mode acpi-s3 | host-suspend`) and `tools/scripts/smoke_x64_vmware_wifi_cli.py`.
   - **VMware ACPI S3 observation:** Live testing on VMware Workstation 26.0.1 (`build 25688693`, `EFI2.7 64-bit`, `virtualHW.version = 22`) confirmed that VMware's UEFI DSDT omits `_S3_` even with `acpi.s3.disable = "FALSE"`, `chipset.onlineStandby = "TRUE"`, and `guestOS = "ubuntu-64"` (`power-status` reports `Suspend S3: unavailable (_S3 sleep object unavailable)`). Guest ACPI S3 (`power-suspend`) remains validated on QEMU/OVMF (`make smoke-x64-qemu-acpi-s3`), while VMware live suspend/resume without reboot + post-resume AHCI persistence passes via `smoke_x64_vmware_acpi_s3.py --mode host-suspend`.

## Validation

| Gate | Environment | Observed result |
|---|---|---|
| `make test-wifi` | Ubuntu 26.04.1 LTS (`gcc`, ASan+UBSan, `-Werror`) | **PASS** — `wifi_crypto_tests` (RFC 6070 PBKDF2-SHA1, RFC 4493 AES-CMAC, RFC 3394 Key Wrap/Unwrap, PRF-384/KDF-256, CCMP-128 + replay) and `wifi_wpa_stack_tests` (WPA2-PSK+DHCP over CCMP, WPA3-SAE P-256 Dragonfly+CCMP, wrong passphrase/MIC/replay negatives, fail-closed `rtl8821ce_probe`) |
| `make capywpa-elf` | `x86_64-linux-gnu-gcc` + `ld` | **PASS** — linked `build/userland/bin/capywpa/capywpa.elf` |
| `make -j8 test` | Ubuntu 26.04.1 LTS | **PASS** — full host unit suite, Python contracts, `test-acpi-power`, and `test-wifi` exited `0` |
| `make all64 iso-uefi manifest64` | Ubuntu 26.04.1 LTS | **PASS** — exit `0` |
| `make version-audit && python3 tools/scripts/audit_source_layout.py --strict` | Ubuntu 26.04.1 LTS | **PASS** — `current=0.13.1 extended=0.13.1+20261210`, `1724` files scanned, `Warnings: none` |
| `python3 tools/scripts/smoke_x64_vmware_installer_no_uart.py --iso build/CapyOS-Installer-UEFI.iso` | VMware Workstation 26.0.1 Linux | **PASS** — exit `0` |
| `python3 tools/scripts/smoke_x64_vmware_acpi_s3.py --mode host-suspend --verbose` | VMware Workstation 26.0.1 Linux | **PASS** — live `vmrun suspend hard` + `start nogui`, reconnected `AF_UNIX` serial without reboot, `/tmp/s3_before.txt` intact, `/tmp/s3_after.txt` verified after cold reboot |
| `python3 tools/scripts/smoke_x64_vmware_wifi_cli.py --verbose` | VMware Workstation 26.0.1 Linux | **PASS** — `wifi-status` (`WiFi adapter: unavailable`), `wifi-scan` fail-closed, `net-status` DHCP (`192.168.187.x`) |
| `python3 tools/scripts/smoke_x64_vmware_installer.py --iso build/CapyOS-Installer-UEFI.iso --module-profile basic` | VMware Workstation 26.0.1 Linux | **PASS** — multi-disk EFI+E1000+AF_UNIX serial install and 2 persistent reboots passed on freshly rebuilt ISO |
| `make smoke-x64-qemu-acpi-s3` | QEMU 10.2.1 + OVMF UEFI | **PASS** — `QMP SUSPEND` -> `system_wakeup` -> `WAKEUP` -> shell resume (`resumes=1`) + AHCI persistence after cold reboot |

### Built artifacts (`TOOLCHAIN64=host`)

| Artifact | Bytes | SHA-256 |
|---|---:|---|
| `build/capyos64.bin` | 8068736 | `dd2a8f827a37c318d1a2b88fca308244856ccf1b4d0a5f30272497b6f7a7a290` |
| `build/boot/uefi_loader.efi` | 210666 | `ed54984fad87a55e71b9916d3f0ae4dd3fa4109781b2ece68dd6ff8309f15cfe` |
| `build/manifest.bin` | 512 | `27c5cdb54d9989b261be9a257d1c8c64b60983bbaea12318c5117f0224a0000e` |
| `build/CapyOS-Installer-UEFI.iso` | 25440256 | `1a83157b0263bb998a67ff2f29a6dc2846c34579ac821cf875391e2175ab9c6b` |
| `build/userland/bin/capywpa/capywpa.elf` | 60280 | `ccdae044b160e387e33842182a4ce504bca4ec53ad70c43c4ae63150626af370` |

## Limits and open physical-hardware gates

- **Physical WiFi & battery/S3 hardware acceptance:** Live over-the-air RTL8821CE PCIe connection to a physical AP and bare-metal laptop ACPI battery + S3 validation remain pending physical hardware availability.
