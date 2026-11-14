# Second Son Native

Porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, escrito do zero.

O código original do jogo roda direto no processador do PC. Este projeto fornece o que o console fornecia: carregador, sistema, placa de vídeo (Vulkan), som, controle e saves. O jogo não vem junto: você usa a sua própria cópia.

- **Origem:** projeto novo, iniciado em 14/11/2026. Nenhum código de outro projeto está aqui; os projetos estudados estão listados em [docs/PROJETO.md](docs/PROJETO.md).
- **Branches:** `dev` (trabalho em andamento).
- **Licença:** GPL-3.0 (arquivo `LICENSE`).

## Estado atual (14/11/2026)

**Marcos 1 e 2 concluídos: o jogo roda inteiro por dentro, quadro após quadro, a 60 por segundo. Ainda não há imagem nem som.**

Num teste de 60 segundos o jogo:

- é carregado na memória com todas as contas batendo com o censo (95.231 relocações, 3.616 leituras do ponteiro de thread reescritas);
- inicia as duas bibliotecas que traz (`libSceFios2.prx`, `libc.prx`) e entra no próprio ponto de entrada;
- abre os arquivos de dados, pede 4,8 GB de memória, cria 19 threads (arquivos, tarefas, som, vídeo, troféus, estado do jogo);
- inicializa usuário, controle, saves, saída de som e de vídeo, e manda o primeiro quadro em 0,3 s;
- cria os dois saves automáticos de um jogo novo;
- monta e envia 3.586 quadros (59,8 por segundo, o ritmo da tela), cada um com cerca de 1.900 desenhos e 36 tarefas de computação.

Quem recebe esses quadros é uma placa de vídeo "de mentira": ela executa só o que o jogo consegue observar (escritas em memória, interrupções, troca de tela) e conta os desenhos sem desenhar. O controle está "parado" e o som é descartado.

Das 417 funções do sistema que o jogo pede, 316 existem; as outras respondem zero e ficam registradas no log (`python tools\coverage.py` lista as que faltam).

O trabalho está no marco 3 de 6. Já existe a primeira imagem da cena do jogo: a cada tantos quadros, os shaders de vértice do próprio jogo são executados no processador e a geometria é desenhada na janela, sem texturas nem luz. É uma imagem de conferência (1,7 s cada); o desenho de verdade, na placa de vídeo, vem com o tradutor de shaders.

## Pastas

| Pasta | O que é |
|---|---|
| `src\base\` | Tipos e log |
| `src\loader\` | Leitor dos arquivos de programa do PS4 |
| `src\core\` | Ligador, memória do jogo, threads, diagnóstico |
| `src\hle\` | Registro das funções do PS4 que o projeto implementa |
| `src\kernel\` | Sistema do PS4: memória, tarefas, arquivos, relógio |
| `src\libs\` | As outras bibliotecas do PS4 que o jogo usa |
| `src\host\` | O lado do PC: janela e Vulkan |
| `src\gpu\` | Shaders do jogo: interpretador e a imagem de conferência da geometria |
| `tools\` | Ferramentas de análise e de compilação |
| `docs\` | Projeto técnico e contratos entre as partes |
| `third_party\` | Só na máquina: cabeçalhos oficiais do Vulkan, baixados por `tools\fetch-deps.ps1` |
| `local\` | Só na máquina, nunca versionada: arquivos do jogo, análises, saves de teste, logs, configuração |

## Como compilar

Precisa de Visual Studio 2022 (ferramentas de C++) e LLVM (clang-cl).

```powershell
.\tools\fetch-deps.ps1   # uma vez: baixa os cabeçalhos oficiais do Vulkan pra third_party\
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

Opções úteis:

- `--window=1` abre uma janela. Por enquanto ela mostra uma tela de teste: uma cor que gira no ritmo dos quadros do jogo.
- `--display=2` escolhe a segunda tela a partir da esquerda (0 = a principal).
- `--frame_census=1200` grava o raio-x do quadro 1.200 em `local\captures\`.
- `--geometry_view=300` desenha a geometria da cena a cada 300 quadros (precisa de `--window=1`); `--geometry_save=3` grava as três primeiras em `local\captures\`.

## Próximo passo

1. Tradutor dos shaders pro formato do Vulkan, conferido contra o interpretador, começando pelos shaders de vértice.
2. Leitor de comandos de verdade no lugar da placa "de mentira": alvos de desenho, buffers e texturas na placa de vídeo.
3. Primeiro desenho feito pela placa de vídeo, com textura.

Histórico: [CHANGELOG.md](CHANGELOG.md). Instruções pra agentes: [AGENTS.md](AGENTS.md).
