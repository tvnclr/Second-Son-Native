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

## 8. Raio-x de um quadro (14/11/2026)

Tirado com `ssn.exe --frame_census=1200` (quadro 1.200, uns 20 s depois da partida, jogo novo sem tocar no controle). O relatório completo fica em `local\captures\`; aqui vão só os números que orientam o marco 3.

| O que | Quanto |
|---|---|
| Palavras de comando no quadro | 208.308 |
| Desenhos | 1.996, em 125 etapas |
| Tarefas de computação | 38 |
| Tipos de pacote usados | 19 |
| Programas de shader diferentes vistos até ali | 314 (100 de vértice, 190 de pixel, 24 de computação) |
| Tamanho dos shaders | de 24 bytes a 10,5 KB; metade tem até 152 bytes |
| Registradores diferentes escritos | 184 de contexto, 73 de shader, 2 de usuário |

**Pra onde vão os desenhos**

| Tamanho do alvo | Etapas | Desenhos | Leitura |
|---|---|---|---|
| 2048x2048 | 16 | 1.508 | mapas de sombra (três quartos dos desenhos do quadro) |
| 1920x1080 | 48 | 356 | cena: G-buffer com 5 a 6 alvos, luz, composição |
| 1024x1024 | 2 | 16 | sombra local |
| 960x540 até 30x16 | 59 | 116 | efeitos em resolução reduzida (cadeias de redução) |

**Formatos de imagem:** RGBA de 16 bits em ponto flutuante (o mais usado), RGBA de 8 bits, RGBA de 16 bits inteiro, um canal de 8 bits, um canal de 16 e de 32 bits em ponto flutuante, dois canais de 16 bits em ponto flutuante; profundidade de 32 bits em ponto flutuante.

**O que isso muda no plano**

1. O jogo só usa shaders de vértice, de pixel e de computação neste quadro: nada de geometria nem de tesselação. O tradutor de shaders começa por esses três.
2. São 19 tipos de pacote e cerca de 260 registradores: o leitor de comandos tem um alvo fechado e pequeno.
3. A cena já roda em 1920x1080 por dentro; os alvos de sombra de 2048x2048 batem com o que a análise do executável tinha achado.
4. Três quartos dos desenhos são de sombra: é a primeira etapa a tratar com cuidado quando chegar a hora do desempenho.

Limite desta medida: é um quadro só, de uma cena só. Outras cenas podem usar shaders e pacotes que este quadro não usa.

## 9. Raio-x dos shaders (14/11/2026)

Tirado com `python tools\gcndis.py --census local\captures\shaders` sobre os 314 programas capturados até o quadro 1.200.

| O que | Quanto |
|---|---|
| Programas | 100 de vértice, 190 de pixel, 24 de computação |
| Instruções no total | 84.098 |
| Tipos de instrução | cerca de 170 (248 contando as duas formas de codificar a mesma conta) |
| As dez mais usadas | multiplicar-e-somar, multiplicar, interpolar, somar, subtrair, mover: contas simples de ponto flutuante |
| Desvios e laços | 772 desvios condicionais por máscara, 80 saltos |
| Leituras de textura | 1.119 amostragens comuns e cerca de 300 de outros tipos |

Os shaders de vértice usam uns 90 tipos de instrução. 79 dos 100 chamam uma sub-rotina de busca de vértices gerada pelo jogo; os outros 21 montam triângulos de tela cheia a partir do número do vértice.

**Decisão que sai daqui:** antes do tradutor pro Vulkan, um interpretador que executa esses shaders no processador. Ele é bem mais simples que o tradutor, lê a memória do jogo direto, dá a primeira imagem da geometria real e depois serve de gabarito: o resultado do tradutor é comparado com o dele, instrução por instrução.

## 10. Como a placa de vídeo roda os shaders do jogo (14/11/2026)

**A memória.** No PS4 o processador e a GPU dividem a mesma memória: um shader lê vértices e constantes por endereços que ele mesmo calcula, a partir de ponteiros que o jogo deixa nos registradores. O porte mantém isso. A parte da memória que o jogo marca como visível pra GPU (dois mapeamentos colados, 3.647 MiB) é entregue à placa de vídeo como um único buffer, sem cópia (`VK_EXT_external_memory_host`): a placa lê as mesmas páginas em que o jogo escreve. Um endereço vira posição no buffer com uma subtração. Um endereço continua virando posição no buffer com uma subtração.

**Atualização de 15/11/2026.** Ler as páginas do PC pelo barramento pesou demais: as etapas que só desenham geometria ficavam de 5 a 12 vezes mais lentas. Os shaders agora leem uma cópia dessa memória guardada dentro da placa, do mesmo tamanho e com os mesmos endereços. O Windows anota as páginas que o jogo escreve ("write watch", sem exceção nas threads do jogo) e o porte copia só essas páginas antes de cada lote; a memória inteira é conferida uma vez por quadro, e entre uma e outra só as regiões quentes e as apontadas pelos desenhos do lote. O que um shader de computação grava vai pra cópia e pras páginas do jogo.

**O tradutor** (`src\gpu\gcn_spirv.cpp`) traduz instrução por instrução, com o mesmo significado do interpretador (`src\gpu\gcn_interp.cpp`):

1. Descobre o código a partir do ponto de entrada, seguindo os dois lados de cada desvio. A chamada da sub-rotina de busca de vértices é seguida como um salto, e a sub-rotina entra na tradução.
2. Corta em blocos nos destinos dos desvios e junta os blocos que só têm um caminho de chegada.
3. Gera uma função em que cada registrador é uma variável local; dentro de um bloco o valor atual é lembrado, pra carregar e guardar uma vez só. Um bloco só vira código corrido. Quando os desvios só vão pra frente, os blocos saem em sequência, cada um dentro de um `if`. Só programa com laço usa a forma geral: os blocos num `switch` dentro de um laço, com uma variável dizendo qual roda em seguida.
4. A leitura de um elemento de buffer com formato (os atributos do vértice) é uma função auxiliar que decide o formato na hora, lendo o descritor do buffer como o programa original faz.

**A conferência.** Com `translator_check=1`, os primeiros vértices de cada programa passam pela placa (captura de vértices) e pelo interpretador, e as posições são comparadas. Os módulos gerados passam no `spirv-val` e a execução roda com a camada de validação do Vulkan.

| Medida (cena de abertura) | Valor |
|---|---|
| Programas de vértice traduzidos | 120 (34 de um bloco, 74 com desvios só pra frente, 12 com laço) |
| Conferência contra o interpretador | 120 batem, em 25.740 vértices; maior diferença 0,0002% |
| Tradução | 0,1 s no total |
| Tempo do driver, primeira execução | 39 s de processador, espalhados em 8 threads auxiliares: 5,2 s de relógio, com o jogo rodando a 59,8 quadros por segundo |
| Tempo do driver, execuções seguintes | 0,06 s no total (cache do driver) |
| Desenhos por quadro na placa | 241, a 59,9 quadros por segundo |

**O que a medição ensinou.** O driver leva uns 0,45 ms por instrução do programa original, e o dobro na forma "laço + `switch`". Diminuir o código gerado em 37% não mudou esse tempo. Por isso a solução foi dupla: forma mais simples pros desvios e preparo em segundo plano, com os desenhos entrando conforme os pipelines ficam prontos.

## 11. Shaders de pixel e texturas (14/11/2026)

**O que muda de um shader de vértice pra um de pixel.**

- *Entradas.* O shader de pixel interpola os parâmetros que o de vértice escreveu. Na GPU isso são duas instruções por componente (uma por peso); a tradução entrega o valor pronto na segunda, lendo uma entrada interpolada pela placa. Qual parâmetro alimenta qual atributo vem de registradores da GPU, que entram na chave da tradução.
- *Saídas.* Uma cor por alvo de desenho. Quando o shader manda a cor empacotada em 16 bits, o formato do pacote também vem de um registrador.
- *Descarte.* Um pixel descartado não para: ele segue calculando, porque os vizinhos precisam dos valores dele pra escolher o nível de detalhe da textura, e só não escreve no fim.
- *Desvios.* Na GPU o desvio vale pra onda inteira. Pra um pixel, a "onda" que importa é o quadradinho 2x2 a que ele pertence. O tradutor responde "algum dos quatro tem este bit?" com as derivadas de tela. Assim os quatro seguem o mesmo caminho.

**Texturas.** Um shader nomeia a textura por um descritor de oito palavras que ele carrega em registradores. O tradutor descobre de onde cada descritor vem; o desenhista lê os descritores antes do desenho; o módulo de texturas lê os pixels da memória do jogo, desfaz a arrumação do PS4 e manda pra placa na primeira vez que vê cada descritor. As texturas ficam numa lista que todos os shaders enxergam, e cada desenho informa as posições.

| Medida (cena de abertura) | Valor |
|---|---|
| Shaders de pixel traduzidos | 124, nenhum recusado |
| Texturas vistas | 481; 471 na placa (131 MiB) |
| Formatos | BC4 (uma componente) 223, BC5 (duas) 108, BC1 107, BC3 27, outros 16 |
| Arrumação na memória | blocos de 8x8 em 467; linhas simples em 2; blocos grandes em 4; o resto são cubos e camadas |
| Tempo pra ler e mandar as texturas | 0,4 s no total |
| Alvos de desenho da etapa principal | cinco: três de 8 bits por componente, um de 16 bits, um de 10+11+11 bits em ponto flutuante |

## 12. Mapa do quadro (14/11/2026)

O que o jogo manda a GPU fazer num quadro da cena de abertura (quadro 1200: 125 etapas, 1.996 desenhos, 38 disparos de computação), na ordem. "Etapa" é uma sequência de desenhos nos mesmos alvos. Tirado do censo (`--frame_census=N`), que agora segue cada textura lida até a etapa que a desenhou.

| Etapas | O que é | Lê de etapas anteriores |
|---|---|---|
| (antes da 1) | 26 disparos de computação que gravam em memória (dados que os desenhos leem depois) | nada |
| 1 a 5 | limpeza, pré-passe de profundidade (1920x1080) e um mapa de sombra de 1024x1024 | nada |
| 6 e 7 | cores do material: 236 desenhos em 5 alvos (o 6º, na etapa 7, é a luz própria) | nada |
| 8 a 15 | decalques: desenham nos alvos de material lendo os mesmos alvos | cores do material |
| (antes da 16) | 10 disparos de computação: uma imagem de 512x512 e seus níveis menores | a própria imagem |
| 16 | tela cheia nos alvos de material | profundidade, estêncil, material, sombra de 1024, a imagem de 512 |
| 17 a 21 | oclusão de ambiente em meia resolução, aplicada no alvo 2 | profundidade, normais |
| 23 a 30 | sombra do sol: 3 fatias de 2048x2048 numa textura em camadas, e a máscara de sombra na tela | profundidade, normais |
| 31 a 46 | 3 luzes com sombra: mapa de 2048x2048 de cada uma e a soma na máscara das luzes | profundidade, normais |
| (antes da 47) | 1 disparo de computação de 120x68 grupos (um por bloco de 16x16 pixels da tela): as listas de luzes | não seguido ainda |
| 47 a 53 | imagens reduzidas do quadro anterior | quadro anterior, profundidade |
| 54 | a luz: 41 desenhos no alvo de cor em ponto flutuante | material, profundidade, estêncil, máscaras de sombra, quadro anterior |
| 55 a 67 | uma cena pequena (480x270) com profundidade própria e borrões | profundidade |
| 68 e 69 | a água (mesma malha do pré-passe) | cor iluminada, profundidade, imagem de 512, cena pequena |
| 70 a 95 | neblina, profundidade de campo e movimento, em resolução cheia e reduzida | cor iluminada, profundidade |
| 96 a 115 | brilho: reduções sucessivas de 480x270 até 30x16 e a soma de volta | cor iluminada |
| 116 e disparo | medição da exposição (computação) | cor iluminada |
| 117 | cor final em 8 bits | (shader ainda não seguido) |
| 118 a 122 | suavização de serrilhado com a imagem do quadro anterior | cor final, velocidades |
| 123 e 124 | interface | nada |
| 125 | cópia pra tela | (shader ainda não seguido) |

O que isso pede do desenhista, além do que já existe:

- alvos de qualquer tamanho, inclusive de profundidade e em camadas, reconhecidos por endereço e tamanho (o jogo reaproveita o mesmo endereço pra alvos de tamanhos diferentes);
- alvo usado como textura na etapa seguinte, inclusive profundidade e estêncil, e o caso de ler o alvo em que se está desenhando (decalques);
- estado de cada desenho: teste e escrita de profundidade, estêncil, mistura de cores, faces descartadas, deslocamento de profundidade (sombras), limpeza de profundidade pedida por registrador;
- leituras de textura que faltam no tradutor: comparação (sombras), quatro vizinhos, texturas em camadas, texturas de inteiros (estêncil), gravação em textura;
- shaders de computação, que gravam em texturas e na memória do jogo.

## 13. O quadro inteiro na placa (14/11/2026)

Como o desenhista trata o que o mapa do quadro (seção 12) pede.

- **Um alvo é um endereço, um tamanho e um formato.** O jogo desenha em memória que ele mesmo reservou e reaproveita o mesmo endereço pra imagens diferentes ao longo do quadro (por exemplo, 1920x1080 em 16 bits e depois 960x540). Cada combinação vira uma imagem nossa na placa. O tamanho vem do recorte de tela que o jogo ajusta a cada etapa.
- **Uma textura que aponta pra um alvo é o alvo.** Antes de procurar os pixels na memória do jogo, o desenhista pergunta se há um alvo naquele endereço com aquele tamanho; havendo, o shader lê a imagem do alvo (a mais recente). Profundidade e estêncil são duas "vistas" da mesma imagem.
- **Ordem das componentes.** O jogo guarda as cores de quatro componentes numa ordem diferente da que o shader escreve; o descritor de textura desfaz isso ao ler. Nossas imagens ficam na ordem do shader, e a vista de leitura compõe as duas trocas.
- **Ler o que se está desenhando.** Na GPU do PS4 um decalque lê o alvo em que desenha. No Vulkan isso não pode; o desenhista tira uma cópia do alvo quando a etapa começa a usá-lo assim, e o shader lê a cópia. Decalques que se sobrepõem na mesma etapa veem a cópia, não um ao outro.
- **Limpezas.** O jogo limpa a profundidade com um desenho marcado num registrador; isso vira uma limpeza direta. Os desenhos de tela cheia que só "descompactam" a profundidade pra leitura não fazem nada aqui.
- **Estado dinâmico.** Quase todo o estado de um desenho é ajustado na hora, sem precisar de outro pipeline; só a mistura de cores, os formatos dos alvos e o tipo de primitiva entram na chave do pipeline. São uns 500 pipelines na cena de abertura.

| Medida (cena de abertura) | Valor |
|---|---|
| Desenhos por quadro | 1.963, mais 10 limpezas; 14 desenhos sem efeito pulados; 2 deixados de fora (primitiva não coberta) |
| Shaders traduzidos | 394 de vértice, 413 de pixel, nenhum recusado |
| Pipelines | cerca de 500 |
| Imagens de alvo | 1.191 (1.140 são níveis pequenos de textura que o jogo desenha uma vez, no carregamento) |
| Texturas na placa | 589 de 599 (177 MiB) |
| Velocidade | cerca de 20 quadros por segundo (sem otimização) |

## 14. Shaders de computação (14/11/2026)

Um shader de computação não desenha: roda um número de vezes dado pelo disparo (grupos) vezes o tamanho do grupo (threads), e o que ele produz fica em memória ou em texturas.

- **Um por thread.** Como nos outros estágios, a tradução modela uma pista da GPU. Aqui uma pista é uma thread de um grupo. A GPU entrega à thread o lugar dela no grupo e, se o shader pediu, o número do grupo; a tradução lê os mesmos valores do Vulkan.
- **Memória.** As gravações vão pra memória do jogo pelo mesmo vetor de palavras que os shaders já liam. O jogo vê o resultado quando a placa termina, e os desenhos seguintes também (listas, constantes, vértices).
- **Texturas gravadas.** A textura que um shader grava vira uma imagem nossa com todos os níveis de detalhe; cada disparo recebe a vista do nível em que vai gravar. O jogo monta assim, a cada quadro, uma imagem de 512x512 com dez níveis (um disparo por nível).
- **Memória do grupo e barreira.** As threads de um grupo dividem um bloco de memória e esperam umas pelas outras numa barreira. O Vulkan tem as duas coisas com o mesmo sentido.
- **Efeitos condicionais.** Na GPU, uma instrução só vale pras pistas ligadas. Pra registradores isso é uma escolha entre o valor novo e o antigo; pra gravações é um desvio de verdade em volta da gravação.

| Shader (endereço na cena de abertura) | Instruções | Por quadro | O que faz, pelo que lê e grava |
|---|---|---|---|
| 0x10edad6300, 0x10edadee00, 0x10edaa5000, 0x10edaaa000, 0x10edad4e00 | 55 a 223 | 26 disparos, antes do primeiro desenho | só memória: preparam dados que os desenhos leem |
| 0x10edacfd00 e 0x10edaa2f00 | 328 e 135 | 1 + 9 | a imagem de 512x512 e os níveis menores dela |
| 0x10edafa400 | 1.423 | 1 (120x68 grupos de 16x16) | lê 19 texturas (material, profundidade, sombras) e grava 2: a iluminação |
| 0x10edad7200 | 209 | 1 | lê a cor iluminada e grava em memória: a exposição (usa precisão dupla) |

Não há conferência numérica pra eles: o interpretador roda uma pista sozinha, e esses shaders dependem do grupo (memória dividida, barreira). Ficam conferidos pelo `spirv-val`, pela camada de validação e pelo resultado na imagem.

