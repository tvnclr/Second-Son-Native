# CHANGELOG

Um passo por entrada, com data.

## Não lançado (branch `dev`)

### 14/11/2026 — Projeto criado
- Decisão do dono: reescrever o porte do zero, só com código escrito neste projeto. O build anterior (fork do shadPS4 do axylpup) foi separado e fica como versão jogável e modelo de comparação.
- Estrutura do repositório, licença GPL-3.0, compilação com clang-cl + CMake + Ninja (`build.ps1`), conferência de arquivo isolado (`tools\check.ps1`). Conferido: uma chamada na convenção do PS4 (`PS4_ABI`) compila e roda.
- Projeto técnico em `docs\PROJETO.md` (decisões, origem de cada uma, seis marcos) e contrato do marco 1 em `docs\m1-contract.md`.
- Contratos de código do marco 1: tipos e log (`src\base`), registro de funções do PS4 (`src\hle\hle.h`), arquivo de programa lido (`src\loader\module_image.h`), memória do jogo, threads, ponteiro de thread, módulos e execução (`src\core\*.h`), números de erro do PS4 (`src\kernel\errors.h`).
