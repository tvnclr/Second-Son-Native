# Second Son Native

Porte de **inFAMOUS Second Son** (PS4, atualização 1.07) pra Windows, escrito do zero.

O código original do jogo roda direto no processador do PC. Este projeto fornece o que o console fornecia: carregador, sistema, placa de vídeo (Vulkan), som, controle e saves. O jogo não vem junto: você usa a sua própria cópia.

- **Origem:** projeto novo, iniciado em 14/11/2026. Nenhum código de outro projeto está aqui; os projetos estudados estão listados em [docs/PROJETO.md](docs/PROJETO.md).
- **Branches:** `dev` (trabalho em andamento).
- **Licença:** GPL-3.0 (arquivo `LICENSE`).

## Estado atual (16/11/2026)

**Marcos 1, 2 e 3 concluídos; marcos 4 e 5 em andamento. O porte passa a abertura (com o vídeo), começa um jogo novo ou continua um save, e mostra o jogo: cais, enfermaria, túnel e cidade. Roda a 60 quadros por segundo (o limite do próprio jogo) na maior parte do tempo, também na cidade; numa rodada de 10 minutos andando pela cidade, a memória de vídeo ficou em ~6 GB e estável. Já tem som, vídeos, e controle (DualSense, controle de Xbox, ou teclado e mouse). As travadas de "primeira vez" dos efeitos (fumaça, partículas, poderes) acabaram em 18/11: o porte prepara todos os programas de computação a partir dos arquivos do jogo antes de o jogo começar (uns 2 minutos só na primeira partida, 1 segundo nas seguintes).**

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

