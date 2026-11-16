# Second Son Native

Porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, escrito do zero.

O código original do jogo roda direto no processador do PC. Este projeto fornece o que o console fornecia: carregador, sistema, placa de vídeo (Vulkan), som, controle e saves. O jogo não vem junto: você usa a sua própria cópia.

- **Origem:** projeto novo, iniciado em 14/11/2026. Nenhum código de outro projeto está aqui; os projetos estudados estão listados em [docs/PROJETO.md](docs/PROJETO.md).
- **Branches:** `dev` (trabalho em andamento).
- **Licença:** GPL-3.0 (arquivo `LICENSE`).

## Estado atual (15/11/2026)

**Marcos 1, 2 e 3 concluídos; marcos 4 e 5 em andamento. O porte passa a abertura (com o vídeo), começa um jogo novo ou continua um save, e mostra o jogo: o cais de Salmon Bay e a enfermaria batem com o build antigo. Uns 55 quadros por segundo no cais (17–19 ms) e 60 na enfermaria (o limite do próprio jogo). Já tem som, vídeos, e controle (DualSense, controle de Xbox, ou teclado e mouse).**

Num teste de 60 segundos o jogo:

- é carregado na memória com todas as contas batendo com o censo (95.231 relocações, 3.616 leituras do ponteiro de thread reescritas);
- inicia as duas bibliotecas que traz (`libSceFios2.prx`, `libc.prx`) e entra no próprio ponto de entrada;
- abre os arquivos de dados, pede 4,8 GB de memória, cria 19 threads (arquivos, tarefas, som, vídeo, troféus, estado do jogo);
- inicializa usuário, controle, saves, saída de som e de vídeo, e manda o primeiro quadro em 0,3 s;
- cria os dois saves automáticos de um jogo novo;
- monta e envia 3.586 quadros (59,8 por segundo, o ritmo da tela), cada um com cerca de 1.900 desenhos e 36 tarefas de computação.

Quem recebe esses quadros é uma placa de vídeo "de mentira": ela executa só o que o jogo consegue observar (escritas em memória, interrupções, troca de tela) e conta os desenhos sem desenhar. O controle está "parado" e o som é descartado.

Das 417 funções do sistema que o jogo pede, 322 existem; as outras respondem zero e ficam registradas no log (`python tools\coverage.py` lista as que faltam).

O trabalho está no marco 3 de 6. Com `--gpu_view=1`, a placa de vídeo repete a cada quadro todos os desenhos que o jogo manda (cerca de 1.960 na cena de abertura, em 119 etapas): pré-passe de profundidade, cores do material, decalques, oclusão, sombras, luz, água, neblina, brilho e interface. Usa os shaders de vértice e de pixel do próprio jogo, traduzidos pro formato do Vulkan, as texturas do jogo, e imagens próprias no lugar dos alvos de desenho do jogo. A placa lê uma cópia da memória do jogo guardada dentro dela, atualizada página por página com o que o jogo escreve.

Os shaders de computação também rodam na placa (38 disparos por quadro): eles leem e gravam a memória do jogo e gravam texturas, como no PS4.

O que já sai certo: a geometria, os personagens, a profundidade, as cores do material, as sombras, a luz, o céu, a água, o desfoque de fundo, o brilho e o ajuste final de cores. O vídeo de abertura aparece (decodificado pelo H.264 do Windows); depois vem o logo do jogo enquanto o mundo carrega, e então o jogo. As TVs do mundo mostram os seus vídeos. Nas cenas do cais e da enfermaria não há defeito de imagem conhecido. No jogo um quadro tem cerca de 6.200 desenhos e 630 tarefas de computação e roda a uns 45 quadros por segundo; a otimização está em andamento.

Sem save o jogo começa um jogo novo: tela de título (aperte X), texto de abertura e a introdução. Com um save em `local\user\savedata\CUSA00004` ele continua de onde parou. Controle: DualSense (cabo ou Bluetooth), controle de Xbox, ou o teclado com a janela em primeiro plano (W A S D anda, setas ou mouse olham (clique na janela pra prender o mouse, Alt solta), botão esquerdo atira, direito mira, Enter = X, Backspace = bolinha, Esc = Options; a lista completa está no CHANGELOG).

