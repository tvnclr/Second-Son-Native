# Second Son Native

Porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, escrito do zero.

O código original do jogo roda direto no processador do PC. Este projeto fornece o que o console fornecia: carregador, sistema, placa de vídeo (Vulkan), som, controle e saves. O jogo não vem junto: você usa a sua própria cópia.

- **Origem:** projeto novo, iniciado em 14/11/2026. Nenhum código de outro projeto está aqui; os projetos estudados estão listados em [docs/PROJETO.md](docs/PROJETO.md).
- **Branches:** `dev` (trabalho em andamento).
- **Licença:** GPL-3.0 (arquivo `LICENSE`).

## Estado atual (21/11/2026)

**Marcos 1, 2 e 3 concluídos; marcos 4 e 5 em andamento. O porte passa a abertura (com o vídeo), começa um jogo novo ou continua um save, e mostra o jogo: cais, enfermaria, túnel, cidade e lugares mais adiante (o mercado à noite, um telhado ao pôr do sol). Roda a 60 quadros por segundo (o limite do próprio jogo) na maior parte do tempo, também na cidade; em rodadas de 10 minutos (cidade andando, túnel com combate; refeitas em 19/11 com o build do dia), a memória de vídeo fica entre 6,4 e 6,7 GB e estável, sem travadas. Já tem som, vídeos, e controle (DualSense, controle de Xbox, ou teclado e mouse). As travadas de "primeira vez" dos efeitos (fumaça, partículas, poderes) acabaram em 18/11: o porte prepara todos os programas de computação a partir dos arquivos do jogo antes de o jogo começar (uns 2 minutos só na primeira partida, 1 segundo nas seguintes).**

Ao abrir, o jogo:

- é carregado na memória com todas as contas batendo com o censo (95.231 relocações, 3.616 leituras do ponteiro de thread reescritas);
- inicia as duas bibliotecas que traz (`libSceFios2.prx`, `libc.prx`) e entra no próprio ponto de entrada;
- abre os arquivos de dados, pede 4,8 GB de memória, cria 19 threads (arquivos, tarefas, som, vídeo, troféus, estado do jogo);
- inicializa usuário, controle, saves, saída de som e de vídeo, e manda o primeiro quadro em 0,3 s;
- cria os dois saves automáticos de um jogo novo;
- monta e envia os quadros no ritmo da tela; no jogo, cada um tem de 6.000 a 9.800 desenhos e umas 630 tarefas de computação.

Os comandos de cada quadro vão para a placa de vídeo do PC (Vulkan): ela desenha o quadro como o PS4 desenharia, e o porte faz na hora o que o jogo consegue observar (escritas em memória, interrupções, troca de tela).

Das 417 funções do sistema que o jogo pede, 327 existem; as outras respondem zero e ficam registradas no log (`python tools\coverage.py` lista as que faltam).

Com `--gpu_view=1` (o jeito de jogar), a placa de vídeo repete a cada quadro todos os desenhos que o jogo manda (cerca de 1.960 na cena de abertura, em 119 etapas): pré-passe de profundidade, cores do material, decalques, oclusão, sombras, luz, água, neblina, brilho e interface. Usa os shaders de vértice e de pixel do próprio jogo, traduzidos pro formato do Vulkan, as texturas do jogo, e imagens próprias no lugar dos alvos de desenho do jogo. A placa lê uma cópia da memória do jogo guardada dentro dela, atualizada página por página com o que o jogo escreve.

Os shaders de computação também rodam na placa (38 disparos por quadro na cena de abertura): eles leem e gravam a memória do jogo e gravam texturas, como no PS4.

O que já sai certo: a geometria, os personagens, a profundidade, as cores do material, as sombras, a luz, o céu, a água (com o reflexo cortado na linha da água), o desfoque de fundo, o brilho e o ajuste final de cores. O vídeo de abertura aparece (decodificado pelo H.264 do Windows); depois vem o logo do jogo enquanto o mundo carrega, e então o jogo. As TVs do mundo mostram os seus vídeos. Nas cenas do cais e da enfermaria não há defeito de imagem conhecido; na cidade, o dono achou reflexos, pingos de chuva e névoa "quase perfeitos" (21/11).

**Velocidade.** O jogo limita o ritmo a 60 quadros por segundo. Sem o limite (`--vblank_hz=240`), na manhã de 21/11: uns 88 quadros por segundo na cidade parada (11,4 ms por quadro), 80 no telhado ao pôr do sol (12,4 ms), 86 no túnel com combate (11,7 ms) e 77 no mercado à noite, o lugar mais pesado medido até agora (13,1 ms). Nos quatro lugares a placa de vídeo já trabalha mais que o leitor dos comandos: daqui em diante, o que mais rende é a placa (o DLSS, ou desenhar com menos pixels). A otimização está em andamento (veja "Próximo passo").

Sem save o jogo começa um jogo novo: tela de título (aperte X), texto de abertura e a introdução. Com um save em `local\user\savedata\CUSA00004` ele continua de onde parou. Controle: DualSense ou DualShock 4 (cabo ou Bluetooth, com o sensor de movimento), controle de Xbox, ou teclado e mouse com a janela em primeiro plano, no mesmo arranjo do build antigo: W A S D anda (duas teclas juntas dão os 45 graus), o mouse gira a câmera (clique na janela pra prender o mouse, Alt solta (em tela cheia o Alt não solta: use Alt+Tab); `-` e `=` deixam mais lento ou mais rápido; nos menus ele só vai para os lados, e a rodinha dá o zoom do mapa: para a frente aproxima, para trás afasta), botão esquerdo = R2, direito = L2, I J K L também gira a câmera, Espaço = X, Shift esquerdo = bolinha, C = quadrado, F = triângulo, Q / E = L1 / R1, U / O = L3 / R3, Enter, Esc ou M = Options, setas = direcional, numérico 8 / 6 / 2 / 4 = triângulo / bolinha / X / quadrado, R / G / Tab = um dedo no touchpad (metade esquerda, direita, meio), T segurado = um dedo parado no touchpad que o mouse move. Para a lata de spray: Z segurado = controle de lado, X segurado = chacoalhar (os dois juntos: chacoalhar de lado), e o mouse mira enquanto Z ou X está segurado. As teclas e os botões do mouse podem ser trocados dentro do jogo: F1 abre a janela "Controles" por cima do jogo, também em tela cheia (o jogo continua por trás, e o mouse fica solto até ela fechar). Escolha um botão do PS4 com Enter ou um clique e aperte a nova tecla ou o botão do mouse (Esc cancela); com o controle, para cima e para baixo, X escolhe, bolinha fecha. Uma tecla que já era de outro botão troca de lugar com a dele, e "Restaurar padrão" volta ao arranjo acima. A troca vale na hora (os ícones dos botões mudam junto) e fica guardada em `local\user\controls.ini`, um arquivo só do porte (não precisa editar). Não podem ser escolhidas as teclas que o porte usa: `-` e `=`, Z, X e T, F9, F1, Alt e Windows.

