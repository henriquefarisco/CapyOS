# CapyOS

![CapyOS symbol](assets/branding/icon.svg)

CapyOS e um sistema operacional experimental, open source, focado na trilha
`UEFI/GPT/x86_64`. O projeto implementa boot UEFI, kernel proprio, desktop
grafico, login, shell, filesystem CAPYFS, rede, criptografia e um pipeline de
release validado por testes automatizados.

Versao de referencia: `0.16.0` (build `0.16.0+20261213`; canal `stable`; ver `VERSION.yaml`)

A versao conclui a Etapa 14 (SMP x86-64 multi-core, containers por aplicacao `capy-container-v1`, hierarquia QoS em 4 tiers com reserva fisica obrigatoria para Core e Desktop, OOM seletivo e Forcar Encerramento via `Ctrl+Alt+Esc` ou Gerenciador de Tarefas do `CapyUI` `2.29.0`) e consolida o instalador paralelo da Etapa 13 (`4` workers HTTPS por padrao, SHA-256 incremental e retomada por HTTP Range), preservando CapyFS v3 (`CPY3`), FunctionGemma 270M (`selector-full-v2`, CapyAI `0.3.1`), CapyBrowser `0.8.0` (`CapyJS` + DOM/media), CapyCodecs `0.2.0`, gerenciamento ACPI de energia (AML, EC, bateria/AC/thermal e Suspend-to-RAM/Resume S3), stack IEEE 802.11 + WPA2-PSK/WPA3-SAE (`RTL8821CE` / `capywpa`) e gates VMware nativos no Linux.
[Notas da release](docs/releases/capyos-0.16.0+20261213.md)

Clientes 0.10.0 continuam exigindo a recuperacao offline assinada pela ponte
0.11.2 antes de receber kernels maiores.
[Procedimento e limites](docs/operations/signed-offline-recovery.md)

## Destaques

- Boot UEFI x86_64 com imagem ISO e disco GPT provisionado.
- Instalador fail-closed com selecao explicita por `PathId`, preflight e token
  destrutivo literal antes do wipe.
- Desktop CapyUI 2.29.0 com login grafico, taskbar com indicador real de bateria
  ACPI quando presente, aba de Containers no Gerenciador de Tarefas, Forcar
  Encerramento (`Ctrl+Alt+Esc`) e reserva obrigatoria de QoS (`Tier 1`).
- CapyAI 0.3.1 com FunctionGemma v2 (`selector-full-v2`, `149` partes SHA-256 no perfil Full e
  fallback `capy-ai-core` de ~45 KB), `32` rotas nativas tipadas, copia CoW
  (`file_copy`), worker ring-3 `pipe_only` sob demanda com quota de CPU `7/10`,
  pre-carregamento assincrono ao abrir a janela, liberacao integral da RAM ao
  fechar e planos multi-etapa `TaskPlan v1` confirmados no chat.
- Gerenciamento de energia ACPI (Etapas 11A-11D): descoberta XSDT/FADT/FACS/DSDT/SSDT/ECDT,
  PM timer real, avaliador AML limitado para bateria/AC/thermal e Suspend-to-RAM/Resume S3
  (`power-status`, `power-suspend`) com restauracao de CPU/timer/PIC/AHCI.
- Persistencia em disco com CapyFS v3 (`CPY3`, 64-bit, extents em arvore B+
  Merkle autenticada, `reflink` CoW e `fsck` em RAM constante, mantendo
  compatibilidade com volumes v2) sobre volume `DATA` cifrado (AHCI, NVMe 64-bit
  e Hyper-V `StorVSC` com DMA em lotes de `64 KiB`).
- CapyCLI com comandos de arquivos, sessao, rede, diagnostico e pacotes.
- Pilha de rede x64 com `E1000` e Hyper-V `NetVSC`/RNDIS (`WinNAT` checksum offload, DHCP, DNS, TCP/TLS/HTTPS).
- Navegador grafico estatico com toolbar, historico, links, CSS e imagens
  (sem execucao de JavaScript).
- Adaptador `capypkg` valida SHA-256 e possui verifier Ed25519 registrado; pacotes
  signed de produção continuam fail-closed até trust anchor e KAT externo.
