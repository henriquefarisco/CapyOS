# CapyOS

![CapyOS symbol](assets/branding/icon.svg)

CapyOS e um sistema operacional experimental, open source, focado na trilha
`UEFI/GPT/x86_64`. O projeto implementa boot UEFI, kernel proprio, desktop
grafico, login, shell, filesystem CAPYFS, rede, criptografia e um pipeline de
release validado por testes automatizados.

Versao de referencia: `0.12.1` (build `0.12.1+20261202`; canal `stable`; ver `VERSION.yaml`)

A versao integra o FunctionGemma 270M completo a CapyIA. A instalacao ou
atualizacao baixa 584 MB de pesos em segundo plano. A CapyIA processa pedidos
suportados em portugues e funciona offline depois da verificacao dos pesos.
[Notas da release](docs/releases/capyos-0.12.1+20261202.md)

Clientes 0.10.0 continuam exigindo a recuperacao offline assinada pela ponte
0.11.2 antes de receber kernels maiores.
[Procedimento e limites](docs/operations/signed-offline-recovery.md)

## Destaques

- Boot UEFI x86_64 com imagem ISO e disco GPT provisionado.
- Instalador fail-closed com selecao explicita por `PathId`, preflight e token
  destrutivo literal antes do wipe.
- Desktop CapyUI 2.27.0 com login grafico, taskbar, janelas, apps, terminal e
  isolamento de sessao para workers.
- CapyAI 0.3.0 com inferencia FunctionGemma local, selecao de acoes tipadas e
  referencia ao ultimo arquivo trabalhado durante a sessao.
- Persistencia em disco com CAPYFS e volume `DATA` cifrado (AHCI, NVMe 64-bit e Hyper-V `StorVSC`).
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