A tradução é conferida de três jeitos: os shaders de vértice contra um interpretador que roda os mesmos shaders no processador (`--translator_check=1`, 394 de 394 batem), todos os shaders no verificador oficial (`spirv-val`, 808 módulos), e a execução com a camada de validação do Vulkan. Na primeira execução as etapas aparecem aos poucos, enquanto o driver da placa prepara os shaders em segundo plano; o jogo não espera.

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
| `src\gpu\` | Shaders do jogo (interpretador e tradutor pro Vulkan), texturas e o desenhista da placa de vídeo |
| `tools\` | Ferramentas de análise e de compilação |
| `docs\` | Projeto técnico e contratos entre as partes |
| `third_party\` | Só na máquina: cabeçalhos oficiais do Vulkan e do SPIR-V, baixados por `tools\fetch-deps.ps1` |
| `local\` | Só na máquina, nunca versionada: arquivos do jogo, análises, saves de teste, logs, configuração |

## Como compilar

Precisa de Visual Studio 2022 (ferramentas de C++) e LLVM (clang-cl).

```powershell
.\tools\fetch-deps.ps1   # uma vez: baixa os cabeçalhos oficiais do Vulkan e do SPIR-V pra third_party\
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
- `--gpu_view=1` desenha o quadro do jogo na placa de vídeo (precisa de `--window=1`); a janela mostra a última imagem que o quadro desenhou. `--gpu_save=600` grava o quadro 600 em `local\captures\`; com `--gpu_save_all=1` grava também todas as imagens intermediárias. `--gpu_save_every=5` grava uma imagem a cada 5 segundos, com o segundo no nome. `--gpu_frame_at=30` faz `--gpu_save=1` e `--gpu_trace=1` olharem o primeiro quadro depois do segundo 30. `--gpu_probe_x=600 --gpu_probe_y=950` (com `--gpu_trace`) registra o valor que cada etapa deixou naquele ponto; `--gpu_show_pass` numa etapa só de profundidade grava a imagem de profundidade.
- Pra olhar dentro do quadro: `--gpu_trace=600` lista no log as etapas do quadro 600; `--gpu_show_pass=52` mostra a imagem da etapa 52 como ela ficou; `--gpu_target=0` mostra um alvo das etapas de material (0 = cor); `--gpu_show=10fcdf0000` mostra o alvo desenhado nesse endereço. `--gpu_trace_pass=59` (com `--gpu_trace`) lista cada desenho da etapa 59 com os registradores e a posição dos vértices; junto com `--gpu_probe_x` e `--gpu_probe_y`, mostra quais desenhos mudaram aquele ponto. `--gpu_skip_pass=35` deixa de fora os desenhos da etapa 35. `--gpu_trace_buffers=1` acrescenta os buffers, as texturas e os dados que cada shader de vértice entrega.
- `--gpu_stand_in=1` troca os shaders de pixel das etapas de material por um cinza que mostra o relevo; `--gpu_compute=0` desliga os shaders de computação. `--gpu_times=1` registra no log quanto a placa trabalhou em cada etapa e o ritmo dos quadros; `--gpu_mirror=0` faz a placa ler direto as páginas do jogo (lento); `--gpu_flush_submits=1` manda um lote pra placa a cada envio de comandos do jogo; `--gpu_async=0` espera a placa terminar cada lote; `--gpu_vertex_formats=0` traduz os shaders de vértice sem fixar o formato dos dados.
- `--translator_check=1` compara cada shader traduzido com o interpretador; `--shader_dump=1` grava os shaders traduzidos em `local\captures\spirv\`.
- `--vk_validation=1` liga a camada de validação do Vulkan; precisa do kit do Vulkan instalado e de `vulkan_sdk_dir` no `ssn.cfg`.
- `--geometry_view=300` desenha a geometria da cena no processador a cada 300 quadros (precisa de `--window=1`); `--geometry_save=3` grava as três primeiras em `local\captures\`.

## Saves novos com a tecla F7 (build antigo)

Pra juntar saves de qualquer ponto do jogo (cutscenes, sprays, poderes), jogando no build antigo:

1. Abra o jogo pelo atalho **"inFAMOUS Dev (F7 guarda save)"** da área de trabalho. Ele abre o atalho "inFAMOUS Dev" de sempre e fica esperando, sem janela.
2. Com o jogo na frente, aperte **F7**. Dois bipes agudos: deu certo. Um bipe grave: algo falhou (o motivo fica em `local\test-saves\save-capture.log`).
3. Cada F7 cria uma pasta nova em `local\test-saves\`, por exemplo `04-f7-2026-11-16_20h15m32s`, com:
   - `foto.png`: a tela no instante da tecla;
   - `CUSA00004\`: cópia das três vagas de save do jogo (o jogo volta no último ponto de salvamento antes da foto, não no instante exato);
   - `LEIA.txt`: quando foi guardado.
4. O programinha fecha sozinho quando o jogo fecha. Ele não muda nada no build antigo e só lê os saves dele.

O programa é `tools\save-capture\save_capture.cpp`, compilado junto com o porte (`build\RelWithDebInfo\save-capture.exe`); o atalho usa uma cópia em `local\tools\`, pra que uma recompilação não esbarre nele com o jogo aberto.

## Próximo passo

1. Travadas: quando aparece um efeito novo, o porte monta o programa de computação dele na hora, na thread do jogo (uns 0,4 s cada; vários seguidos dão 1–2 s). Medir quanto é tradução e quanto é o driver, guardar no disco os programas já montados (a travada só na primeira vez) e depois montar adiantado.
2. Saves que o dono guardar com o F7: abrir cada um no porte e comparar com a foto.
3. Velocidade: o quadro leva 17–19 ms no cais. O porte prepara os desenhos na CPU (uns 9 ms) e a placa trabalha uns 11–12 ms (3,4 na geometria principal, 1,8 na iluminação). Atacar: o custo de cada desenho no porte, a geometria principal (passo 8), as 177 trocas de modo de imagem, e as leituras de textura da iluminação que voltam zero (correção, não velocidade).
4. "Às vezes não abre": numa das rodadas de hoje o jogo levou 34 s até o primeiro quadro (o normal é menos de 3 s), sem nada no registro nesse meio tempo. Achar onde ele fica parado. (A cópia do jogo mudou pro disco D em 15/11: `D:\Games\inFAMOUS-Dev-legado`.)
5. Conferência das outras cenas: andar pelo mundo com um save e comparar com o build antigo.
6. Controle (parado por enquanto, a pedido do dono): o sensor de movimento (um jogo novo para no tutorial do grafite, que pede o controle de lado); testar o DualSense ligado; DualShock 4; luz. Som: surround de verdade e o alto-falante do controle.
7. Conferência: comparar também os outros dados que o shader de vértice entrega (não só a posição) e olhar as outras cenas de teste. Na cena 02 (perto das cenas) um programa de computação ainda tem uma instrução sem tradução (0xe0182000).

Histórico: [CHANGELOG.md](CHANGELOG.md). Instruções pra agentes: [AGENTS.md](AGENTS.md).
