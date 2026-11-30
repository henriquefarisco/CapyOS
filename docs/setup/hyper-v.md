# Guia Hyper-V para CapyOS (Gen2 UEFI)

Status atual:

- `Hyper-V Geracao 2` (`UEFI/GPT/x86_64`) possui compatibilidade validada ponta a ponta para VMBus, `StorVSC` (`DATA` persistente), `NetVSC`/RNDIS (DHCP, DNS e HTTPS no Default Switch), `SynthHID` (teclado e mouse) e desktop CapyUI completo a partir da ISO oficial
- o caminho oficial de release/automação CI externa continua sendo `VMware` em `UEFI` com `E1000` (enquanto o host Hyper-V Windows local não possui gate automatizado não-elevado na esteira)
- o baseline operacional fica em `docs/operations/hyperv-gen2-baseline-runbook.md` e a evidência validada em `docs/operations/hyperv-gen2-desktop-rede-20261129.md`

O fluxo `BIOS/MBR` (Geracao 1) esta descontinuado para build, boot e release.

## 1) VM recomendada

### Criar VM
- Geracao: `2`
- Memoria: `512 MiB` ou `1 GiB` com memoria dinamica desabilitada
- Secure Boot: desabilitado (`BOOTX64.EFI` ainda nao e assinado)

### Rede

No Windows deste laboratório, conecte o adaptador sintético ao **Default Switch**.
O perfil **Completo** usa DHCP e baixa os módulos do repositório oficial. O
desktop abre após a reinicialização. Para conferir uma instalação existente,
`net-dump-runtime` mostra o driver e a concessão DHCP, `net-resolve github.com`
testa o DNS e `pkg-list --installed` lista os pacotes persistidos.
No switch `WSL (Hyper-V firewall)`, o convidado chegou a abrir o canal
NetVSC, mas ficou sem receber oferta DHCP nos dois boots.
[Validação no Hyper-V](../operations/hyperv-gen2-desktop-rede-20261129.md).

- `Geracao 2` usa somente `Network Adapter` sintetico (`NetVSC/VMBus`) na
  trilha suportada.
- `Legacy Network Adapter` nao entra no fluxo `Gen2`; se voce estiver usando
  `tulip-2114x`, isso ja e um laboratorio `Gen1`/legado fora do suporte atual.
- Para rede em `Hyper-V Gen2`, capture sempre:
  - `runtime-native show`
  - `net-status`
  - `net-dump-runtime`
  - log serial completo do boot ate o login

### Preflight do host
- A coleta do host Hyper-V exige PowerShell elevado.
- Script recomendado no host Windows:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\scripts\hyperv_host_preflight.ps1 -Name CapyOSGen2 -IncludeEvents
```

- O script exporta `build/hyperv-preflight/hyperv-preflight.json` e
  `build/hyperv-preflight/hyperv-preflight.txt` com:
  - estado do host/VM
  - geracao da VM
  - `Secure Boot`
  - memoria dinamica
  - NICs sinteticas configuradas
  - discos/DVD/COM
  - eventos `Hyper-V-Worker` e `VMMS` quando `-IncludeEvents` for usado

### Disco
- Provisione a imagem de origem em VHD fixo. Para o boot Gen2, converta uma cópia para VHDX fixo e conecte o VHDX em SCSI.
- O fluxo oficial usa provisionamento GPT/ESP/BOOT/DATA via script.

## 2) Provisionar disco GPT no WSL

No WSL, dentro do repositorio:

```bash
cd /mnt/d/Projetos/CapyOS
make iso-uefi
python3 tools/scripts/provision_gpt.py \
  --img '/mnt/c/ProgramData/Microsoft/Windows/Virtual Hard Disks/CapyOSGen2.vhd' \
  --bootx64 build/boot/uefi_loader.efi \
  --kernel build/capyos64.bin \
  --auto-manifest \
  --allow-existing \
  --confirm
