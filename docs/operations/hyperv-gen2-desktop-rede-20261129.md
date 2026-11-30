# Desktop e rede em Hyper-V Gen2

Em 29 de novembro de 2026 o CapyOS iniciou o desktop em dois boots independentes no Hyper-V do host Intel. O teste usou uma VM Gen2, 2 vCPUs, 1 GiB fixo, Secure Boot desligado e disco SCSI virtual. A instalação Full baixou os pacotes do índice oficial remoto. A versão pública e os contratos dos pacotes permaneceram os mesmos.

| Verificação | Evidência |
|---|---|
| Rede no Default Switch | NetVSC nativo, DHCP com concessão e DNS para github.com. O comando `pkg-fetch` atualizou o catálogo pela rede nos dois boots. |
| Pacotes | Os oito nomes e versões do catálogo coincidiram com o inventário instalado nos dois boots, incluindo `org.capyos.ui.desktop-session` 2.27.0 e `org.capyos.ui.widget-core` 2.27.0. O login abriu o desktop e as três músicas estavam disponíveis. |
| Disco | O StorVSC montou DATA. Após desligar e ligar a VM, o segundo boot releu o marcador gravado e sincronizado no primeiro. |
| Entrada | O host enviou `net-gw` pelo teclado sintético. A COM1 registrou a resposta do convidado com o gateway 172.27.112.1. |
| Controle com o switch WSL deste host | Mesmo kernel e mesmo disco de origem. O canal NetVSC abriu, mas o cliente DHCP terminou sem oferta nos dois boots (erro −3), com o endereço de fallback 10.0.2.15. |

A VM existente `CapyOS` estava ligada ao switch WSL. A configuração do adaptador foi alterada para o Default Switch com a VM desligada e conferida por ID. O firmware colocava o DVD antes do disco instalado. O VHDX foi recolocado em primeiro lugar e o DVD permaneceu disponível. Uma cópia isolada do disco existente chegou ao login com DATA em StorVSC e o backend NetVSC pronto, sem enviar credenciais. A conferência de pacotes após login foi feita nas instalações descartáveis. O SHA-256 do kernel no slot A de uma cópia do disco existente coincidiu com o kernel anterior às correções usado no primeiro ensaio Full. Nesse ensaio, esse kernel já conseguiu baixar os módulos no Default Switch.

O instalador e o serviço de pacotes agora exigem uma concessão em modo DHCP. No caminho de firmware EFI SNP, o driver habilita os filtros unicast e broadcast, verifica o resultado e só reutiliza o buffer de transmissão quando o firmware devolve o próprio buffer. O teste do driver cobre a rejeição do filtro e a devolução atrasada do buffer. O caminho nativo exercitado no Hyper-V foi NetVSC.

Os logs dos dois boots e da instalação Full estão em `build/ci/hyperv/f6927c4cacfd406787eb95122757f8bc/`. O controle com o switch WSL está em `build/ci/hyperv/14bb8f5eefb44583ae26101443d13fed/`. A configuração da VM existente foi conferida em `build/ci/gen2-correct-existing-switch.json`. Os testes do host, a instalação Full em QEMU e o teste de regressão em VMware estão em `build/ci/gen2-snp-suite.log`, `build/ci/gen2-snp-qemu.log` e `build/ci/gen2-snp-vmware.manifest`.

## Instalação a partir da ISO

A ISO de SHA-256 `610157237879c5a01c17920a73a94cf17b71b82e079a4dd1762fd99fe91cf003` inicializou pelo DVD da VM Gen2 e instalou em um único VHDX fixo vazio de 2 GiB. O instalador revalidou a identidade e a capacidade do destino antes da confirmação. O teste removeu o DVD, iniciou pelo disco e completou o perfil Full com o índice oficial. Nos dois boots seguintes o desktop iniciou e os oito pacotes, DHCP, DNS e persistência passaram. O segundo boot também aceitou o comando digitado pelo teclado sintético. A chave de recuperação foi transferida em memória e ocultada nos logs.

A execução completa está em `build/ci/hyperv/fec68757e76a4c63bc7ef9d0a529015d/`. Os arquivos `iso.log`, `install.log`, `boot1.log` e `boot2.log` cobrem instalação, ativação e uso. Para repetir em PowerShell elevado, na raiz do repositório:

```powershell
.\tools\scripts\capture_hyperv_gen2_boot.ps1 -InstallerIso .\build\CapyOS-Installer-UEFI.iso
```

## Resumo técnico das correções Hyper-V Gen2 e cobertura de testes

- **VMBus e pós-EBS**: aposentadoria explícita de serviços de firmware (`efi_block`, `efi_snp`, `rtc_sync_efi_time`, `efi_reset_system`) pós-`ExitBootServices`, páginas SynIC/monitor alinhadas em 4 KiB, `CHANNELMSG_UNLOAD` na reconexão do barramento, leitura de anel resiliente a visibilidade parcial e sinalização garantida no anel de envio quando `interrupt_mask == 0`.
- **StorVSC persistente**: faixas GPADL isoladas por consumidor VMBus (`0x000E1000..0x000E4FFF`), cache multi-offer, varredura de até 64 LUNs em `storvsc_block` e aceitação de `SRB_STATUS_DATA_OVERRUN` (`0x12`) com `scsi_status == 0`.
- **NetVSC / RNDIS / Default Switch**: buffer GPADL RX ampliado para `1 MiB` (fallback `256 KiB` / `96 KiB`), fila RX de 256 quadros para rajadas TCP/HTTPS, filtro RNDIS `DIRECTED | ALL_MULTICAST | BROADCAST` (`0x0D`), normalização de *Per-Packet-Info* `TCPIP_CHKSUM_PKTINFO` (`WinNAT` checksum offload sem enfraquecer validação *fail-closed*) e remoção de tag de prioridade `802.1p` (`VLAN 0`), além de bloqueio de `EFI_SNP` quando `hyperv_detect()` está ativo e suporte a filtro multicast/reciclagem de buffer em `efi_snp`.
- **Relógio UEFI/TLS e wizard de pacotes**: `rtc_read()` prioriza o relógio UEFI monotonicamente avançado (`100 Hz`) para validação X.509 no BearSSL sem depender de CMOS legado; `networkd`, `modules.c` e `capy wizard` / `pkg-*` executam promoção `NetVSC` e aquisição DHCP (`2500–3500 ms`) antes de baixar pacotes.
- **Gates unitários vinculados ao `make test` e CI**: `test_vmbus_ring.c`, `test_netvsc_control.c`, `test_netvsc_datapath.c`, `test_rndis.c`, `test_storvsc_block.c`, `test_block_error.c`, `test_timebase.c`, `test-efi-snp`, `test-rtc`, `hyperv-baseline-evidence-selftest` e `uefi-kernel-load-contract-selftest`.
