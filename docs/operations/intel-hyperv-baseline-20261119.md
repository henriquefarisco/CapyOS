# Compatibilidade Intel e Hyper-V de 19 a 21 de novembro de 2026

A base pública é a release assinada `0.11.4+20261117`. As correções de NVMe e de diagnóstico do Hyper-V pertencem à branch `feature/intel-hardware-hyperv-compatibility`. A ISO de laboratório tem SHA-256 `0d0a9c64c4c3ff43afa4ec297295654d55822831dd1683eab775c6806d6ed538` e o kernel tem SHA-256 `892a28f3e50b10b05398b85cf03bb49e8a5aebc2b978dc087091167e35fde5ac`. O arquivo local é `build/compat-intel-hyperv/CapyOS-Intel-HyperV-lab.iso`.

| Ambiente | Configuração e resultado |
|---|---|
| Intel simulado | QEMU 10.2.1 TCG, Q35, OVMF, 1 GiB, 1 soquete, 4 núcleos e 2 threads por núcleo. O modelo `Skylake-Client-v3` aproxima o i3-10100F. O QEMU desta máquina não oferece um modelo Comet Lake. O perfil desativa PCID, TSC deadline, INVPCID, SPEC_CTRL e XSAVEC indisponíveis em TCG e exige o restante com `enforce`. |
| NVMe | O kernel público falhava na primeira leitura de CAP em `nvme_init`, RIP `0x1007d804`, com BAR0 físico em `0x800000000`. A branch mapeia CAP e a janela de registradores até a última doorbell usada. O teste confirmou a seleção do volume GPT pelo driver nativo, ACPI, login, gravação, reboot, releitura e desligamento. Os dois boots estão em `build/compat-intel-hyperv/branch-intel.boot*.log`. |
| VMware | Instalação Full da ISO da branch, módulos, desktop, músicas e persistência passaram em `b28230a8949b`. O SHA-256 do segundo disco permaneceu idêntico. Manifesto em `build/ci/compat-gen2-vmware.manifest`. |
| Hyper-V | Gen2 no host Intel, UEFI, Secure Boot desligado, memória fixa de 1 GiB, 2 vCPUs, VHDX fixo em SCSI e adaptador sintético no Default Switch. O assistente, login e comandos de diagnóstico funcionaram pela COM1. O backend ativo do disco foi EFI BlockIO e o da rede foi EFI SNP. O snapshot do NetVSC registrou `vmbus=off stage=off`. O convidado gravou e sincronizou o arquivo `hv-check` no primeiro boot. Após desligar e ligar a VM com o mesmo VHDX, o segundo boot leu o marcador `disk-fd21dea425b1`. Os dois relatórios registraram `ci_acceptance.accepted=true`. |

## Evidências de 21 de novembro

- O alvo mantido `make smoke-x64-intel-nvme TOOLCHAIN64=elf` passou em 186,95 s. O resultado está em `build/etapa11-power/compat-intel-maintained-target.json`.
- A execução Gen2 está em `build/ci/hyperv/fd21dea425b1433e821e61af3e8b6483/`. Os arquivos `boot1.log` e `boot2.log` contêm o marcador, e `baseline-1.json` e `baseline-2.json` registram a avaliação de cada boot. Em ambos, o diagnóstico indicou `netvsc vmbus=off stage=off active-driver=efi-snp`.
- A instalação Full no VMware passou em 223,82 s. A suíte do repositório passou com `make -j4 test TOOLCHAIN64=elf`.

## Reprodução

O alvo `make smoke-x64-intel-nvme TOOLCHAIN64=elf` exige leitura do marcador após o reboot e seleção do NVMe nativo em ambos os boots. No Hyper-V, use a imagem GPT inspecionada e o coletor descrito no [runbook Gen2](hyperv-gen2-baseline-runbook.md). Ele converte o VHD de origem desconectado para VHDX e cria uma VM exclusiva. O Windows rejeitou a conexão direta do contêiner VHD legado à VM Gen2.

## Limites e próxima etapa

A placa de referência é a ASUS PRIME H510M-E, com I219-V, GTX 1660 SUPER e controlador NVMe PCI `2646:5017`. Q35, E1000, framebuffer GOP e o NVMe do QEMU exercitam interfaces emuladas. O teste não executou os dispositivos físicos, aceleração NVIDIA ou a pilha do I219-V. A topologia oferecida ao convidado também não mede paralelismo do escalonador.

No Hyper-V, o passo manual de promoção no kernel público chegou a `vmbus=hypercall` e não devolveu o prompt no prazo do teste, com EFI ainda responsável por DATA. O próximo critério é negociar contato e receber ofertas VMBus sem perder a persistência EFI. Em seguida, validar teclado sintético, gravação e flush StorVSC após reboot, DHCP e tráfego NetVSC. O coordenador deve manter o volume utilizável a cada transição. Evidência do passo manual em `build/ci/hyperv/3e4a056f83854fdf96edc3a95bc41833/serial.log`.
