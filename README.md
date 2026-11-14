# Second Son Native

Porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, escrito do zero.

O código original do jogo roda direto no processador do PC. Este projeto fornece o que o console fornecia: carregador, sistema, placa de vídeo (Vulkan), som, controle e saves. O jogo não vem junto: você usa a sua própria cópia.

- **Origem:** projeto novo, iniciado em 14/11/2026. Nenhum código de outro projeto está aqui; os projetos estudados estão listados em [docs/PROJETO.md](docs/PROJETO.md).
- **Branches:** `dev` (trabalho em andamento).
- **Licença:** GPL-3.0 (arquivo `LICENSE`).

## Estado atual (14/11/2026)

**O código do jogo já roda dentro do programa, ainda sem imagem.** Num teste de 20 segundos o jogo:

- é carregado na memória com todas as contas batendo com o censo (95.231 relocações, 3.616 leituras do ponteiro de thread reescritas);
- inicia as duas bibliotecas que traz (`libSceFios2.prx`, `libc.prx`) e entra no próprio ponto de entrada;
- abre os arquivos de dados, pede 4,8 GB de memória, cria 18 threads (arquivos, tarefas, som, vídeo, troféus);
- inicializa usuário, controle, saves, saída de som e de vídeo, e começa a montar comandos pra placa de vídeo.

Ele para esperando a placa de vídeo responder, que é a próxima parte a escrever. Das 417 funções do sistema que o jogo pede, 218 existem; as outras respondem zero e ficam registradas no log (`python tools\coverage.py` lista as que faltam).

O trabalho está no marco 1 de 6. Os marcos estão em [docs/PROJETO.md](docs/PROJETO.md).

## Pastas

| Pasta | O que é |
|---|---|
| `src\base\` | Tipos e log |
| `src\loader\` | Leitor dos arquivos de programa do PS4 |
| `src\core\` | Ligador, memória do jogo, threads, diagnóstico |
| `src\hle\` | Registro das funções do PS4 que o projeto implementa |
| `src\kernel\` | Sistema do PS4: memória, tarefas, arquivos, relógio |
| `src\libs\` | As outras bibliotecas do PS4 que o jogo usa |
| `tools\` | Ferramentas de análise e de compilação |
| `docs\` | Projeto técnico e contratos entre as partes |
| `local\` | Só na máquina, nunca versionada: arquivos do jogo, análises, saves de teste, logs, configuração |

## Como compilar

Precisa de Visual Studio 2022 (ferramentas de C++) e LLVM (clang-cl).

```powershell
.\build.ps1
```

O resultado sai em `build\RelWithDebInfo\ssn.exe`.

## Como rodar

Crie `local\ssn.cfg` com o lugar da sua cópia do jogo:

```
game_base_dir = D:\jogos\CUSA00004
game_patch_dir = D:\jogos\CUSA00004-patch
```

```powershell
.\build\RelWithDebInfo\ssn.exe --timeout_seconds=60 --stop_at_first_gpu_submit=1
```

É um programa de console. O log fica em `local\logs\ssn.log`.

## Próximo passo

1. Placa de vídeo "de mentira" (`src\libs\gnm.cpp`, `src\libsideoout.cpp`): aceitar os comandos do jogo e responder como uma placa que termina na hora, pra ele sair da espera e fechar o marco 1.
2. Marco 2: laço principal estável, quadro após quadro, ainda sem imagem.

Histórico: [CHANGELOG.md](CHANGELOG.md). Instruções pra agentes: [AGENTS.md](AGENTS.md).
