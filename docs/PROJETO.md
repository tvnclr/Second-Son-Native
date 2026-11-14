# Projeto técnico — Second Son Native

Versão de 14/11/2026. Este documento diz o que o porte é, como as partes se encaixam, por que cada decisão foi tomada e em que ordem o trabalho acontece.

## 1. O que é

Um porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, **escrito do zero**.

O código original do jogo roda direto no processador do PC, sem tradução: o PS4 usa a mesma família de processador. Este projeto fornece tudo que o console fornecia em volta dele:

1. **Carregador:** abre o executável do jogo, coloca na memória e liga cada chamada do jogo à função certa.
2. **Sistema:** memória, arquivos, tarefas paralelas, relógio e os outros serviços do PS4, escritos pra Windows.
3. **Placa de vídeo:** os comandos e shaders do PS4 viram Vulkan.
4. **Som, controle, saves e vídeos.**

Regras do projeto:

1. Todo código deste repositório é escrito aqui. Outros projetos servem pra entender fatos (formatos, significado de funções, endereços), nunca como fonte de código.
2. O jogo não vem junto. Quem usa traz a própria cópia.
3. Entender antes de medir. Medição só confirma uma mudança específica.
4. Cada marco termina com um resultado que dá pra conferir.

## 2. Como as partes se encaixam

```
arquivos do jogo (intocados)            este projeto
┌──────────────────────────┐   ┌─────────────────────────────────────────────┐
│ eboot.bin   (o jogo)     │──▶│ carregador: mapeia, liga as chamadas        │
│ libc.prx    (biblioteca) │   │ sistema:    memória, arquivos, tarefas...   │
│ libSceFios2 (arquivos)   │   │ placa:      comandos e shaders → Vulkan     │
│ art\, movies\ (dados)    │──▶│ som, controle, saves, vídeos                │
└──────────────────────────┘   └─────────────────────────────────────────────┘
```

O jogo chama umas 460 funções do PS4, mais as que as duas bibliotecas dele chamam. O projeto implementa **só essas**, não o PS4 inteiro. É o mesmo princípio dos portes de Bloodborne e God of War 3, que partiram de um carregador de ~5 mil linhas.

## 3. Decisões e de onde vieram

| Decisão | Motivo | De onde veio |
|---|---|---|
| O jogo é mapeado no mesmo endereço-base que os outros projetos usam (`0x800000000`) | Todo endereço já descoberto no executável vale aqui sem conta | Mapa do quadro (41 etapas), documentos do iss_pc e do Castlesea; o executável europeu 1.07 é idêntico ao americano |
| Só as funções que o jogo usa | Menos código, menos erro, mais rápido de escrever | Censo dos arquivos do jogo; carregador do Bloodborne |
| Memória entregue aos poucos | O build antigo reserva 8,25 GB de uma vez e falha quando o Windows está apertado | Falha medida em 14/11 |
| Ponteiro de thread lido por um caminho do Windows (troca de um byte por instrução) | O Windows não deixa usar o registrador que o PS4 usa | Como todo porte de PS4 pra Windows resolve |
| Nada depende de "exceção que retoma" | O código do PS4 usa uma área da pilha que o Windows estraga nesse caso | O shadPS4 precisou de proteção especial pra este jogo |
| Memória do jogo copiada pra placa de vídeo | Ler pela ligação entre processador e placa derruba o desempenho na NVIDIA | Castlesea: 22 → 117 FPS numa RTX 5070 Ti |
| Todos os shaders traduzidos antes de jogar | Sem engasgo quando um efeito aparece pela primeira vez | Castlesea, axylpup |
| Uma espera por passada de desenho, nunca no meio dela | O build antigo para a placa ~1000 vezes por quadro | Medição de 14/11; shadPS4 #5047 |
| Cronômetro por etapa desde o primeiro quadro | Saber o custo de cada etapa sem adivinhar | Erro de método de 14/11 |
| Etapas pesadas desenhadas direto em Vulkan, enganchando no motor do jogo | É o que separa um porte de um emulador; ninguém fez ainda | Tabela de etapas no executável; kam0n4ik (18 funções do motor refeitas) |
| DLSS no lugar do anti-aliasing do jogo, HUD em 1080p, cenas com DLSS | Já provado no build antigo | Trabalho anterior deste projeto, reescrito |
| Opções gráficas como num jogo de PC | O jogo tem os controles prontos por dentro | 13 patches do arquivo oficial do shadPS4, mapa do quadro, iss_pc |