- Gates de release com testes de host, build x64, ISO UEFI e smoke QEMU.

## Screenshots

![Desktop CapyUI v1.1](docs/screenshots/CapyUI/v1.1/desktop-version1.png)

Mais imagens oficiais:

- [Catalogo de screenshots](docs/screenshots/README.md)
- [CapyUI v1.1](docs/screenshots/CapyUI/v1.1/README.md)

## Caminho Suportado

| Area | Estado |
|---|---|
| Arquitetura oficial | `UEFI/GPT/x86_64` |
| VM principal | VMware UEFI com NIC `E1000` |
| VM de laboratorio | QEMU/OVMF com `E1000` |
| BIOS/MBR 32-bit | legado, fora da trilha de release |
| Hyper-V | Geracao 2 UEFI validada (VMBus, `StorVSC`, `NetVSC`, `SynthHID`, desktop Full via ISO); VMware segue como gate oficial de release |

## Armazenamento — CapyFS v3 (`CPY3`)

Novas instalacoes inicializam a particao cifrada `DATA` com **CapyFS v3** (`magic = 0x33595043`, `"CPY3"`), mantendo montagem retrocompativel de volumes **CapyFS v2** com isolamento explicito da regiao de WAL (`32` blocos reservados antes de `data_start`), *replay* previo a carga do inode raiz, *rollback* transacional em `ENOSPC` e migracao verificada `v2 -> v3` (`capyfs_migrate_v2_to_v3`).

- **Arquitetura em disco e complexidade**:
  - Enderecamento VFS e on-disk de `64` bits (`size`, `position`, `vfs_seek`, `vfs_truncate`, `vfs_fsync`, `vfs_clonefile`) com suporte a regioes esparsas.
  - Allocation Groups (`128 MiB` / `32.768` blocos de `4 KiB`) com *summary bitmap* hierarquico `summary_l1` (alocacao de *extents* contiguos em $O(1)$ via `__builtin_ctzll`) e *chunks* dinamicos de `64` inodes (`256 B` por inode; ate `65.536` inodes/GiB sem pre-alocacao fixa).
  - Armazenamento hibrido por *fork*: arquivos `<= 128 B` residentes diretamente no inode (`0` blocos de dados e `0` IOPS adicionais), `4` *extents* *inline* no inode e escalonamento para arvore B+ de *extents* de `3` niveis.
  - Diretorios indexados por `SipHash-2-4` com chave derivada por volume (`K_dir`) e arranjo de *fingerprints* de `1` byte no cabecalho do bloco (imune a DoS por colisao de *hash*).
  - Superblocos atomicos *ping-pong* (`LBA 0` / `LBA 1` alternados por paridade de `txg` + espelho de cauda em `LBA N-1`) combinados a anel autenticado de *Intent Log*, metadados transacionais em enderecos fixos fixados no WAL e `deferred_frees` seguros para CoW garantindo atomicidade `T`/`T+1` em remontagem a frio.
  - Pipeline de bloco vetorizado em *runs* de `64 KiB` (`16` blocos de `4 KiB` / `128` setores logicos) de ponta a ponta (`VFS -> CapyFS -> AES-XTS-256 -> chunk/offset -> AHCI / StorVSC GPA-direct`), eliminando ciclos *Read-Modify-Write* de `512 B` em discos fisicos `4 KiB` (VHDX Gen2).