A tradução é conferida de quatro jeitos: os shaders de vértice contra um interpretador que roda os mesmos shaders no processador (`--translator_check=1`; 698 de 698 batem no save 06, em 21/11); os de computação que o interpretador já sabe rodar, palavra por palavra do que a placa grava (`--compute_check=1`; no save 06, em 21/11, só diferenças em valores que dependem de arredondamento); todos os shaders no verificador oficial (`spirv-val`, 1.727 de 1.727 módulos em 21/11); e a execução com a camada de validação do Vulkan (sem nenhuma mensagem em 21/11). Na primeira execução as etapas aparecem aos poucos, enquanto o driver da placa prepara os shaders em segundo plano; o jogo não espera. Se algum programa for recusado, com `--shader_dump=1` o código dele fica guardado em `local\captures\refused\` (lido por `python tools\gcndis.py`).

Os programas de computação que o jogo já usou ficam guardados em `local\cache\compute\` (o código de cada um e o estado de que a tradução depende). Na abertura seguinte, threads auxiliares preparam todos enquanto o jogo carrega, e o jogo os encontra prontos. As traduções dos programas de vértice e de pixel e os pipelines também ficam guardados entre execuções: da segunda vez em diante, uma cena aparece inteira de uma vez.

**Threads ajudantes (21/11).** A thread que lê os comandos do jogo (o "leitor") é quem mais segura o quadro. Parte do trabalho dela já vai para outras threads: a tradução dos programas e o preparo das texturas novas; a olhada na memória inteira, uma vez por quadro; a conta do que cada desenho lê na memória ("memory asker", `--gpu_touch_thread`); a gravação dos comandos de cada desenho no Vulkan ("draw recorder", `--gpu_record_thread`); e a entrega dos lotes ao driver da placa ("batch sender", `--gpu_submit_thread`). Desde 21/11 o leitor e essas ajudantes não disputam mais o mesmo pedaço de memória para os seus contadores (uns 0,6 ms a menos no mercado).

## Pastas

| Pasta | O que é |
|---|---|
| `src\base\` | Tipos e log |
| `src\loader\` | Leitor dos arquivos de programa do PS4 |
| `src\core\` | Ligador, memória do jogo, threads, configuração, diagnóstico |
| `src\hle\` | Registro das funções do PS4 que o projeto implementa |
| `src\kernel\` | Sistema do PS4: memória, tarefas, arquivos, relógio |
| `src\libs\` | As outras bibliotecas do PS4 que o jogo usa (inclui o leitor dos comandos da placa) |
| `src\host\` | O lado do PC: janela e Vulkan, controle (DualSense, Xbox, teclado e mouse, câmera pelo mouse), som, vídeos (H.264 do Windows) e as janelas de save |
| `src\gpu\` | Shaders do jogo (interpretador e tradutor pro Vulkan), texturas e o desenhista da placa de vídeo |
| `src\tests\` | Programas de teste pequenos (montados com `tools\check.ps1 -Exe`) |
| `tools\` | Ferramentas de análise, de teste e de compilação |
| `docs\` | Projeto técnico, planos e contratos entre as partes |
| `dlss-bridge\` | A ponte opcional do DLSS (`ssn_dlss.dll`, licença MIT): a única parte que fala com o código da NVIDIA; o porte a carrega na hora |
| `third_party\` | Só na máquina: cabeçalhos oficiais do Vulkan e do SPIR-V, baixados por `tools\fetch-deps.ps1`, e o kit do DLSS da NVIDIA (`-Dlss`) |
| `local\` | Só na máquina, nunca versionada: arquivos do jogo, análises, saves de teste, logs, configuração |

## Como compilar

Precisa de Visual Studio 2022 (ferramentas de C++) e LLVM (clang-cl).

```powershell
.\tools\fetch-deps.ps1   # uma vez: baixa os cabeçalhos oficiais do Vulkan e do SPIR-V pra third_party\
.\tools\fetch-deps.ps1 -Dlss   # opcional: o kit do DLSS da NVIDIA, para a ponte ssn_dlss.dll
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

É um programa de console. O log fica em `local\logs\ssn.log` (as 5 rodadas anteriores ficam em `ssn.1.log` a `ssn.5.log`). Toda opção pode ir na linha de comando (`--nome=valor`) ou no `ssn.cfg` (`nome = valor`); a linha de comando vale mais.

### Opções úteis

**Para jogar**

- `--window=1` abre uma janela; com `--gpu_view=1` ela mostra o jogo (a janela mostra a última imagem que o quadro desenhou). O título mostra os quadros por segundo do jogo (0 quando ele trava).
- `--display=2` escolhe a segunda tela a partir da esquerda (0 = a principal).
- `--vblank_hz=N` marca o ritmo da tela. O padrão é 240, como no build antigo: o jogo desenha quantos quadros conseguir e o desfoque de movimento fica como lá. Com 60 (o ritmo do PS4), o jogo fica preso em 60 quadros por segundo e o desfoque sai bem mais forte.
- `--dlss=quality` (ou `dlaa`, `balanced`, `performance`, `ultra_performance`) liga o DLSS pela ponte `ssn_dlss.dll` (placa NVIDIA RTX; `nvngx_dlss.dll` em `--dlss_dir=` ou ao lado do programa): a cena 3D é desenhada menor (Qualidade 1280x720, Equilíbrio 1112x624, Desempenho 952x536, Ultra desempenho 640x360) e o DLSS a completa para 1920x1080; a interface fica nítida. Com o DLSS, o balanço da câmera do próprio jogo (SMAA T2x) é desligado e o porte usa o seu (Halton).
- `--timeout_seconds=N` fecha o porte depois de N segundos (use sempre em testes).
- `--save_backups=10` quantas cópias de cada save o porte guarda antes de o jogo alterá-lo, em `local\user\savedata-backup` (0 desliga).
- `--sound=0` deixa o porte mudo (rodadas de teste).

**Mouse e controle**

- `--mouse_camera=0` faz o mouse inclinar o analógico direito em vez de girar a câmera direto.
- `--mouse_camera_speed=5.12` (graus por 100 pontos do mouse, o padrão do build antigo); `--mouse_camera_flip_x=1` / `--mouse_camera_flip_y=1` invertem; `--mouse_camera_bound=0` tira o limite de inclinação.
- `--mouse_sensitivity=32` (de 1 a 256) vale quando o mouse inclina o analógico (menus, cenas, ou com `--mouse_camera=0`).