Ganhos que outros mediram e que entram quando a parte de vídeo existir:

- ordenação das partículas reescrita: de 8,5 ms pra 1,5 ms (kam0n4ik);
- saída antecipada num cálculo de luz, com ganho grande só em NVIDIA (Dee0n);
- escada de qualidade do próprio jogo com meta de tempo por quadro: +57% numa RTX 2060 (iss_pc);
- teste de profundidade antes do shader, que o jogo pede e o shadPS4 ignora.

## 4. Marcos

1. **Partida.** Carregar o executável e as duas bibliotecas, ligar as chamadas, rodar a inicialização do jogo até ele mandar o primeiro comando pra placa de vídeo. Resultado: um log. Sem imagem.
2. **Laço principal.** Memória, arquivos, tarefas paralelas e relógio completos o bastante pro jogo rodar quadro após quadro com uma placa "de mentira". Resultado: o jogo carrega os dados e fica rodando sem travar.
3. **Primeira imagem.** Leitor de comandos e tradutor de shaders próprios, com Vulkan. Resultado: a tela de título.
4. **Jogo na tela.** Texturas, sombras, partículas e água, cada etapa conferida contra o build antigo.
5. **Jogável.** Som, controle, saves e vídeos das cenas.
6. **Porte.** Etapas pesadas direto em Vulkan, DLSS, HUD em 1080p, opções gráficas e launcher.

O build antigo continua sendo a versão pra jogar até o marco 5.

## 5. Marco 1 em detalhe

Peças (pasta `src\`):

| Peça | Pasta | O que faz |
|---|---|---|
| Leitor dos arquivos | `loader\` | Lê o formato do PS4 (contêiner SELF, ELF, tabelas da Sony) |
| Ligador | `core\` | Mapeia na memória, liga cada chamada, ajusta os endereços |
| Ponteiro de thread | `core\` | Reescreve as leituras do ponteiro e monta o bloco de cada thread |
| Registro de funções | `hle\` | Lista das funções do PS4 que o projeto implementa |
| Substitutos | `core\` | Função que ninguém implementou vira um aviso no log e devolve zero |
| Sistema | `kernel\` | Memória, tarefas, travas, arquivos, relógio, módulos |
| Outras bibliotecas | `libs\` | Usuário, controle, som, vídeo, troféus etc., no mínimo pra partida |
| Diagnóstico | `core\` | Relatório de erro com endereço relativo ao jogo; vigia de tempo |

Pronto quando: `ssn.exe` roda a inicialização do jogo e registra no log a primeira chamada de envio de comandos à placa.

Como se testa: `ssn.exe --timeout_seconds=60 --stop_at_first_gpu_submit=1`. É um programa de console, sem janela. Ele só escreve em `local\`.

## 6. Riscos

1. **Tamanho.** A parte de vídeo do zero é o grosso do trabalho (marcos 3 e 4).
2. **Funções com comportamento sutil.** Uma função do sistema quase certa pode travar o jogo bem depois. Por isso cada uma nasce com log, e o jogo real é o teste.
3. **Regiões do jogo ainda sem dono.** Algumas etapas do quadro não foram identificadas; serão quando a imagem existir.
4. **Tempo.** São meses. Cada marco é entregue separado pra o progresso ser visível.

## 7. Projetos estudados

Nenhum código deles está aqui. O que cada um ensinou:

- **shadPS4** e o build do **axylpup**: como o PS4 funciona por dentro; o comportamento deste jogo; DLSS no lugar do anti-aliasing.
- **bloodborne_pc** (deadinside28) e descendentes: um carregador enxuto e específico basta.
- **Castlesea/infamous-second-son-pc-port**: ganchos no motor do jogo, shaders traduzidos antes, política de memória na NVIDIA.
- **HayatoG/iss_pc**: escada de qualidade do jogo, correções de shaders, documentos de endereços.
- **kam0n4ik (PC Edition)**: leitor de comandos e tradutor próprios são viáveis; partículas.
- **Dee0n (Conduit)**: correção de luz pra NVIDIA; HUD no tamanho da tela.
- **shadps4-emu/ps4_cheats**, **illusion0001**, **GoldHEN**: patches conhecidos pra versão 1.07.
