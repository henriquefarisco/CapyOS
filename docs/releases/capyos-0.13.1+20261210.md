# CapyOS 0.13.1+20261210

A versão `0.13.1+20261210` entrega a **Etapa 11E** (stack IEEE 802.11, WPA2-PSK/WPA3-SAE, CCMP-128, driver PCIe RTL8821CE, CLI `wifi-*` e supplicant ring-3 `capywpa`) juntamente com o port nativo dos gates VMware Workstation 26.0.1 para Linux, preservando integralmente as ABIs `capyos-base-v3`, `capy-ui-widget v2.22`, `capy-ui-desktop-session v1`, `capy-browser-core v1` e `capy-ai-core 0`.

## Destaques desta entrega

- **Etapa 11E — Stack IEEE 802.11 + CCMP-128 + WPA2-PSK / WPA3-SAE (`src/net/wifi/`):**
  - Parsing/serialização de frames de gerenciamento 802.11 (`Beacon`, `Probe`, `Auth`, `Assoc`, `Deauth`), RSN IE (`WPA2-PSK`, `WPA2-PSK-SHA256`, `WPA3-SAE`) e encapsulamento LLC/SNAP ↔ Ethernet II.
  - Cifra autenticada **CCMP-128** (RFC 3610 AES-128-CCM via BearSSL) com proteção anti-replay estrita por Packet Number (PN) de 48 bits.
  - Criptografia portável via BearSSL (`PBKDF2-HMAC-SHA1`, `PRF-384`, `KDF-SHA256-384`, `HMAC-SHA1-128`, `AES-128-CMAC` RFC 4493, `AES-128 Key Wrap/Unwrap` RFC 3394), autenticação **WPA3-SAE Dragonfly** sobre NIST P-256 (`br_ec_p256_m31`) e máquina de estados **EAPOL-Key 4-Way Handshake** com unwrap de GTK KDE.
- **Driver PCIe Realtek RTL8821CE & CLI (`rtl8821ce.c`, `net_probe.c`, `network_wifi.c`):**
  - Sonda PCIe `0x10EC:0xC821/B822/C822` com mapeamento BAR2 MMIO, inicialização DMA RX/TX, diagnóstico honesto de chips WiFi não suportados e fallback na stack de rede apenas atrás das NICs cabeadas.
  - Novos comandos no `capysh`: `wifi-status`, `wifi-scan`, `wifi-connect` e `wifi-disconnect`.
- **Supplicant ring-3 `capywpa` (`userland/bin/capywpa/capywpa.c`):**
  - Binário ELF64 estático (`make capywpa-elf`) reutilizando diretamente os módulos portáveis WiFi + BearSSL.
- **Port nativo VMware Workstation Linux (`AF_UNIX`) e novos gates (`tools/scripts/`):**
  - Runners `smoke_x64_vmware_*.py` compatíveis com Linux (`AF_UNIX` serial sockets + preservação de symlink para `appLoader`) e Windows (`\\.\pipe\...`).
  - Novos gates `smoke_x64_vmware_acpi_s3.py` (`--mode acpi-s3 | host-suspend`) e `smoke_x64_vmware_wifi_cli.py`, validados ao vivo no VMware Workstation 26.0.1 Linux.

## Limites e pendências documentadas

- **VMware Workstation UEFI `_S3_`:** o firmware UEFI do VMware Workstation 26.0.1 (`EFI2.7 64-bit`, `virtualHW.version = 22`) omite o objeto ACPI `_S3_` no DSDT mesmo com `acpi.s3.disable = "FALSE"` e `chipset.onlineStandby = "TRUE"`; assim, `power-suspend` ACPI S3 guest permanece comprovado em QEMU/OVMF (`smoke-x64-qemu-acpi-s3`), enquanto suspensão/retomada viva com persistência AHCI no VMware passa via `--mode host-suspend`.
- **Hardware físico real:** conexão over-the-air em hardware PCIe RTL8821CE físico e testes bare-metal de bateria/S3 em laptop seguem pendentes de disponibilidade de hardware físico.
- A promoção pública final desta release continua dependendo da assinatura offline Ed25519 do operador sobre `release-artifacts.sha256` / `latest.ini`.