- **Comparativo tecnico de eficiencia frente ao NTFS (escopo do sistema)**:
  - **Densidade de metadados**: inodes de `256 B` (`16` inodes por bloco de `4 KiB`, `4x` mais compactos que registros `$MFT` de `1024 B` do NTFS e sem reserva estatica de zona MFT), preservando dados residentes *inline* para arquivos pequenos.
  - **Clonagem Copy-on-Write (`reflink`)**: `vfs_clonefile` compartilha *extents* fisicos em $O(\text{extents})$ com tabela autenticada de *refcount* por AG e *split* CoW apenas nos blocos modificados, evitando a copia fisica integral de *clusters* exigida pelo NTFS classico.
  - **Integridade criptografica fim a fim**: arvore Merkle autenticada por `HMAC-SHA256` (`K_meta`, `K_data`) + `CRC32C` desde o superbloco ate cada *extent* de dados (`data_mac[8]`), detectando *bit-rot* silencioso, troca de blocos e *replay* offline sobre `AES-XTS` (ausente em dados de usuario no NTFS).
  - **Verificacao e reparo em memoria limitada**: `fsck_v3` opera em *streaming* por janelas de `32` AGs (`4 GiB`) com consumo constante $O(1)$ de `156.336` bytes (`~152,7 KiB` medidos em volumes de `4 GiB` a `64 GiB`), contra estruturas em memoria proporcionais ao volume no `chkdsk`.
  - **Escopo deliberado**: recursos corporativos legados do ecossistema Windows (ACLs/SIDs, *Alternate Data Streams*, *USN Change Journal*, compressao transparente LZNT1/XPRESS e paralelismo multi-fila SMP por AG) permanecem fora do escopo atual do CapyFS v3.

Especificacao completa: [Arquitetura do CapyFS v3](docs/architecture/capyfs-v3-architecture.md).

## Dependencias e Build Rapido

Dependencias principais: `make`, `python3`, `nasm`, `xorriso`, `gnu-efi`,
QEMU/OVMF para smokes e toolchain `x86_64-elf-*` para builds
reprodutiveis.

### Linux / WSL

```bash
./install-linux.sh
source ~/.bashrc
make test
make all64 TOOLCHAIN64=elf
make iso-uefi TOOLCHAIN64=elf
make smoke-x64-iso TOOLCHAIN64=elf
```

`./install.sh` tambem despacha para o instalador Linux quando executado em
Linux/WSL.

Nao execute `make`, `./install.sh` ou `./install-linux.sh` com `sudo` dentro do
workspace. O build recusa execucao como root por padrao para evitar artefatos
`build/` root-owned. Em filesystem Linux nativo, corrija a posse fora do build
antes de continuar. Em workspace montado pelo Windows/WSL, não aplique `chown`;
escalone a falha real de permissão no host.

### Windows

Windows e suportado pelo caminho WSL. Execute em PowerShell:

```powershell
.\install-windows.ps1 -SkipSmoke
wsl -d Ubuntu -- bash -lc "cd /mnt/c/caminho/para/CapyOS && source ~/.bashrc && make test"
wsl -d Ubuntu -- bash -lc "cd /mnt/c/caminho/para/CapyOS && source ~/.bashrc && make all64 TOOLCHAIN64=elf"
wsl -d Ubuntu -- bash -lc "cd /mnt/c/caminho/para/CapyOS && source ~/.bashrc && make iso-uefi TOOLCHAIN64=elf"
```

Use `-Distro <Nome>` se a distro WSL nao se chamar `Ubuntu`, e
`-ProjectPath /mnt/.../CapyOS` se o caminho automatico precisar ser
sobrescrito.

### Gates comuns

```bash
make layout-audit
make version-audit
make boot-perf-baseline-selftest
make smoke-marker-policy-selftest
make release-check TOOLCHAIN64=elf
```

## Documentacao

- [Visao tecnica do projeto](docs/project-overview.md)
- [Indice da documentacao](docs/README.md)
- [Arquitetura](docs/architecture/system-overview.md)
- [Arquitetura do CapyFS v3](docs/architecture/capyfs-v3-architecture.md)
- [Planos e roadmap](docs/plans/README.md)
- [Status executivo](docs/plans/STATUS.md)
- [Release notes](docs/releases/README.md)
- [Referencia do CapyCLI](docs/reference/cli-reference.md)
- [Checklist de PR e release](docs/testing/pr-and-release-checklist.md)
- [Contratos de integracao cross-repo](docs/reference/integration/README.md)
- [Matriz de compatibilidade cross-repo](docs/reference/integration/compatibility-matrix.md)
- [Runbook de deploy manual de modulos remotos](docs/operations/manual-module-deploy-runbook.md)

## Licenca

CapyOS e distribuido sob a licenca `Apache-2.0`.

- [LICENSE](LICENSE)
- [NOTICE](NOTICE)
- [BRANDING.md](BRANDING.md)
- [LAWFUL_USE.md](LAWFUL_USE.md)

Desenvolvedor principal: Henrique Schwarz Souza Farisco.
