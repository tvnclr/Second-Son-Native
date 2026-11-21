# AGENTS.md — Second Son Native

Instruções pra qualquer agente que trabalhe neste repositório. Leia antes: `README.md`, `CHANGELOG.md`, `docs/PROJETO.md` e `docs/m1-contract.md`. Notas da máquina e do dono, se existirem, estão em `AGENTS.local.md` (não versionado).

## Regras do projeto

1. **Autoria.** Todo código aqui é escrito neste projeto. Outros projetos (shadPS4, portes da comunidade) podem ser lidos pra aprender fatos: formatos de arquivo, significado de uma função do PS4, layout de uma estrutura, endereços no executável. Nunca copie nem translitere código deles. Um layout ditado pelo PS4 é um fato; escreva-o a partir do fato. Interfaces oficiais do sistema não entram nessa regra: o kit do Windows e os cabeçalhos do Vulkan e do SPIR-V (Khronos) são dependências, ficam em `third_party\` fora do repositório e são baixados por `tools\fetch-deps.ps1`. O kit do DLSS da NVIDIA (licença própria) também fica em `third_party\` (`tools\fetch-deps.ps1 -Dlss`), mas só a ponte opcional `dlss-bridge\` (licença MIT, carregada pelo porte na hora) o usa: o código do porte não inclui nada da NVIDIA, e nenhum arquivo da NVIDIA (nem `nvngx_dlss.dll`) entra no repositório.
2. **Nada do jogo no repositório.** Executáveis, desmontagens, dados, saves e análises que contenham código do jogo ficam em `local\`.
3. **Entender antes de medir.** Primeiro o que o jogo faz e pede (arquivos dele, censo de importações, log de execução); medição só confirma uma mudança específica.
4. **Documentação faz parte do passo.** Cada passo atualiza `README.md` (estado e "Próximo passo") e `CHANGELOG.md` (entrada com data).

## Convenções

- **Idioma:** documentos em português do Brasil; código, comentários e mensagens de commit em inglês.
- **Código:** C++20, clang-cl. Tipos e funções em `PascalCase`, variáveis em `snake_case`, constantes `kPascalCase`. Cabeçalhos com `#pragma once` e a linha `// SPDX-License-Identifier: GPL-3.0-or-later` (em `dlss-bridge\`, `MIT`).
- **Funções chamadas pelo jogo** levam `PS4_ABI` e são registradas com `HLE_FUNCTION("biblioteca", "nome", funcao)` (`src/hle/hle.h`). Comentário curto dizendo o que a função do PS4 faz e o que esta implementação ainda não cobre.
- **Log** com `LOG_INFO("canal", ...)` (`src/base/log.h`); canal por área: `loader`, `linker`, `kernel.mem`, `kernel.thread`, `kernel.fs`...
- **Sem exceções de C++ atravessando código do jogo.** Funções chamadas pelo jogo devolvem código de erro.
- **Sem exceções de hardware que retomam** em threads do jogo (nada de rastrear memória por falha de página): o código do PS4 usa a área abaixo do ponteiro de pilha.

## Comandos

```powershell
.\tools\fetch-deps.ps1                        # uma vez: cabeçalhos oficiais do Vulkan e do SPIR-V em third_party\
.\build.ps1                                   # compila tudo: build\RelWithDebInfo\ssn.exe
.\tools\check.ps1 src\kernel\memory.cpp       # confere um arquivo sozinho, sem mexer em build\
.\tools\check.ps1 -Exe out\t\t.exe a.cpp b.cpp # monta um programa de teste pequeno
python tools\selfdump.py local\game-bin\eboot.bin --report out.md   # censo de um arquivo do PS4
```

## Execução segura

- `ssn.exe` é console; só abre janela com `--window=1` (tela escolhida por `--display=N`). Rode sempre com `--timeout_seconds=N`.
- Mudou o tradutor de shaders? Rode com `--gpu_view=1 --translator_check=1 --compute_check=1 --shader_dump=1 --vk_validation=1` e passe o `spirv-val` do kit do Vulkan nos arquivos de `local\captures\spirv\`. O log tem que terminar com todos os programas de vértice batendo com o interpretador (linha `translator check:`), todo programa de computação que difere estando entre os que diferem só em valores que dependem de arredondamento (linha `compute check:`: "N differ (N only in values that depend on rounding)"; no save 06 foram de 37 a 48 em 19/11, partículas com números aleatórios em float), nenhum aviso de número absurdo escrito na memória (linhas `compute check: program ... wrote ... the interpreter has ...`; a conferência não acusa como diferença quando o interpretador erra do mesmo jeito) e zero mensagens de validação.
- Mudou o interpretador (`src\gpu\gcn_interp.cpp`)? Rode também o teste de unidade: `.\tools\check.ps1 -Exe out\t\gcn_interp_test.exe src\tests\gcn_interp_test.cpp src\gpu\gcn_interp.cpp` e depois `out\t\gcn_interp_test.exe` (tem que dar 0 falhas).
- O teste do pisca-pisca (`.\tools\flicker_test.ps1`: três rodadas paradas diante da caixa do cais, tem que terminar em `PASS`) deixou de ser rotina em 21/11/2026, a pedido do dono: todas as rodadas passaram desde a correção de 18/11. Rode só se aparecer pisca-pisca numa foto ou num relato do dono. Mudou o tradutor, a sincronização da memória ou a ordem dos lotes? Continue rodando a validação, as fotos e o túnel com combate e `--gpu_sync_gap=2`.
- Toda rodada de teste que mexe com o que aparece na tela guarda imagens: `.\tools\shots.ps1` (pede a imagem à janela do porte; nunca capture a tela inteira, que pode ter outras janelas do dono).
- O jogo só pode escrever em `local\user\`. As pastas do jogo são somente leitura.
- Há um teto de memória entregue ao jogo (`AddrSpace::SetCommitLimit`); não o remova em testes.

## Git

- Trabalho na branch `dev`. Outras branches só com aval do mantenedor.
- Commits no nome do mantenedor, sem linhas de coautoria, enviados pelo `git` de linha de comando.

## Não mexer

- `local\game-bin\` e as pastas da cópia do jogo: só leitura.
- `LICENSE`.