A tradução é conferida de quatro jeitos: os shaders de vértice contra um interpretador que roda os mesmos shaders no processador (`--translator_check=1`, 714 de 714 batem no save 06); os de computação que o interpretador já sabe rodar, palavra por palavra do que a placa grava (`--compute_check=1`, 7 de 7 batem no save 06); todos os shaders no verificador oficial (`spirv-val`, 808 módulos), e a execução com a camada de validação do Vulkan. Na primeira execução as etapas aparecem aos poucos, enquanto o driver da placa prepara os shaders em segundo plano; o jogo não espera. Nos testes de 16/11 todos os programas que o jogo usou foram traduzidos; se algum for recusado, com `--shader_dump=1` o código dele fica guardado em `local\captures\refused\` (lido por `python tools\gcndis.py`).

Os programas de computação que o jogo já usou ficam guardados em `local\cache\compute\` (o código de cada um e o estado de que a tradução depende). Na abertura seguinte, threads auxiliares preparam todos enquanto o jogo carrega, e o jogo os encontra prontos. Só um programa que nunca apareceu ainda faz o jogo esperar na primeira vez.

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
- `--gpu_view=1` desenha o quadro do jogo na placa de vídeo (precisa de `--window=1`); a janela mostra a última imagem que o quadro desenhou. `--gpu_save=600` grava o quadro 600 em `local\captures\`; com `--gpu_save_all=1` grava também todas as imagens intermediárias; `--gpu_save_burst=8` grava 8 quadros seguidos a partir dele (pisca-pisca aparece como diferença entre vizinhos). `--gpu_dump_textures=200` lê de volta da placa as 200 primeiras texturas novas com três níveis ou mais e grava cada uma, com os níveis lado a lado, em `local\captures\textures\`. `--pad_turn=22 --pad_turn_ms=1650` gira a câmera no segundo 22 por 1,65 s e para (vista fixa para testes). `--gpu_watch_x=250 --gpu_watch_y=640 --gpu_watch_w=160 --gpu_watch_h=90` registra a cada quadro a cor média desse pedaço da imagem final, e `python tools\watch_dips.py <log>` conta as quedas de brilho (o teste do pisca-pisca: tem que dar zero); `--gpu_probe_frames=400` (com `--gpu_trace` e `--gpu_probe_x/y`) repete a sonda por 400 quadros seguidos, para comparar um quadro ruim com os vizinhos, etapa por etapa; `--gpu_probe_ps=0x10dfb70600` registra, a cada desenho com esse programa de pixel, os buffers que ele usa como estão na memória do jogo e como a placa os recebeu (`--gpu_probe_card=0` só o lado do jogo; `--gpu_probe_table=64 --gpu_probe_index=45` segue uma tabela até a linha que o desenho lê); `--gpu_whole_attributes=0` desliga a correção do pisca-pisca (para ver o defeito de novo); do mesmo jeito, `--gpu_linear_attributes=0`, `--gpu_layers_by_address=0` e `--gpu_dual_source=0` desligam as três correções das faixas sobre a cena. `--gpu_watch_word=0x807d3f7b0` (e `--gpu_watch_word2`) registra uma palavra da memória do jogo sempre que ela muda (esse endereço é o nível de resolução das partículas: 0 inteira, 1 metade, 2 um quarto); `--gpu_clock_as_ps4=0` volta ao relógio antigo; `--scan_packs=1` só lê os pacotes de shaders do jogo e grava os registros dos programas de computação no cache, sem janela e sem iniciar o jogo; com `--scan_translate=1` junto, passa todos os programas dos pacotes pelo tradutor e lista os recusados (censo do jogo inteiro, uns 30 s); `--gpu_pack_programs=0` desliga essa leitura (aí vale a busca na memória do jogo, que `--gpu_scan_programs=0` desliga) e `--gpu_scan_hold=0` desliga a espera pelo preparo; `--gpu_draw_hold=0` volta a mostrar os quadros de carga incompletos (sem esconder nem esperar); `--vblank_hz=240` deixa o jogo desenhar mais de 60 quadros por segundo; `--gpu_frame_ahead=0` volta a esperar a placa no fim de cada quadro; `--gpu_card_copies=0` volta a fazer no processador as cópias pequenas que o jogo pede à placa; `--gpu_copy_trace=35` lista as cópias dos comandos a partir do segundo 35; `--gpu_cache_name=frio1` usa outra pasta (vazia) em `local\cache` e, com um `--gpu_spirv_salt` novo, dá uma rodada "a frio" sem apagar nada; `--pad_attack_every=3` aperta sozinho os botões de ataque, um por vez, a cada 3 s; `--pad_r2_every=10 --pad_r2_ms=4000` segura o R2 (o tiro carregado) por 4 s a cada 10 s; `python tools\hitches.py <log>` soma as travadas por causa. `--cpu_samples=1000 --cpu_samples_at=50` olha, a partir do segundo 50, mil vezes por segundo onde a thread do porte está, e no fim lista no log as funções onde ela mais gastou tempo (em ms por quadro) e os lugares do código do jogo onde ela mais parou; as pilhas vão para `local\captures\cpu-samples.txt`. `--gpu_targets_by_format=0` volta à escolha antiga da imagem (a desenhada por último, qualquer formato); `--gpu_barrier_every_dispatch=1` (teste) faz cada programa de computação esperar os anteriores; com `--gpu_trace_dispatch` e `--gpu_probe_x/y`, a sonda mostra o que o programa deixou no ponto logo depois de rodar (aparece como "after draw 9999"). `--gpu_dma_census=1` lista as cópias grandes de memória que o jogo pede à placa. `--gpu_watch_textures=1` registra cada textura reenviada porque o jogo mudou os bytes; `--gpu_sync_whole_always=1` (teste, lento) olha toda a memória do jogo antes de cada lote e conta as páginas que as olhadas normais perderiam; `--gpu_honor_waits=1` (teste, trava) faz o leitor esperar nos pontos em que o jogo manda a placa esperar. `--gpu_save_every=5` grava uma imagem a cada 5 segundos, com o segundo no nome. `--gpu_frame_at=30` faz `--gpu_save=1` e `--gpu_trace=1` olharem o primeiro quadro depois do segundo 30. `--gpu_probe_x=600 --gpu_probe_y=950` (com `--gpu_trace`) registra o valor que cada etapa deixou naquele ponto; `--gpu_show_pass` numa etapa só de profundidade grava a imagem de profundidade.
- Pra olhar dentro do quadro: `--gpu_trace=600` lista no log as etapas do quadro 600; `--gpu_show_pass=52` mostra a imagem da etapa 52 como ela ficou; `--gpu_target=0` mostra um alvo das etapas de material (0 = cor); `--gpu_show=10fcdf0000` mostra o alvo desenhado nesse endereço. `--gpu_trace_pass=59` (com `--gpu_trace`) lista cada desenho da etapa 59 com os registradores e a posição dos vértices; junto com `--gpu_probe_x` e `--gpu_probe_y`, mostra quais desenhos mudaram aquele ponto. `--gpu_skip_pass=35` deixa de fora os desenhos da etapa 35. `--gpu_trace_buffers=1` acrescenta os buffers, as texturas e os dados que cada shader de vértice entrega, e a tabela de endereços de cada programa de computação. `--gpu_trace_target=1104f30000` (com `--gpu_trace`) lista cada desenho que pinta a imagem desse endereço, qualquer que seja o número da etapa naquele quadro. `--gpu_skip_ps=10edad2700` deixa de fora os desenhos desse programa de pixel (para achar qual desenho causa um defeito). `--gpu_debug_ps=10edad2700` faz esse programa de pixel escrever, sem mistura, no lugar da cor, os valores que recebe (`--gpu_debug_attr=3`: o atributo 3) ou os que calcula (`--gpu_debug_reg=14`: os registradores v14 a v16 no fim do programa), em escala logarítmica, para que qualquer tamanho caiba; com `--gpu_save_all=1`, a imagem bruta (`.bin`) guarda esses valores. A conferência dos programas de computação (`--compute_check=1`) agora avisa quando um programa escreve um número absurdo (acima de 10^15). `--gpu_zero_texture=1073279100` faz todos os programas lerem essa textura como zero (para saber quanto ela pesa na imagem); `--gpu_dump_texture=1073279100` grava os bytes dessa textura, como o jogo os guarda, em `local\captures\tex-<endereço>-<quadro>.bin` cada vez que ela vai para a placa; `--gpu_debug_cs=10edafa400 --gpu_debug_at=13a0 --gpu_debug_reg=15` faz esse programa de computação gravar, nas imagens que ele escreve, os registradores v15 a v17 como a instrução daquele ponto do programa os deixou (mesma escala logarítmica de `--gpu_debug_ps`).
- `--gpu_stand_in=1` troca os shaders de pixel das etapas de material por um cinza que mostra o relevo; `--gpu_compute=0` desliga os shaders de computação. `--gpu_times=1` registra no log quanto a placa trabalhou em cada etapa e o ritmo dos quadros; `--gpu_mirror=0` faz a placa ler direto as páginas do jogo (lento); `--gpu_flush_submits=1` manda um lote pra placa a cada envio de comandos do jogo; `--gpu_async=0` espera a placa terminar cada lote; `--gpu_vertex_formats=0` traduz os shaders de vértice sem fixar o formato dos dados.
- `--translator_check=1` compara cada shader traduzido com o interpretador; `--shader_dump=1` grava os shaders traduzidos em `local\captures\spirv\`.
- `--compute_check=1` compara com o interpretador os shaders de computação que ele já sabe rodar, no primeiro despacho de cada um: o que a placa leu e o que gravou. Diferenças vão para `local\captures\compute-check\`; o fim do log traz os totais e as instruções que ainda seguram os outros programas. `--compute_check_threads=16384` limita as threads interpretadas por programa; `--compute_check_program=929B8015` confere só um. Como funciona: `docs/compute-check.md`.
- `--save_backups=10` quantas cópias de cada save o porte guarda antes de o jogo alterá-lo (0 desliga).
- `--gpu_shader_cache=0` desliga o cache dos programas de computação; `--gpu_spirv_salt=N` (só para testes) faz o driver da placa compilar todos os shaders do zero, como depois de uma mudança no tradutor. `--gpu_translate_ahead=0` traduz os programas de vértice e de pixel na thread do jogo, como antes (normalmente as threads auxiliares traduzem); `--gpu_textures_ahead=0` desembaralha as texturas novas na thread do jogo, como antes.
- `--vk_validation=1` liga a camada de validação do Vulkan; precisa do kit do Vulkan instalado e de `vulkan_sdk_dir` no `ssn.cfg`.
- `--geometry_view=300` desenha a geometria da cena no processador a cada 300 quadros (precisa de `--window=1`); `--geometry_save=3` grava as três primeiras em `local\captures\`.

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

O plano aprovado em 16/11 (vindo da conferência do que nunca tinha sido checado). Feitos: traduzir os programas que faltavam; as operações entre threads (o número da thread nas partículas da cidade); a oclusão (o brilho das luzes conforme o que está à vista); as leituras da placa pela CPU (exposição e partículas conferidas; barreira antes do consumidor conhecido); a ordenação das partículas sem atropelo (programa A16FA93A); as rodadas longas dos saves 01 a 10; os desenhos e disparos indiretos (de 120 a 310 por quadro, antes jogados fora); os lugares de textura (8.192, devolvidos quando sobra pouco); os programas de pixel que guardam valores na memória do grupo; os desenhos indiretos de "quads" (partículas); o cache dos programas de computação (a espera por eles caiu de 37,5 s para 0,6 s em 2 minutos de túnel) e a leitura alinhada, que deixou a compilação deles 26% mais rápida; os programas novos feitos em paralelo; o envio de texturas sem esperar a placa, com desembaralhamento mais rápido e um buffer temporário único (a carga de cena do túnel caiu de 1,9 s para 0,6 s); a cópia de segurança dos saves; a comparação automática dos programas de computação que o interpretador já roda (7 de 7 batem). Detalhes no CHANGELOG.

- ~~Pisca-pisca (relatado pelo dono em 16/11)~~: resolvido em 18/11. A caixa de papelão do cais (e qualquer objeto que recebe a luz ambiente por uma tabela) lia, em alguns quadros, a linha da tabela de outro objeto: o número da linha chega ao programa de pixel como um valor interpolado, que o PS4 entrega exato e a placa do PC entrega com um erro mínimo (123,99999 em vez de 124). O tradutor agora acerta esse valor para o inteiro vizinho antes da conversão. Teste: `.\tools\flicker_test.ps1` (três rodadas de 75 s paradas diante da caixa; tem que dar zero quedas de brilho). Detalhes no CHANGELOG.
- ~~Faixas e retângulos semitransparentes sobre a cena, e o Delsin "meio transparente"~~: resolvido em 18/11. Eram três defeitos somados no desenho das partículas (névoa sobre a água) e das superfícies translúcidas: o atlas de figuras das partículas, que o jogo desenha camada por camada, era lido só pela primeira camada; os atributos que o programa de pixel interpola "em linha reta na tela" eram interpolados do jeito comum, e o teste de profundidade da névoa lia o ponto errado; e a mistura de duas cores (fatores 15 a 18) não existia. Detalhes no CHANGELOG.
- Defeitos de imagem ainda abertos: (a) ~~o relógio da placa que o jogo lê~~: corrigido em 18/11 (CHANGELOG); (b) o reflexo no chão molhado (programa `204F45FE`) faz faixas por conta própria, como no PS4; o build antigo as suaviza; (c) ~~o céu em manchas~~: não é defeito do porte (medido em 18/11: a imagem final tem o ruído fino que disfarça os degraus e o céu fica liso ampliado; as manchas vinham do visualizador usado para olhar as capturas); (d) os níveis menores do atlas de partículas de 64×64 não são usados (a leitura fica sempre no nível maior); (e) sombras mais escuras que no build antigo: uma causa foi corrigida em 18/11 (a luz calculada pelo programa de iluminação era gravada numa imagem de 8 bits; ver CHANGELOG): no cais o tanque grande na sombra passou de 83% para 95% do brilho do build antigo. O piso do cais na sombra continua a 67%, e na enfermaria alguns objetos iluminados por lâmpada (caixas, mesa) saem mais claros e lavados que no build antigo. Sem causa ainda; o PS4 também tem sombras fundas no primeiro plano, e o build antigo desenha em 1280×720 com outro anti-serrilhado. Pistas: uma pilha de 4 máscaras de sombra em `0x1108420000` e uma de profundidade em `0x1100510000`, lidas por 1.298 desenhos do quadro, que ninguém desenha e que estão zeradas na memória do jogo. (Marco 4.)
- Travada na primeira vez que um efeito aparece (pedido do dono em 18/11: "se um jogo roda, ele deve rodar sem travar"): a parte dos programas de computação (fumaça, partículas, poderes) está resolvida. Na primeira partida o porte lê os 1.621 pacotes de shaders do jogo e prepara os 8.049 programas de computação antes de o jogo começar (cerca de 2 min e 20 s nesta máquina, com o andamento no título da janela; nas partidas seguintes, 1 s). Medido a frio no túnel com combate: 240 s seguidos sem nenhum quadro acima de 50 ms; só nos 4 primeiros segundos da primeira cena 2 quadros esperam o programa de iluminação, uma única vez (CHANGELOG de 18/11). A carga de cena também foi resolvida em 18/11: um quadro com muitos desenhos ainda sem pipeline não é mostrado e o jogo espera os núcleos terminarem, então a cena só aparece inteira (antes os objetos surgiam um a um; na primeira vez de todas isso levava uns 6 s com o jogo já rodando). Falta: (a) no meio do jogo, um objeto ou efeito novo ainda aparece com atraso (3 quadros com tudo guardado, uma fração de segundo na primeira vez de todas), sem travar: para zerar, guardar entre as partidas o que cada pipeline de desenho precisa (programas, formatos, mistura) e preparar tudo na partida, como já é feito com os de computação; (b) encurtar o preparo da primeira vez (118 s compilando).
- Relatos do dono de 18/11, pela ordem de trabalho: (a) ~~janelas pretas e carros brancos na cidade~~: conferido em 19/11 no save 10, aparecem certos no build de hoje, também na primeira partida de todas (CHANGELOG); (b) ~~a fumaça errada nos dois lugares que ele mostrou (o clarão branco do tiro carregado e as faixas laranja largas na cutscene do túnel)~~: corrigido em 19/11, era uma instrução dos programas de partículas lida errado pelo tradutor (CHANGELOG); falta ele conferir jogando, e a fumaça da cutscene ainda sai mais clara que a referência em alguns quadros; (c) imagem "diferente" do build antigo: céu e névoa brancos demais na cidade, lâmpadas fortes demais na enfermaria, asfalto preto, pingos de chuva como discos brancos. Medido em 19/11 (enfermaria e cais, 95 s depois de abrir, contra as fotos sem DLSS do build antigo): o tom geral do porte é o mesmo (o painel de raio X, o lençol e o chão saem com quase a mesma cor nos dois e na foto de referência do dono); o que difere é uma região: as caixas de papelão à direita da enfermaria recebem luz demais e mais branca (2,5 a 9 vezes por canal). Toda a luz dessas caixas vem do pequeno cubo de luz ambiente que o jogo monta na memória; o porte lê o cubo como o PS4 manda (a mesma leitura do shadPS4), e a diferença para o build antigo continua sem causa achada. Para decidir quem está certo falta saber de onde veio a foto 4 do dono (vídeo do PS4 ou build antigo) (CHANGELOG). Não haverá captura de PS4 real; a referência é o build antigo. Relatos de 19/11: (d) ~~tela vermelha por 1 a 2 s ao abrir~~: era a tela de teste do próprio porte, trocada por preto em 19/11 (CHANGELOG); (e) um clarão amarelo de um instante no fim da carga, quando os objetos aparecem: a investigar.
- Pipelines gráficos guardados entre execuções (19/11): na segunda vez que uma cena é jogada, os pipelines saem prontos na partida e nenhum desenho espera por eles (na cidade, de 3.294 para 11). As traduções dos programas de pixel e de vértice também são guardadas: na cidade, da segunda vez em diante, a carga não deixa quase nenhum desenho esperando (1, contra mais de 8 mil) e a cena aparece inteira de uma vez.
- Velocidade:
  - **Ritmo:** deixou de ser fixo em 60. A opção `--vblank_hz=240` faz o mesmo que o dono usa no build antigo; o padrão continua 60.
  - **18/11:** saíram as esperas pela placa no meio do quadro e a espera do fim do quadro.
  - **19/11:** entrou uma ferramenta nova, `--cpu_samples=1000`, que mostra função por função onde a thread do porte gasta o tempo, sem precisar de administrador. A olhada na memória inteira voltou a correr enquanto o jogo prepara o quadro seguinte; antes, o último lote de cada quadro esperava por ela, 1,9 ms por quadro.
  - **Medido em 19/11, com 240:**
    - túnel com combate: 69 a 71 quadros por segundo (14,0 a 14,5 ms por quadro, nos trechos de 3.600 a 4.800 desenhos);
    - cidade parada (save 10, uns 4.700 desenhos): 66 a 68 quadros por segundo (14,8 a 15,1 ms).
  - **O limite agora é o porte:** uns 2 microssegundos de processador por desenho. No combate são 11,7 ms dos 14,3 ms do quadro:
    - desenhos: 6,2 ms, dos quais 3,0 escolhendo os programas de pixel;
    - olhar a memória: 2,4 ms;
    - programas de computação: 1,9 ms;
    - driver da placa: uns 3 ms.
  - **O jogo também espera:** a cada quadro ele espera a placa terminar tudo (1,3 ms no combate).
  - **Próximos ganhos:**
    - mandar menos lotes por quadro: hoje são 87, muitos com um desenho só, porque cada marca que o jogo põe nos comandos corta um lote (mandar e olhar a memória custam uns 3,4 ms por quadro);
    - cortar o custo por desenho: a conferência das texturas a cada desenho e a busca das imagens já desenhadas (a leitura dos recursos já ficou mais barata em 19/11);
    - cortar as perguntas pequenas ao Windows a cada lote (1,2 ms por quadro).

0. Cor: comparado com o build antigo, o porte sai um pouco mais contrastado e saturado, com degraus em degradês suaves (céu, tanques do cais). Céu e nuvens são os mesmos. A imagem de luz (16 bits) chega lisa ao ajuste final de tons (no cais, a etapa 113), e a diferença nasce ali. Já conferidos e certos: a tabela de cor 3D, o ruído que disfarça faixas, a escrita da cor, os mapas cúbicos. Ainda em aberto: exposição (9,85 no cais) e os parâmetros de contraste e saturação. Atenção à referência: o build antigo troca o anti-serrilhado temporal do jogo pelo DLAA, aplicado depois do ajuste de tons e misturando quadros, o que suaviza degradês; as faixas do porte podem ser o visual do próprio PS4. Só uma imagem do PS4 decide. Sobram 4 texturas lidas como zero, no arranjo "2D em blocos" (pilhas que nenhuma etapa desenha; vêm dos arquivos do jogo). (Marco 4.)
1. Desenho indireto com a quantidade de desenhos vinda da memória (DRAW_INDEX_INDIRECT_COUNT_MULTI): ainda não visto nas cenas; contado no log se aparecer. Conferir partículas e explosões numa luta (save da cidade). (Marco 4.)
2. Instruções que o tradutor ainda recusa, no jogo inteiro (censo `--scan_packs=1 --scan_translate=1`, refeito em 19/11): sobram 5 programas, e nenhum aparece nas cenas testadas. Quatro são de computação e foram escritos na codificação da geração seguinte de placas (um operando de número 249, que leva uma palavra a mais; o porte emula o PS4 comum, que não roda esses programas). O quinto é um programa de pixel que monta uma lista com `ds_append` e grava os dados num buffer, coisa que o tradutor ainda não faz em programas de pixel; liberar só o contador seria pior (a lista cresceria sem os dados). Entraram em 19/11: `ds_write2_b64` e `ds_read2_b64` (e as formas `st64`) e a divisão exata (`v_div_scale_f32`, `v_div_fmas_f32`, `v_div_fixup_f32`). Depois de cada instrução nova: rodar o censo de novo e a conferência do tradutor.
2b. Comparação automática dos programas de pixel e de computação.
   - Computação: a primeira etapa está pronta (os 9 passos de `docs/compute-check.md`). Com `--compute_check=1`, os 7 programas que o interpretador já roda batem com a placa, e um defeito posto de propósito no tradutor foi pego no lugar certo. O interpretador já roda as instruções de onda, os atômicos, os contadores da memória global (`ds_append`), `v_cmp_class_f32`, `v_mad_u64_u32` e as de pista: no save 06, 181 programas comparados, 134 batem, e os outros diferem só em valores que dependem de arredondamento (partículas com números aleatórios em float). A comparação achou que o driver fundia a multiplicação-e-soma que o PS4 faz em duas contas, o que mudava os números aleatórios das partículas (corrigido). A conferência também acha gravações fora do lugar (buffers inteiros, quando todos os grupos rodam), e o interpretador já cobre a gravação pelo formato do buffer e a memória do grupo: no save 06, nenhum programa que passa pelo filtro fica de fora por instrução que falta. Ainda fora: os que leem texturas (7) e o de passo travado (1); em outras cenas, barreiras e atômicos da memória do grupo.
   - Pixel: ainda não começou.
   - Vértice: 7 programas do save 06 ficam de fora porque o interpretador não conhece uma instrução deles.
   - (Marco 4.)
3. Shaders antes de jogar (decisão do `docs/PROJETO.md`): feito para os programas de computação já vistos (cache) e, para os novos sem texturas, feitos em paralelo assim que o jogo entrega o lote (no pior caso, a espera caiu pela metade). Os programas de vértice e de pixel agora são traduzidos pelas threads auxiliares, e as texturas novas são desembaralhadas por elas: o pior quadro da carga do cais caiu de 849 para 144 ms. Falta: encurtar a compilação de cada programa de computação (ainda de 150 ms a 1 s na primeira vez), traduzir todos os arquivos de shader do jogo de uma vez, como o Castlesea, e guardar os pipelines de desenho entre execuções (não travam o jogo, mas deixam desenhos de fora alguns quadros na primeira vez).
4. Saves: a cópia de segurança já existe (`local\user\savedata-backup`, as 10 mais novas de cada save); os textos já ficam no param.sfo, e a janela de saves do sistema responde OK/SIM na hora (falta desenhá-la e testar o menu de carregar). O som foi conferido pelos registros (toca sempre; o Ajm não é pedido); falta ouvir. (Marco 5.)
5. ~~Demora de 34 s antes do primeiro quadro, e às vezes o jogo não abria~~: resolvido em 16/11. Era a troca de dono da janela entre a tela de espera e a placa (detalhes no CHANGELOG). (Marco 5.)
6. Controle (parado até o dono liberar): touchpad com dois dedos, deslizar e segurar; sensor de movimento; alto-falante do controle; vibração. (Marco 5.)

Depois (marco 6): ordenação das partículas, passar de 60 quadros por segundo, idioma e DLC.

Histórico: [CHANGELOG.md](CHANGELOG.md). Instruções pra agentes: [AGENTS.md](AGENTS.md).