```

Opcao PowerShell:

```powershell
wsl -e bash -lc "cd /mnt/d/Projetos/CapyOS && make iso-uefi && python3 tools/scripts/provision_gpt.py --img '/mnt/c/ProgramData/Microsoft/Windows/Virtual Hard Disks/CapyOSGen2.vhd' --bootx64 build/boot/uefi_loader.efi --kernel build/capyos64.bin --auto-manifest --allow-existing --confirm"
```

Notas:
- nao precisa `sudo`
- confirme que `--img` aponta para a imagem de origem descartável e desconectada
- se optar por `--volume-key`, o script agora exige
  `--allow-plain-volume-key` para deixar explicito que isso e apenas de
  laboratorio/smoke
- depois do provisionamento, valide a imagem:

```bash
cd /mnt/d/Projetos/CapyOS
make inspect-disk IMG='/mnt/c/ProgramData/Microsoft/Windows/Virtual Hard Disks/CapyOSGen2.vhd'
```

Em PowerShell elevado, o coletor converte a origem para um VHDX novo,
cria uma VM Gen2 e recolhe a saída da COM1 e dos comandos. A configuração
da VM é removida ao final. Logs ficam em `build/ci/hyperv/<id>/`.

```powershell
.\tools\scripts\capture_hyperv_gen2_boot.ps1 -BaseVhd .\build\compat-intel-hyperv\base.vhd
```

## 3) Boot esperado

- Após instalar pela ISO, coloque o disco SCSI instalado em primeiro lugar na ordem de boot do firmware. O DVD pode ficar em segundo lugar.
- Comportamento esperado:
  - loader UEFI transfere para o kernel x64
  - o runtime detecta e monta o volume `DATA`
  - first boot, login e shell aparecem sem depender de COM
  - arquivos e usuarios persistem apos reboot

Para preparar o baseline manual de Hyper-V Gen2:

```bash
cd /mnt/d/Projetos/CapyOS
make smoke-x64-hyperv-boot IMG='/mnt/c/ProgramData/Microsoft/Windows/Virtual Hard Disks/CapyOSGen2.vhd'
```

Esse alvo compila, provisiona o VHD e imprime os passos manuais do runbook.
Ele termina como pendente enquanto a coleta externa nao for anexada.

Para smoke automatizado da trilha oficial VMware/QEMU:

```bash
cd /mnt/d/Projetos/CapyOS
make smoke-x64-cli
```

## 4) Uso da ISO

Este e o artefato oficial para distribuicao e instalacao inicial:

```bash
cd /mnt/d/Projetos/CapyOS
make iso-uefi
```

- Anexe `build/CapyOS-Installer-UEFI.iso` como DVD SCSI na VM Gen2.
  Esse e o nome oficial atual do artefato ISO UEFI.
- A ISO UEFI usa El Torito apontando para `EFI/BOOT/efiboot.img`.
- O repositorio inclui smoke ponta a ponta da ISO oficial para a trilha
  suportada:

```bash
cd /mnt/d/Projetos/CapyOS
make smoke-x64-iso
```

- Esse smoke cobre instalacao, reboot pelo disco, login e persistencia.
- `Hyper-V Gen2` nao e backend certificado de release nesta fase.
- Qualquer verificacao nesse ambiente deve ser tratada como laboratorio
  adicional, nunca como criterio de compatibilidade oficial.
- Durante o boot hibrido em `Hyper-V Gen2`, o kernel mantem `EFI ConIn` como
  caminho principal. Depois do `ExitBootServices`, o `VMBus keyboard` e
  promovido de forma controlada, com retentativa limitada e fallback
  automatico se o canal degradar.

## 5) Troubleshooting rapido

- `The boot loader failed.`: geralmente `Secure Boot` habilitado.
- Sem video: confirmar VM `Geracao 2` e boot UEFI pelo disco provisionado.
- Sem persistencia:
  - rodar `make inspect-disk IMG=<seu-disco>`
  - rodar `make smoke-x64-cli` e comparar os logs de `boot1` e `boot2`
- Teclado inconsistente:
  - confirmar que a VM esta usando Geracao 2
  - validar layout no sistema com `config-keyboard show`
  - usar `info` para inspecionar `input.mode`, `ps2=` e `hyperv=`
- Rede sintetica parada:
  - confirmar que a VM esta em `Geracao 2` com `Network Adapter`
  - coletar `runtime-native show`, `net-status`, `net-dump-runtime`
  - registrar se `vmbus=` esta em `off|hypercall|synic|contact|offers`
  - registrar se `stage=` esta em `offers|channel|control|ready|failed`
  - exportar o log serial completo antes de repetir qualquer tentativa manual

### Mapa rapido de estagios Hyper-V

| Sinal | Leitura pratica | Proximo foco |
| --- | --- | --- |
| `vmbus=off` | guest nao entrou no trilho Hyper-V/VMBus | confirmar que a VM e `Gen2`, que o guest detectou Hyper-V e que o build atual realmente contem a trilha nativa |
| `vmbus=hypercall` | pagina de hypercall preparada, mas `SynIC` ainda nao estabilizou | revisar inicializacao minima do barramento e sinais de bootstrap hibrido |
| `vmbus=synic` | `SynIC` pronto, mas sem contato completo com o `VMBus` | olhar handshake de contato e telemetria serial do `VMBus` |
| `vmbus=contact` | tentativa de contato feita, offers ainda nao foram cacheadas | focar em `REQUESTOFFERS`, tempo de espera e mensagens de transporte |
| `vmbus=offers` + `stage=offers` | offer sintetica apareceu, mas o controlador ainda nao abriu canal | revisar gate: `StorVSC` antes de `ExitBootServices`, `NetVSC` so depois de storage nativo estavel |
| `stage=channel` | canal abriu, handshake de controle ainda nao fechou | focar em `NetVSP/RNDIS`, `relid`, `connection_id`, timeout e resultado final |
| `stage=control` | canal e controle ativos, mas o runtime ainda nao ficou pronto | revisar negociacao final do `NetVSC`, modo `ready`, DHCP e promocao do backend |
| `stage=ready` | backend sintetico pronto | validar `net-mode dhcp`, `net-resolve example.com`, `hey gateway` |
| `stage=failed` | runtime degradou para passivo seguro | usar `last_action`, `last_result`, `relid`, `connection_id`, log serial e eventos do host para localizar a falha exata |

### Áudio na sessão básica

O Hyper-V Gen2 em sessão básica não apresenta ao CapyOS um controlador Intel HDA, AC’97 ou USB Audio. O desktop inicia mesmo quando o log registra `[boot-audio] unavailable; continuing boot`. O redirecionamento dos alto-falantes pelo VMConnect depende da sessão avançada via RDP, que o CapyOS ainda não implementa. Para exercitar o driver Intel HDA e verificar o PCM produzido pelo convidado, o projeto mantém o alvo `make smoke-x64-qemu-audio-playback-roundtrip`. Execute-o em uma cópia de build descartável, pois o alvo começa por `make clean`. [Documentação do VMConnect](https://learn.microsoft.com/pt-br/windows-server/virtualization/hyper-v/enhanced-session-mode)

## 6) Escopo descontinuado

- Hyper-V Geracao 1
- BIOS/MBR
- build/release x86_32

Esses fluxos nao fazem parte da trilha oficial atual.