Ícones de teclado e mouse: enquanto o teclado e o mouse são o último controle usado (uma tecla, ou um clique com o mouse preso; mover o mouse não conta), os botões do PS4 que o jogo desenha (avisos, menus, tutoriais) viram os ícones das teclas e dos botões do mouse ligados a cada botão do PS4 (Espaço no X, Shift esquerdo no círculo, WASD no analógico esquerdo, o mouse no direito...); um botão do controle, ou um analógico ou gatilho além da metade, traz de volta os do jogo. Os ícones são os do próprio projeto, em `assets\button-icons` (também procurados em `assets\button-icons` ao lado do programa). A textura dos botões vai para a placa de vídeo com 4 vezes o tamanho (2048x2048), então os ícones e os desenhos do jogo ficam nítidos em telas de 1080p ou mais; o jogo continua vendo 512x512. `--button_icons=0` desliga tudo isso. `--button_icons_find=1` mostra no log, e salva em `local\captures\button-icons\<chave>.png`, as texturas candidatas, para achar de novo a textura dos botões se ela mudar.

**Botões simulados (testes sem mãos)**

- `--pad_turn=22 --pad_turn_ms=1650` gira a câmera no segundo 22 por 1,65 s e para (vista fixa para testes); `--pad_turn_every=4` repete a virada a cada 4 s.
- `--pad_tilt=25 --pad_tilt_ms=700` inclina a câmera no segundo 25 (`--pad_tilt_down=0` para cima).
- `--pad_walk=N` a partir do segundo N empurra o analógico esquerdo para a frente e gira a câmera devagar.
- `--pad_cross_every=10` aperta X por um quarto de segundo a cada 10 s.
- `--pad_attack_every=3` aperta sozinho os botões de ataque, um por vez, a cada 3 s.
- `--pad_r2_every=10 --pad_r2_ms=4000` segura o R2 (o tiro carregado) por 4 s a cada 10 s.
- `--pad_script=40:options,43:triangle,46:down,49:cross` aperta botões em segundos marcados (250 ms cada, ou `segundo:botão:ms`).
- `--save_dialog_window=0` faz as janelas de save responderem na hora, sem perguntar.

**Testes de velocidade**

- `.\tools\speed.ps1 -Scene city` (cidade parada, save 10), `-Scene turn` (cidade com a câmera virando 0,6 s a cada 4 s, parada no lugar), `-Scene tunnel` (túnel com combate, save 06), `-Scene market` (o mercado à noite, save 34, 59% do jogo) ou `-Scene roof` (um telhado ao pôr do sol, save 32, 44%). Com `-Option nome -Rounds 2` alterna a opção desligada e ligada. No fim de cada rodada mostra a média do quadro, da placa, do leitor e do jogo, e os quadros acima de 25 ms. Com os caches prontos, o vídeo de abertura acaba perto do segundo 13 e a cena fica estável perto do 20; a cidade é medida a partir do 23 a 25, o mercado e o telhado a partir do 27, o túnel a partir do 50, e uma rodada leva de 70 a 85 s.
- `--gpu_times=1` registra no log quanto a placa trabalhou em cada etapa e o ritmo dos quadros (as linhas "pace" a cada 50 quadros); `--gpu_program_times=1` (com `--gpu_times=1`) lista a cada 10 s os programas de computação que mais custam na placa, cada um medido sozinho; `--gpu_pipeline_stats=1` mostra o que o driver usa em cada programa de computação (registradores, memória do grupo).
- `--gpu_hitch_ms=50` registra com detalhes todo quadro mais longo que isso; `python tools\hitches.py <log>` soma as travadas por causa.
- `--cpu_samples=1000 --cpu_samples_at=50` olha, a partir do segundo 50, mil vezes por segundo onde a thread do porte está, e no fim lista no log as funções onde ela mais gastou tempo (em ms por quadro) e os lugares do código do jogo onde ela mais parou; as pilhas vão para `local\captures\cpu-samples.txt`.
- `--gpu_dma_census=1` lista as cópias grandes de memória que o jogo pede à placa; `--gpu_copy_trace=35` lista as cópias dos comandos que fazem o leitor esperar a placa, a partir do segundo 35.
- `--gpu_track_census=1` (com `--gpu_times=1`) conta quantas vezes uma parte da memória parada há muito tempo volta a ser escrita (a contagem do "alarme nas gavetas", `docs/rastreio-por-protecao.md`).
- `--gpu_look_audit=1` separa as páginas que a olhada na memória inteira acha pelo que leu as suas partes no quadro seguinte (programas, só texturas, nada).
- `--gpu_touch_audit=1` faz, em cada desenho, os dois jeitos de saber o que ele lê na memória (pela análise dos programas e pelo palpite antigo) e conta as partes que só um deles pediria.
- `--gpu_sync_whole_always=1` (teste, lento) olha toda a memória do jogo antes de cada lote e conta as páginas que as olhadas normais perderiam.
- `--gpu_sync_gap=2` faz as perguntas ao Windows sobre memória escrita mais estreitas (o padrão é 16 partes de 256 KB); é o teste de regressão do congelamento de 19/11, junto com o túnel com combate. `--gpu_sync_gap_audit=1` (com um valor menor que 16) registra as páginas escritas nos vãos que só uma pergunta larga cobriria.

**Fotos e gravações**

- `--gpu_save=600` grava o quadro 600 em `local\captures\`; com `--gpu_save_all=1` grava também todas as imagens intermediárias; `--gpu_save_burst=8` grava 8 quadros seguidos a partir dele (pisca-pisca aparece como diferença entre vizinhos).
- `--gpu_frame_at=30` faz `--gpu_save=1` e `--gpu_trace=1` olharem o primeiro quadro depois do segundo 30.
- `--gpu_save_every=5` grava uma imagem a cada 5 segundos, com o segundo no nome; `--gpu_save_alpha=1` grava nessas imagens o quarto canal (transparência) em cinza, no lugar das cores; `--gpu_save_window=1` grava a imagem reduzida ao tamanho da janela, no canto de cima à esquerda (a mesma cópia que vai para a janela, sem pedir a foto à janela).
- `.\tools\shots.ps1` pede a imagem à janela do porte (nunca capture a tela inteira).
- `--frame_census=1200` grava o raio-x do quadro 1.200 em `local\captures\`.
- `--geometry_view=300` desenha a geometria da cena no processador a cada 300 quadros (precisa de `--window=1`); `--geometry_save=3` grava as três primeiras em `local\captures\`.
- `--gpu_dump_textures=200` lê de volta da placa as 200 primeiras texturas novas com três níveis ou mais (inclusive cubos e pilhas, pela última camada) e grava cada uma, com os níveis lado a lado, em `local\captures\textures\`.
- `--gpu_dump_texture=0x<endereço>` grava os bytes dessa textura, como o jogo os guarda, em `local\captures\tex-<endereço>-<quadro>.bin` cada vez que ela vai para a placa, e também lê de volta da placa os níveis dela, para seis camadas a partir de `--gpu_dump_layer=N` (as seis faces de um cubo), com o brilho multiplicado por `--gpu_dump_gain=N`; o log traz a distância de cada nível para o anterior reduzido (nível lido do lugar certo dá distância pequena).

**Olhar dentro do quadro**

- `--gpu_trace=600` lista no log as etapas do quadro 600; `--gpu_trace_pass=59` (com `--gpu_trace`) lista cada desenho da etapa 59 com os registradores e a posição dos vértices, e `--gpu_trace_pass_to=62` estende até a etapa 62; `--gpu_trace_buffers=1` acrescenta os buffers, as texturas e os dados que cada shader de vértice entrega, e a tabela de endereços de cada programa de computação.
- `--gpu_trace_target=1104f30000` (com `--gpu_trace`) lista cada desenho que pinta a imagem desse endereço, qualquer que seja o número da etapa naquele quadro; sem `--gpu_trace`, lista esses desenhos em todos os quadros; `--gpu_trace_target_to=1104f70000` estende até esse endereço (as outras camadas e tamanhos).
- `--gpu_trace_dispatch=<endereço>` (com `--gpu_trace`) lista as texturas que esse programa de computação lê; com `--gpu_probe_x/y`, a sonda mostra o que ele deixou no ponto logo depois de rodar (aparece como "after draw 9999").
- `--gpu_show_pass=52` mostra a imagem da etapa 52 como ela ficou (numa etapa só de profundidade, grava a imagem de profundidade); `--gpu_target=0` mostra um alvo das etapas de material (0 = cor); `--gpu_show=10fcdf0000` mostra o alvo desenhado nesse endereço.
- `--gpu_skip_pass=35` deixa de fora os desenhos da etapa 35 (`--gpu_skip_pass_to=40` até a 40); `--gpu_skip_ps=10edad2700` deixa de fora os desenhos desse programa de pixel (para achar qual desenho causa um defeito).
- `--gpu_probe_x=600 --gpu_probe_y=950` (com `--gpu_trace`) registra o valor que cada etapa deixou naquele ponto; junto com `--gpu_trace_pass`, mostra quais desenhos mudaram aquele ponto. `--gpu_probe_frames=400` repete a sonda por 400 quadros seguidos, para comparar um quadro ruim com os vizinhos, etapa por etapa.
- `--gpu_probe_ps=0x10dfb70600` registra, a cada desenho com esse programa de pixel, os buffers que ele usa como estão na memória do jogo e como a placa os recebeu (`--gpu_probe_card=0` só o lado do jogo; `--gpu_probe_table=64 --gpu_probe_index=45` segue uma tabela até a linha que o desenho lê).
- `--gpu_watch_x=250 --gpu_watch_y=640 --gpu_watch_w=160 --gpu_watch_h=90` registra a cada quadro a cor média desse pedaço da imagem final, e `python tools\watch_dips.py <log>` conta as quedas de brilho (tem que dar zero).
- `--gpu_watch_word=0x807d3f7b0` (e `--gpu_watch_word2`) registra uma palavra da memória do jogo sempre que ela muda (esse endereço é o nível de resolução das partículas: 0 inteira, 1 metade, 2 um quarto).
- `--gpu_watch_textures=1` registra cada textura reenviada porque o jogo mudou os bytes.
- `--gpu_zero_texture=1073279100` faz todos os programas lerem essa textura como zero (para saber quanto ela pesa na imagem).
- `--gpu_debug_ps=10edad2700` faz esse programa de pixel escrever, sem mistura, no lugar da cor, os valores que recebe (`--gpu_debug_attr=3`: o atributo 3) ou os que calcula (`--gpu_debug_reg=14`: os registradores v14 a v16 no fim do programa), em escala logarítmica, para que qualquer tamanho caiba. Com `--gpu_debug_at=134`, os registradores como a instrução nesse byte do programa os deixou, em vez do fim; com `--gpu_debug_end=7` junto, o terceiro valor passa a ser o registrador v7 no fim do programa (para separar os pontos pela opacidade final). Atenção: um programa que grava em mais de um ponto só mostra a captura nas gravações que vêm depois dela, e a imagem pode ser alterada por etapas seguintes do quadro: ler o valor com `--gpu_trace=1 --gpu_probe_x/y`, logo depois do programa, e não no arquivo salvo no fim do quadro. Enquanto essa opção está ligada, as partículas desse programa aparecem como formas pretas ou coloridas opacas: é o teste, não um defeito. Com `--gpu_save_all=1`, a imagem bruta (`.bin`) guarda esses valores.
- `--gpu_debug_cs=10edafa400 --gpu_debug_at=13a0 --gpu_debug_reg=15` faz esse programa de computação gravar, nas imagens que ele escreve, os registradores v15 a v17 como a instrução daquele ponto do programa os deixou (mesma escala logarítmica); `--gpu_debug_int=1` grava os registradores como números inteiros.
- `--gpu_stand_in=1` troca os shaders de pixel das etapas de material por um cinza que mostra o relevo; `--gpu_compute=0` desliga os shaders de computação.

**Conferir o tradutor** (a rodada completa está no `AGENTS.md`)

- `--translator_check=1` compara cada shader de vértice traduzido com o interpretador; `--shader_dump=1` grava os shaders traduzidos em `local\captures\spirv\`.
- `--compute_check=1` compara com o interpretador os shaders de computação que ele já sabe rodar, no primeiro despacho de cada um: o que a placa leu e o que gravou. Diferenças vão para `local\captures\compute-check\`; o fim do log traz os totais e as instruções que ainda seguram os outros programas. Também avisa quando um programa escreve um número absurdo (acima de 10^15). `--compute_check_threads=16384` limita as threads interpretadas por programa; `--compute_check_program=929B8015` confere só um. Como funciona: `docs/compute-check.md`.
- `--vk_validation=1` liga a camada de validação do Vulkan; precisa do kit do Vulkan instalado e de `vulkan_sdk_dir` no `ssn.cfg`.
- `--scan_packs=1` só lê os pacotes de shaders do jogo e grava os registros dos programas de computação no cache, sem janela e sem iniciar o jogo; com `--scan_translate=1` junto, passa todos os programas dos pacotes pelo tradutor e lista os recusados (censo do jogo inteiro, uns 30 s); `--scan_dump_a=<nome>` e `--scan_dump_b=<nome>` gravam a tradução desses programas em `local\captures\spirv-packs` para o `spirv-val`.
- `--gpu_spirv_override=1` (teste) troca a tradução de um programa de computação pelo arquivo `local\captures\spirv-override\cs_<endereço>_<palavras>.spv` (ou `cs_<endereço>.spv`), quando existe.

**Programas e caches**

- `--gpu_shader_cache=0` desliga o cache dos programas de computação; `--gpu_spirv_salt=N` (só para testes) faz o driver da placa compilar todos os shaders do zero, como depois de uma mudança no tradutor; `--gpu_cache_name=frio1` usa outra pasta (vazia) em `local\cache` e, com um `--gpu_spirv_salt` novo, dá uma rodada "a frio" sem apagar nada.
- `--gpu_cache_by_build=1` volta a refazer as traduções a cada build novo (como antes de 20/11); `--gpu_translation_preload=0` lê cada tradução guardada do arquivo só quando um desenho pede (normalmente elas são lidas na abertura).
- `--gpu_pack_programs=0` desliga a leitura dos programas de computação dos arquivos do jogo (aí vale a busca na memória do jogo, que `--gpu_scan_programs=0` desliga); `--gpu_scan_hold=0` desliga a espera pelo preparo; `--gpu_draw_hold=0` volta a mostrar os quadros de carga incompletos (sem esconder nem esperar).
- `--gpu_translate_ahead=0` traduz os programas de vértice e de pixel na thread do jogo, como antes (normalmente as threads auxiliares traduzem); `--gpu_textures_ahead=0` desembaralha as texturas novas na thread do jogo, como antes.
- `--gpu_card_textures=0` volta a desembaralhar as texturas novas no processador, com o desenho esperando (desde 20/11 a placa faz isso por padrão, no mesmo lote do desenho que as pede); `--gpu_tiny_textures_here=0` volta a mandar as texturas minúsculas (até 64x64) para os ajudantes; `--gpu_texture_blocks=0` dá a cada textura nova a sua própria memória na placa (normalmente ela sai de blocos grandes).
- `--gpu_prepare_at_start=0` desliga o preparo antes do primeiro quadro (para testes rápidos): os programas e os pipelines voltam a ser feitos pelas threads auxiliares com o jogo rodando, e alguns desenhos ficam de fora nos primeiros quadros de cada lugar novo. Ligado (o padrão), o porte para no primeiro desenho do jogo e, com todos os núcleos, traduz os programas de computação do cache e os programas de vértice e de pixel das listas de pipelines e monta todos os pipelines, mostrando o andamento numa janelinha por cima do jogo (o título da janela some em tela cheia) e no log (linhas `start:`). Da segunda partida em diante isso leva poucos segundos. Rodadas com `--timeout_seconds` curto logo depois de uma mudança no tradutor devem usar `--gpu_prepare_at_start=0`.
- **Listas de pipelines.** Cada pipeline fica guardado como uma "receita": os hashes do código dos dois programas, o estado da placa de que a tradução depende e o estado fixo do pipeline, sem a tradução. Por isso a receita continua valendo quando o tradutor muda: na partida seguinte, os programas são traduzidos de novo e os pipelines montados com a tradução nova. A lista do jogador fica em `<user_dir>\gpu\pipelines.bin` (só cresce: cada pipeline que nenhuma lista tinha entra na hora, com uma linha `is in no list` no log) e o código dos programas em `<user_dir>\gpu\code`; a lista distribuída com o porte é `assets\pipelines.bin`. As traduções da última preparação ficam num arquivo só, `local\cache\<nome>\translations\prepared_<versão do tradutor>.bin`, e o cache de pipelines do driver em `<user_dir>\gpu\driver_cache.bin` (refeito quando é de outra placa ou de outro driver).
- **Gerar a lista distribuída** com os saves de teste fixos: rodar as cenas de `tools\speed.ps1` (`-Scene city`, `turn`, `tunnel`, `market` e `roof`; elas usam `local\user-test` como pasta do usuário, então a lista das rodadas fica em `local\user-test\gpu\pipelines.bin`) e depois `build\RelWithDebInfo\ssn.exe --user_dir=local\user-test --pipeline_list_out=assets\pipelines.bin`, que junta essa lista à do repositório (sem repetir e em ordem fixa, para o diff mostrar só o que entrou) e sai. A lista só tem números (hashes, endereços e registradores), nada do código do jogo. Rodar as cenas de novo até o log não ter mais nenhuma linha `is in no list`.

**Chaves que desligam correções de imagem** (para ver o defeito de novo)

- `--gpu_clip_plane=0`: o reflexo da água deixa de ser cortado na linha da água (voltam as faixas escuras no mar).
- `--gpu_whole_attributes=0`: volta o pisca-pisca da caixa do cais.
- `--gpu_flat_parameters=0`: voltam os discos brancos da chuva e as faixas de fumaça (19/11).
- `--gpu_cube_arrays=0`: o asfalto molhado volta a ficar fosco e quase preto (19/11).
- `--gpu_vertex_textures=0`: as janelas distantes voltam a ser placas pretas (19/11).
- `--gpu_cube_pad_first=0`: volta a disposição antiga dos níveis dos mapas cúbicos (reflexos borrados pretos ou com lixo: véu cinza na roupa no túnel, asfalto molhado sem brilho); `--gpu_stack_pad=0` faz o mesmo para as pilhas de camadas (texturas de partículas).
- `--gpu_linear_attributes=0`, `--gpu_layers_by_address=0` e `--gpu_dual_source=0`: voltam as faixas e retângulos semitransparentes sobre a cena (18/11).
- `--gpu_targets_by_format=0`: volta a escolha antiga da imagem lida (a desenhada por último, qualquer formato).
- `--gpu_window_scissor=0`: as listas dos menus voltam a vazar do painel.
- `--gpu_clock_as_ps4=0`: volta ao relógio antigo da placa.

**Chaves que desligam ganhos de velocidade** (para comparar)

- `--gpu_pixel_memo=0`: todo desenho procura de novo o programa de pixel, as texturas e os samplers, mesmo igual ao anterior.
- `--gpu_target_memo=0`: todo desenho procura de novo as imagens em que desenha, mesmo iguais às do anterior.
- `--gpu_pixel_memo_textures=0`: um desenho com dados diferentes do anterior mas as mesmas texturas volta a refazer toda a escolha do programa de pixel.
- `--gpu_foresee_always=1`: a olhada adiante nos comandos, atrás de programas de computação novos, roda a cada envio do jogo mesmo com todos já preparados a partir dos arquivos do jogo (como antes de 21/11).
- `--gpu_touch_analysed=0`: o que cada desenho lê volta a ser adivinhado pelos dados dos programas (o jeito de antes de 21/11).
- `--gpu_touch_thread=0`: a conta do que cada desenho lê volta para a thread principal.
- `--gpu_record_thread=0`: a thread principal grava ela mesma os comandos de cada desenho.
- `--gpu_submit_thread=0`: a thread principal entrega ela mesma os lotes ao driver da placa.
- `--gpu_pipeline_memo=0`: todo desenho procura o pipeline, mesmo igual ao do desenho anterior.
- `--gpu_frame_ahead=0` volta a esperar a placa no fim de cada quadro; `--gpu_async=0` espera a placa terminar cada lote; `--gpu_flush_submits=1` manda um lote pra placa a cada envio de comandos do jogo.
- `--gpu_card_copies=0` volta a fazer no processador as cópias pequenas que o jogo pede à placa; `--gpu_mirror=0` faz a placa ler direto as páginas do jogo (lento); `--gpu_vertex_formats=0` traduz os shaders de vértice sem fixar o formato dos dados.
- `--gpu_look_read_only=1` (desligada por padrão): a olhada na memória inteira só lê as marcas das páginas escritas e nada espera por ela. Sozinha ela custa uns 0,3 a 0,6 ms no mercado, e junto com o leitor numa thread própria os dois também perdem (16,1 e 15,4 contra 15,2 e 14,8 ms, 21/11).
- `--gpu_reader_thread=1` (desligada por padrão): as chamadas do jogo só deixam bilhetes, e uma thread própria ("command reader") roda os comandos. Sozinha perde uns 0,7 ms no mercado; o teto do ganho é de uns 1,2 ms (`docs/jogo-e-porte-juntos.md`).
- `--render_scene_height=N` (teste, 21/11): só a cena 3D desenha com N linhas; a imagem final e a interface ficam em 1080p e o último passo do jogo aumenta a cena (como no PS4 Pro). A 720p: túnel com combate de uns 86 para uns 122 quadros por segundo, mercado de 75 para 81, com a cena um pouco mais macia. É onde o DLSS vai entrar.
- `--render_height=N` (teste, 21/11): o jogo inteiro, interface incluída, desenha com N linhas em vez de 1080 (720: 1280x720). Só com o executável da atualização 1.07. Para medir quanto a placa ganha com menos pixels (`docs/dlss.md`).
- Testes: `--gpu_barrier_every_dispatch=1` faz cada programa de computação esperar os anteriores; `--gpu_honor_waits=1` (trava) faz o leitor esperar nos pontos em que o jogo manda a placa esperar.

## Saves novos com a tecla F7 (build antigo)

Pra juntar saves de qualquer ponto do jogo (cutscenes, sprays, poderes), jogando no build antigo:

1. Abra o jogo pelo atalho **"inFAMOUS Dev (F7 guarda save)"** da área de trabalho. Ele abre o atalho "inFAMOUS Dev" de sempre e fica esperando, sem janela.
2. Com o jogo na frente, aperte **F7**. Deu certo: toca o som `local\tools\sounds\f7-salvo.mp3` (sem o arquivo, o som de aviso do Windows). Algo falhou: o som de erro do Windows (o motivo fica em `local\test-saves\save-capture.log`). Os sons saem pelo caminho normal do Windows, no mesmo alto-falante e volume do jogo.
3. Cada F7 cria uma pasta nova em `local\test-saves\`, por exemplo `04-f7-2026-11-16_20h15m32s`, com:
   - `foto.png`: a tela no instante da tecla;
   - `CUSA00004\`: cópia das três vagas de save do jogo (o jogo volta no último ponto de salvamento antes da foto, não no instante exato);
   - `LEIA.txt`: quando foi guardado.
4. O programinha fecha sozinho quando o jogo fecha. Ele não muda nada no build antigo e só lê os saves dele.

O programa é `tools\save-capture\save_capture.cpp`, compilado junto com o porte (`build\RelWithDebInfo\save-capture.exe`); o atalho usa uma cópia em `local\tools\`, pra que uma recompilação não esbarre nele com o jogo aberto.

## Próximo passo

**Meta do dono (21/11): o jogo fluido a pelo menos 144 quadros por segundo (6,9 ms por quadro).** Hoje (21/11, manhã): uns 77 no mercado à noite (13,1 ms), 88 na cidade parada (11,4 ms), 80 no telhado (12,4 ms) e 86 no túnel com combate (11,7 ms). Nos quatro, a placa (9,2 a 10,2 ms) já trabalha mais que o leitor (6,6 a 9,5 ms). Não é limite do PC (Ryzen 7 9800X3D, RTX 4060): o peso vem de traduzir. No mercado (21/11, manhã), o leitor leva uns 9,8 ms por quadro dentro das chamadas do jogo, o trabalho próprio do jogo uns 3,4 ms e a placa 10,2 ms, ao mesmo tempo; a olhada na memória inteira leva 2,15 ms num ajudante.

### ~~Antes do passo 1: dois ajustes achados na revisão de 21/11~~ (feitos em 21/11)

- Num quadro sem nenhum lote, a olhada na memória inteira do quadro seguinte começa por cima da anterior, que ainda não foi usada: as páginas que a anterior achou se perdem e a thread principal espera ela terminar. Corrigido: enquanto houver uma olhada não usada, outra não começa (nos dois modos).
- A análise dos programas (o que cada desenho lê) não esquece os registradores escritos por algumas instruções da placa (`v_readlane_b32` e outras que gravam em registradores escalares): uma leitura por um registrador assim pode ser seguida até o lugar errado. Nenhum defeito visto por causa disso. Corrigido: a análise esquece o registrador escrito por `v_readlane_b32` e por `v_readfirstlane_b32`, também na forma longa (VOP3).

### A ordem combinada com o dono

1. **O jogo e o porte trabalhando ao mesmo tempo**, em vez de um esperar o outro (o build antigo faz assim: 107 a 113 quadros por segundo na cidade). Plano em [docs/jogo-e-porte-juntos.md](docs/jogo-e-porte-juntos.md).
   - Feito em 21/11: a medida (a olhada inteira, 2,15 ms no mercado, não acha nada que os lotes não achem: `--gpu_look_audit=1`) e a olhada que só lê as marcas (`--gpu_look_read_only`, pronta e desligada).
   - Feito e medido em 21/11: o leitor dos comandos numa thread própria (`--gpu_reader_thread`, desligada). O teto deste passo é de uns 1,2 ms, não 3 ms: depois de esperar a placa terminar a computação, o jogo faz um trecho que depende desse resultado e não corre junto. No mercado, ligada, ela ainda perde (15,5 contra 14,7 ms). **Este passo sai da frente**; volta quando o resto estiver barato o bastante para esse 1 ms contar.
   - Medido de novo na manhã de 21/11, depois das outras melhorias: ainda perde (14,49 e 14,24 contra 13,49 e 13,93 ms), porque o primeiro lote do quadro seguinte passa a esperar a olhada na memória inteira (1,6 ms).
   - Se não bastar: o "alarme nas gavetas" (`docs/rastreio-por-protecao.md`, engavetado em 20/11), que tira a olhada inteira de vez, mas pede uma mudança de regra do `AGENTS.md`.
2. **Mais trabalho em threads ajudantes.** Feito em 21/11: a conta do que cada desenho lê (`--gpu_touch_thread`), a gravação dos comandos de cada desenho (`--gpu_record_thread`) e a entrega dos lotes ao driver da placa (`--gpu_submit_thread`); também ficou mais barato o que sobra na thread principal (só a memória que os programas leem, `--gpu_touch_analysed`; a mesma resposta do desenho anterior, `--gpu_pixel_memo` e `--gpu_target_memo`; os contadores das ajudantes cada um no seu pedaço de memória). O que ainda pesa no leitor, pelas medidas do mercado do fim da noite de 21/11 (desenhos 5,6 ms no total): a escolha dos programas de pixel (2,2 ms por quadro), os bilhetes da gravação (1,1 ms) e os programas de vértice (0,9 ms); fora dos desenhos, achar e levar as páginas escritas (uns 1,8 ms) e a computação (0,7 ms). Dos uns 3 ms do jogo, 0,86 ms são o jogo esperando a placa terminar a computação que acabou de mandar: no começo de cada quadro a placa ainda está no fim do quadro anterior (`docs/jogo-e-porte-juntos.md`). Uma placa mais rápida no fim do quadro (DLSS) também corta essa espera. Um próximo candidato: a ajudante que já conta o que cada desenho lê também perguntar ao Windows por essas partes na hora, em vez de o leitor perguntar no fim do lote.
3. **DLSS** (pedido do dono em 21/11). Ainda falta no porte. Ajuda na velocidade da placa, e a do build antigo não ficou boa. Plano e fatos em [docs/dlss.md](docs/dlss.md): o que o build antigo já sabia do jogo (o SMAA T2x, o jitter, os oito valores do tamanho de desenho) e a pesquisa de 21/11 na comunidade (o Bloodborne emulado, que o dono considera o projeto mais avançado da cena, e um outro porte do próprio Second Son). No mercado, o lugar mais pesado, o leitor ainda segura o quadro e o DLSS daria pouco; mas nos lugares mais leves a placa já segura: no túnel com combate, desenhando a 720p (`--render_height=720`), o quadro vai de 86 para 122 quadros por segundo (21/11). Decidido em 21/11: o código da NVIDIA entra por uma DLL ponte à parte (`dlss-bridge\`, licença MIT), carregada na hora.
   - Feito em 21/11, sem código da NVIDIA: o teste `--render_scene_height=N` desenha só a cena com menos pixels e o último passo do jogo a aumenta para 1080p, com a interface nítida (o caminho do PS4 Pro, onde o DLSS entra); a 720p, o túnel com combate vai de uns 86 para uns 122 quadros por segundo e o mercado de 75 para 81. O fim do quadro já está mapeado em `docs/dlss.md` (os vetores de movimento, o resolve do SMAA T2x, o último passo). Depois, o DLSS no lugar do resolve e do último passo, e o jitter próprio.
   - Feito em 21/11: a ponte `ssn_dlss.dll` liga a NGX da NVIDIA no dispositivo Vulkan do porte (`--dlss=quality`); a armadilha de memória do CUDA não aparece aqui. Os tamanhos para 1920x1080: Qualidade 1280x720, Equilíbrio 1114x626, Desempenho 960x540. Os fatos do guia da NVIDIA estão em `docs/dlss.md`. Falta: o jitter próprio, os vetores de movimento, o DLSS no lugar do resolve e do último passo, os modos e a imagem final no tamanho da tela.
   - Feito em 21/11: **o DLSS no jogo** (`--dlss=quality`). A profundidade da cena é guardada quando termina o passo dos vetores; no último passo, o DLSS completa a cena para 1920x1080 numa imagem própria e o passo do jogo a lê no lugar da cena. Validação sem mensagens, imagem certa no túnel com combate; o DLSS custa uns 1,5 ms da placa em Qualidade. Falta: o histórico zerado em menus e cargas, os outros modos e a imagem final no tamanho da tela.
   - Feito em 21/11: o viés das texturas nos desenhos deslocados (log2(desenho/saída) − 1, o valor do guia da NVIDIA: −1,58 em Qualidade).
   - Feito em 21/11: o jitter próprio. O balanço do SMAA T2x do jogo sai (uma instrução de `CameraJitter`, achada pelo porte de kam0n4ik) e o porte desloca os desenhos da cena (Halton, 18 posições em Qualidade), passando o mesmo valor ao DLSS. Uns 4.170 desenhos deslocados por quadro no túnel; validação sem mensagens.
4. **Medir o que sobra.** Depois, nesta ordem:
   - traduzir melhor os programas da placa: o de iluminação leva 2,76 ms dos 4,17 ms de computação no combate e o driver o compila com 80 registradores por thread (`--gpu_pipeline_stats=1`); limpar o código traduzido de um jeito genérico não ajudou (20/11). Cada instrução dele leva uma escolha que guarda o valor antigo nas pistas desligadas; tirar todas de uma vez não serve para medir (21/11: os laços dele terminam desligando pistas e ele ficou 5 vezes mais lento). O próximo passo é uma análise por trecho do código, ou o perfilador da placa (Nsight) nesse programa;
   - cortar as esperas da placa entre etapas: ela fica uns 29 a 32% do quadro parada em barreiras (Nsight, 20/11); juntar trocas de formato numa barreira só não mudou nada;
   - por último, se ainda faltar: montar os comandos do PC direto onde o jogo decide o que desenhar, no nível do motor do jogo, sem passar pelas listas do PS4. É o maior ganho possível, mas é específico deste jogo e um projeto à parte.

Recompilar o código do jogo não vale a pena: ele já roda direto no processador do PC (uns 3 ms por quadro).

### Também em aberto (fora da ordem de velocidade)

- **Defeitos de imagem concretos** (vêm antes da cor, pedido do dono em 21/11). Nenhum relato aberto do dono. Ficam só pistas, sem defeito visível ligado a elas: os níveis menores do atlas de partículas de 64×64 não são usados (juntá-los não mudou nada na chuva, 19/11); uma pilha de 4 máscaras de sombra em `0x1108420000` e uma de profundidade em `0x1100510000` que nenhuma etapa desenha e que estão zeradas; 4 texturas lidas como zero (pilhas "2D em blocos" que nenhuma etapa desenha).
- **Desenho indireto com a quantidade de desenhos vinda da memória** (DRAW_INDEX_INDIRECT_COUNT_MULTI): ainda não visto nas cenas; contado no log se aparecer. Conferir partículas e explosões numa luta (save da cidade). (Marco 4.)
- **Instruções que o tradutor ainda recusa**, no jogo inteiro (censo `--scan_packs=1 --scan_translate=1`, refeito em 19/11): sobram 5 programas, nenhum nas cenas testadas. Quatro são de computação, escritos na codificação da geração seguinte de placas (um operando de número 249, que o PS4 comum não roda). O quinto é um programa de pixel que monta uma lista com `ds_append` e grava os dados num buffer, coisa que o tradutor ainda não faz em programas de pixel. Depois de cada instrução nova: rodar o censo de novo e a conferência do tradutor. (Marco 4.)
- **Comparação automática com o interpretador** (`docs/compute-check.md`): computação feita, faltam os programas que leem texturas (7 no save 06), o de passo travado (1) e, em outras cenas, barreiras e atômicos da memória do grupo; programas de pixel: ainda não começou; programas de vértice: 7 do save 06 ficam de fora porque o interpretador não conhece uma instrução deles. (Marco 4.)
- **Preparo da primeira partida:** desde 21/11 os programas e os pipelines conhecidos ficam prontos antes do primeiro quadro (`--gpu_prepare_at_start`, veja as opções). Falta: gerar e versionar `assets\pipelines.bin` com as cenas de teste; medir quanto a primeira partida leva de verdade (estimativa pelas contas do censo: uns 2 a 4 minutos depois de uma mudança no tradutor com o cache do driver vazio, quase tudo compilação do driver; poucos segundos nas seguintes); e as rotinas de leitura de vértices que o jogo monta enquanto roda (quase todo programa de vértice chama uma). Elas não estão nos pacotes nem podem ir para o repositório, então num computador novo as receitas que dependem delas só ficam prontas a partir da segunda partida. Saída possível: montar essas rotinas no porte a partir das tabelas de entrada dos programas de vértice.
- **Controle:** o sensor de movimento existe desde 21/11 (DualSense e DualShock 4, com fio ou Bluetooth: o giroscópio e o acelerômetro deles; sem sensor: no controle de Xbox, um modo sensor que liga com L3+R3, A segurado = de lado, X segurado = chacoalhar, analógico direito mira, analógico esquerdo = um dedo no touchpad; fora do modo, o direcional para cima também aperta o touchpad à esquerda, para sugar, e o Back à direita, os dois juntos dois dedos; no teclado, teclas fixas sem modo, Z segurado = de lado, X segurado = chacoalhar, o mouse mira enquanto Z ou X está segurado, M = Options; T segurado põe um dedo no touchpad que o mouse move), ainda não conferido pelo dono no tutorial do grafite. O touchpad do DualSense e do DualShock 4 passa os dedos reais (até dois, deslizar e segurar) desde 21/11. O som do alto-falante do controle toca junto do som principal desde 21/11. A vibração vai também para o controle de Xbox, e a cor da luz do controle vai para o DualSense e o DualShock 4, desde 21/11. (Marco 5.)
- **Som:** toca sempre (conferido pelos registros); a biblioteca de decodificação de áudio do PS4 (Ajm) não é pedida nas cenas testadas. Falta conferir a qualidade ouvindo. (Marco 5.)
- **Cor geral** (deixada para depois a pedido do dono em 21/11): o porte sai um pouco mais contrastado e saturado que o build antigo, com degraus em degradês suaves. A imagem de luz (16 bits) chega lisa ao ajuste final de tons e a diferença nasce ali; a exposição e os parâmetros de contraste e saturação ainda não foram conferidos. O build antigo troca o anti-serrilhado temporal do jogo pelo DLAA, que suaviza degradês. Referência real desde 21/11: uma foto 4K do dono num PS5, no começo da luta do túnel, bem parecida com o build antigo. (Marco 4.)
- **Marco 6:** ordenação das partículas, ritmo acima de 60 quadros por segundo como padrão, idioma e DLC, interface em 1080p, opções gráficas e launcher (`docs/PROJETO.md`).
- **Por último, depois de tudo** (pedido do dono em 20/11): um contador de FPS desenhado num canto da imagem, no estilo do contador da Steam (pequeno, com cor de fundo, posição escolhível), escrito do zero neste projeto. Até lá, o FPS aparece no título da janela.

O teste do pisca-pisca (`.\tools\flicker_test.ps1`) deixou de ser rotina em 21/11: só se aparecer pisca-pisca numa foto ou num relato do dono (`AGENTS.md`).

### Já feito (detalhes no CHANGELOG)

- **Imagem:** o pisca-pisca da caixa do cais (18/11); as faixas semitransparentes e o Delsin "meio transparente" (18/11); o asfalto molhado sem reflexo, as janelas distantes pretas, o céu lavado, as sombras escuras demais e as caixas claras da enfermaria (18 a 20/11); as faixas escuras no mar (plano de corte do reflexo, 20/11); os relatos do dono de 18 e 19/11 (carros brancos, fumaça errada, pingos como discos brancos, tela vermelha ao abrir, clarão amarelo no fim da carga).
- **Travadas e objetos atrasados:** programas de computação prontos antes do jogo; carga de cena que só mostra o quadro inteiro; traduções guardadas que pertencem ao tradutor, não ao build; pipelines e traduções de vértice e de pixel guardados entre execuções; a placa desembaralha as texturas novas no mesmo lote do desenho (andando 150 s pela cidade, de 1.581 desenhos esperando por textura para 1). O engasgo ao virar a câmera caiu de 60 a 88 ms para 25 a 33 ms (20/11). O dono disse que os objetos atrasados "provavelmente" estão resolvidos (21/11).
- **Velocidade:** menos esperas pela placa (18/11); menos lotes por quadro e menos comandos de estado (19/11); a olhada na memória inteira fora do caminho do quadro (19/11); o congelamento com perguntas estreitas (`--gpu_sync_gap=2`) corrigido (19/11); a placa desembaralha as texturas (20/11); desenhos mais baratos (20/11); em 21/11, só a memória que os programas leem, a conta disso numa thread ajudante, a gravação dos desenhos numa thread ajudante, a mesma resposta (também com as mesmas texturas) e as mesmas imagens do desenho anterior, os contadores das ajudantes cada um no seu pedaço de memória, e a olhada adiante nos comandos só quando falta algum programa (no mercado, de uns 19 ms para 13,2 ms por quadro). Descartados depois de medir: pipelines compartilhados por mistura de cores, a olhada inteira em vários núcleos, a espera só pelo lote que escreve a página, pular a procura de memória de desenhos repetidos, a busca de textura lembrando a última, copiar só as palavras de tabela usadas, ligar a memória do jogo uma vez por lote como buffer de índices, perguntar por uma parte quieta só uma vez por chamada do jogo, a olhada adiante copiando só os registradores de que precisa e lembrar o programa de vértice do desenho anterior.
- **Conferências e ferramentas:** a comparação automática dos programas de computação (16/11); `--cpu_samples`, `--gpu_program_times`, `--gpu_pipeline_stats` e `tools\speed.ps1`.
- **Saves e jogo:** cópia de segurança dos saves; janelas de save do sistema numa janela própria do porte (o menu de carregar funciona, 19/11); a demora de 34 s antes do primeiro quadro (16/11); teclado igual ao do build antigo e mouse direto na câmera (20/11); teclas trocadas dentro do jogo, na janela do F1 (21/11).

Histórico: [CHANGELOG.md](CHANGELOG.md). Instruções pra agentes: [AGENTS.md](AGENTS.md).
