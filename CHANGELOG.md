# CHANGELOG

Um passo por entrada, com data.

## Não lançado (branch `dev`)

### 14/11/2026 — Marco 3: o logo da abertura (texturas em blocos espalhados)
- `src\gpu\textures.cpp`: lê a arrumação de memória 14 ("2D thin"). A imagem é cortada nos mesmos blocos de 8x8 pontos, mas os blocos ficam espalhados pelos oito canais de memória da GPU e pelos bancos dela, pra que blocos vizinhos caiam em lugares diferentes. O lugar de um bloco sai de XORs dos bits da coluna e da linha dele. Só o primeiro nível de detalhe é lido; os menores mudam de arrumação num tamanho que o código ainda não calcula.
- O retângulo branco que cobria a abertura era a textura do logo do jogo, que usa essa arrumação. Agora a abertura mostra o logo "inFAMOUS Second Son" sobre o fundo preto, como no PS4. A interface não estava errada: faltava só a textura.
- Conferido: o logo sai inteiro e nítido (textura de 4 bytes por ponto); zero mensagens da camada de validação em 34 s. O tradutor de shaders não mudou neste passo.
- Não conferido: os outros tamanhos de ponto (1, 2, 8 e 16 bytes). Os valores da tabela deles foram escritos a partir da descrição pública da GPU, sem uma imagem pra comparar. Duas tabelas de 8 bytes por ponto usam essa arrumação.

### 14/11/2026 — Marco 3: a luz chega nas superfícies
- **Causa da cena sem luz.** Os shaders usam o registrador de máscara das comparações (VCC) também como registrador comum: guardam nele a contagem de luzes de um bloco da tela, constantes, o que precisarem. O tradutor e o interpretador guardavam só um bit dele (o da pista modelada), e o shader de iluminação lia "zero ou uma luz". Agora o VCC é guardado inteiro; só as operações de máscara que escrevem nele ficam em uma pista. O registrador de pistas ativas (EXEC) continua com um bit.
- `src\gpu\gcn_spirv.cpp`: a análise que descobre de onde vêm os descritores de textura passou a seguir os caminhos do programa, bloco por bloco, em vez da ordem dos endereços. Onde dois caminhos chegam com origens diferentes pra um registrador, a origem fica desconhecida dali em diante. O shader de iluminação reaproveita num caminho os registradores do ponteiro da tabela, e a análise antiga estragava a leitura do outro caminho.
- Ferramenta: `gpu_skip_pass=N` deixa de fora os desenhos de uma etapa.
- Conferido: 394 shaders de vértice batem com o interpretador (os dois mudaram juntos), 808 módulos passam no `spirv-val`, zero mensagens da camada de validação em 80 s.
- Como está a imagem: a imagem final mostra a cena iluminada (o personagem no cais, as tábuas, o prédio, o desfoque do fundo, o brilho da lâmpada). Falta: as cores saem desbotadas, puxando pro cinza-rosado, e há pontos brancos em superfícies brilhantes; a etapa da interface cobre a cena de preto com um retângulo branco no meio durante a abertura (a textura dela usa uma arrumação de memória ainda não lida), então a captura foi feita sem essa etapa.

### 14/11/2026 — Marco 3: shaders de computação e a primeira imagem final
- `src\gpu\gcn_spirv.cpp`: o tradutor passou a cobrir os shaders de computação (`TranslateComputeProgram`). Cada execução é uma thread de um grupo: recebe o lugar dela no grupo e o número do grupo. Novidades: gravação na memória do jogo e operações atômicas nela, gravação em textura, a memória que as threads de um grupo dividem (leitura, escrita, soma, mínimo e máximo atômicos), a barreira que espera o grupo todo, contas em precisão dupla (um shader usa), teste de tipo de número, mínimo e máximo de três inteiros. Uma instrução que só vale pra lanes ligadas e tem efeito fora dos registradores (gravar) fica dentro de um desvio próprio.
- `src\gpu\renderer.cpp`: os disparos de computação do fluxo de comandos são executados na ordem, entre os desenhos (38 por quadro na cena de abertura). A textura que um shader de computação grava vira uma imagem nossa com todos os níveis, que os desenhos seguintes leem como qualquer alvo. A placa passou a gravar na memória do jogo (a mesma que ela já lia sem cópia).
- Texturas de volume (`src\gpu\textures.cpp` e o tradutor): o jogo usa uma pra ajustar as cores no fim do quadro; sem ela a imagem final saía preta.
- Um ponteiro de descritor que não leva a lugar nenhum deixou de recusar o shader inteiro: aquela textura lê zero. Era isso que impedia o maior shader de computação (1.423 instruções, a iluminação) de rodar.
- Conferido: 10 shaders de computação traduzidos, nenhum recusado; 808 módulos passam no `spirv-val`; zero mensagens da camada de validação em 70 s; 394 shaders de vértice batem com o interpretador; o jogo segue rodando com a placa gravando na memória dele.
- Como está a imagem: a imagem final do jogo aparece pela primeira vez, com o céu, o brilho em volta dele e o ajuste de cores, mas as superfícies saem todas de um cinza arroxeado uniforme: a luz ainda não chega nelas. Os shaders de computação não têm conferência numérica (não há interpretador pra eles); a causa pode estar neles ou na leitura do que eles gravam.

### 14/11/2026 — Marco 3: a placa desenha todas as etapas do quadro
- `src\gpu\renderer.cpp`: o desenhista deixou de escolher só as etapas de material e passou a repetir todos os desenhos do quadro (1.963 por quadro na cena de abertura, mais 10 limpezas).
  - **Alvos.** Cada alvo do jogo vira uma imagem nossa, reconhecida por endereço, tamanho e formato (o jogo usa o mesmo endereço pra alvos diferentes ao longo do quadro). Alvos de profundidade com estêncil, alvos em camadas (as fatias da sombra do sol), alvos de qualquer tamanho.
  - **Alvo como textura.** Quando um shader lê uma textura cujo endereço é o de um alvo, ele recebe a imagem do alvo: cor, profundidade ou estêncil. Se o desenho lê o alvo em que está desenhando (decalques), lê uma cópia tirada no começo da etapa. Se lê a profundidade que está testando, ela fica só de leitura naquele desenho.
  - **Estado de cada desenho**, tirado dos registradores: teste e escrita de profundidade, estêncil, mistura de cores por alvo, faces descartadas, recorte, deslocamento e limites de profundidade, tipo de primitiva. A limpeza de profundidade que o jogo pede por registrador vira uma limpeza de verdade; os desenhos que só preparam a profundidade pra leitura na GPU do PS4 são pulados.
  - **O que vai pra janela** é a última imagem que o quadro desenhou (a que o jogo mostraria). `gpu_show_pass=N` mostra a imagem da etapa N como ela ficou; `gpu_trace=N` lista as etapas do quadro N e o que foi feito de cada desenho; `gpu_save_all=1` grava todas as imagens do quadro.
- `src\gpu\gcn_spirv.cpp`: leituras de textura que faltavam: comparação com referência (sombras), os quatro vizinhos, deslocamento em pixels, tamanho da textura, texturas em camadas, mapas de cubo e texturas de inteiros (estêncil); profundidade escrita pelo shader de pixel. Toda textura passou a ser uma pilha de camadas na placa (um cubo são seis). Programas com laço ganharam um teto de voltas, pra dados errados não travarem a placa. Instruções que só falam com o agendador e o depurador da GPU são aceitas.
- `src\gpu\textures.cpp`: mapas de cubo e texturas em camadas vão pra placa; amostradores de comparação.
- Conferido: 394 shaders de vértice e 413 de pixel traduzidos, nenhum recusado; 392 de vértice comparados com o interpretador, todos batem (maior diferença 3,4e-06); 800 módulos passam no `spirv-val`; zero mensagens da camada de validação em 75 s.
- Como está a imagem: a geometria, a profundidade, as sombras e o céu saem certos nas etapas intermediárias, mas a imagem final ainda é preta. A luz, a exposição e o mapa do céu dependem de dados que os shaders de computação gravam, e eles ainda não rodam. A velocidade caiu pra cerca de 20 quadros por segundo com o quadro inteiro; ainda não foi otimizado.

### 14/11/2026 — Marco 3: mapa do quadro inteiro (quem alimenta quem)
- `src\libs\gnm_census.cpp`: o censo de um quadro (`--frame_census=N`) agora diz, pra cada etapa, quais imagens ela lê e de onde cada uma vem: "cor 2 da etapa 14", "profundidade da etapa 5", "gravada por um shader de computação", "do quadro anterior". Também lista o estado de cada etapa (teste de profundidade, mistura de cores, faces descartadas, limpeza) e os disparos de shader de computação na ordem em que acontecem, com o que leem e gravam.
- `src\gpu\gcn_spirv.cpp`: a análise que descobre de onde vêm as texturas de um shader passou a servir pra qualquer estágio (`AnalyzeProgram`, `ReadResources`) e diz o que o shader faz com cada textura: leitura filtrada, comparação (sombra), leitura direta, leitura dos quatro vizinhos, gravação. As instruções de memória compartilhada dos shaders de computação são reconhecidas (ainda não traduzidas).
- Resultado, no quadro 1200 da cena de abertura (125 etapas, 1.996 desenhos, 38 disparos de computação): o caminho até a imagem final está descrito em `docs\PROJETO.md`, seção 12. Serve de roteiro pro desenhista da placa.

### 14/11/2026 — Marco 3: primeira imagem com as texturas do jogo
- `src\gpu\gcn_spirv.cpp`: o tradutor passou a cobrir os programas de pixel. Atributos interpolados (lidos dos parâmetros que o programa de vértice escreve), leitura de textura (com e sem escolha de nível, e leitura direta de pixel), cores de saída pra vários alvos (inclusive as empacotadas em 16 bits), descarte de pixel, contas de face de cubo, empacotamento em meia precisão e em inteiros normalizados.
- **Pistas e vizinhos.** Na GPU do PS4 um desvio vale pra onda inteira. O que importa disso num programa de pixel são os quatro pixels de um quadradinho 2x2, porque a leitura de textura tira deles a inclinação. O tradutor pergunta "algum dos quatro tem este bit?" pelas derivadas de tela, e assim os quatro seguem o mesmo caminho, como na GPU. Pixel descartado continua calculando pros vizinhos e só não escreve.
- **De onde vêm as texturas.** O tradutor acompanha os registradores e descobre, pra cada leitura de textura, de onde o programa carrega o descritor (dos registradores de dados do usuário ou de uma tabela apontada por eles). Antes de cada desenho o desenhista lê esses descritores na memória do jogo.
- `src\gpu\textures.cpp`: texturas e amostradores do jogo na placa. Lê os pixels da memória do jogo, desfaz a arrumação do PS4 (blocos de 8x8 elementos em ordem entrelaçada), manda pra placa com todos os níveis de detalhe e guarda por descritor. Formatos: BC1 a BC7 e os sem compressão mais comuns. As texturas ficam numa lista de 2.048 posições que os programas indexam; cada desenho diz em qual posição está cada textura dele.
- `src\gpu\renderer.cpp`: os desenhos da etapa principal usam o programa de pixel do próprio jogo e escrevem nos alvos de desenho do jogo (cinco por desenho, reconhecidos pelo endereço, cada um no seu formato). Um pipeline por par de programas. `gpu_target=N` escolhe qual alvo vai pra janela (0 = cor do material); `gpu_stand_in=1` volta ao programa de pixel de reserva.
- Conferido: 120 programas de vértice e 124 de pixel traduzidos, nenhum recusado; os 244 módulos passam no `spirv-val`; zero mensagens da camada de validação em 110 s; os 120 de vértice continuam batendo com o interpretador; 471 de 481 texturas da cena na placa (131 MiB, 0,4 s no total); 241 desenhos por quadro a 60 quadros por segundo. A imagem mostra o cais com as texturas certas: parede vermelha, tábuas, janela, caixas, boias, rede, a roupa do personagem.
- Limites conhecidos: é a cor do material, sem luz, sombra nem céu (isso vem das outras etapas do quadro); cabeça, mãos e gorro do personagem saem pretos neste alvo: os programas deles leem um mapa de cubo, que ainda não vai pra placa (lê zero), e não foi conferido se a cor deles passa por este alvo ou vai direto pra etapa de luz; também faltam texturas em camadas, de volume e as "2D em blocos grandes" (10 das 481); textura que o jogo altera depois do primeiro uso fica com o conteúdo antigo; os programas de pixel não têm conferência numérica como os de vértice (só visual, validação e `spirv-val`).

### 14/11/2026 — Marco 3: shaders preparados em segundo plano
- Medido antes de mexer: o tempo do driver pra preparar um programa traduzido cresce com o número de instruções do programa (uns 0,45 ms por instrução do jogo) e dobra na forma "laço + `switch`".
- `src\gpu\gcn_spirv.cpp`: programa cujos desvios só vão pra frente (108 dos 120) sai como blocos em sequência, cada um dentro de um `if` numa marca "um desvio chegou aqui"; a forma geral ficou só pros 12 que têm laço. Tempo do driver nesses programas: de 0,59 s pra 0,28 s cada.
- Dentro de um bloco, o valor atual de cada registrador é lembrado: carrega uma vez e guarda uma vez no fim. O código gerado ficou 37% menor. O tempo do driver não mudou com isso, o que mostra que o custo é do compilador do driver, não do tamanho do que mandamos.
- `src\gpu\renderer.cpp`: os pipelines são feitos por 8 threads auxiliares. Enquanto um não fica pronto, os desenhos que dependem dele ficam de fora e o jogo não espera. Na primeira execução a cena completa aparece 5,2 s depois do primeiro desenho, com o jogo a 59,8 quadros por segundo nesse intervalo (antes: jogo parado por 50 s). Nas execuções seguintes o cache do driver resolve em 0,06 s.
- As funções dos módulos SPIR-V levam o endereço do programa no nome (`vs_<endereço>`), pra ferramentas e depuradores.
- Conferido: 120 de 120 programas batem com o interpretador em 25.740 vértices (maior diferença 0,0002%); os 120 módulos passam no `spirv-val`; zero mensagens da camada de validação em 100 s.
- Limites conhecidos: com `translator_check=1` o primeiro quadro da cena espera, porque cada programa é preparado de novo com captura de vértices na hora; os 12 programas com laço levam de 0,5 a 0,8 s do driver cada.

### 14/11/2026 — Marco 3: a placa de vídeo desenha a cena
- `src\gpu\gcn_spirv.cpp`: tradutor dos programas de vértice do jogo pro SPIR-V (o formato do Vulkan). Descobre o código seguindo os desvios, embute a sub-rotina de busca de vértices que o programa chama, corta em blocos e gera uma função em que cada registrador é uma variável. Programa de um bloco vira código corrido; com desvios, os blocos ficam num `switch` dentro de um laço.
- `src\gpu\spirv.cpp`: escritor de módulos SPIR-V (seções, tipos e constantes sem repetição, variáveis locais no lugar certo).
- **A placa lê a memória do jogo direto.** A parte da memória que o jogo marcou como visível pra GPU (3.647 MiB) é entregue à placa como um buffer só, sem cópia (`VK_EXT_external_memory_host`). Os programas traduzidos leem vértices, índices e constantes pelos endereços que eles mesmos calculam, como no PS4, onde os dois processadores dividem a memória.
- `src\gpu\renderer.cpp` e a opção `gpu_view=1`: acompanha os comandos do jogo e desenha na placa, a cada quadro, os desenhos da etapa principal da cena, em 1920x1080, com um programa de pixel de reserva (o quanto a superfície encara a câmera, com névoa de distância). `gpu_save=N` grava o quadro N em `local\captures\gpu-N.png`.
- `translator_check=1`: pra cada programa traduzido, os primeiros vértices passam pela placa (captura de vértices) e pelo interpretador, e as posições são comparadas. `shader_dump=1` grava os módulos em `local\captures\spirv\`.
- `vk_validation=1` liga a camada de validação do Vulkan (`vulkan_sdk_dir` diz onde está o kit). `src\host\presenter.cpp`: extensões e funções novas, um semáforo por imagem da janela (erro apontado pela validação), e o desenhista assume a janela quando `gpu_view` está ligado.
- `tools\fetch-deps.ps1` também baixa os cabeçalhos oficiais do SPIR-V (Khronos). Kit do Vulkan da LunarG 1.4.363.1 instalado na máquina só por cópia de arquivos, fora do repositório.
- O interpretador passou a guardar um bit só nas máscaras de pista (EXEC, VCC), a mesma regra do tradutor.
- Conferido: 67 programas comparados com o interpretador em 14.658 vértices, 67 batem (maior diferença 0,0002% do tamanho da posição); os 68 módulos passam no `spirv-val`; a camada de validação não apontou nada numa execução de 30 s; 241 desenhos por quadro a 59,9 quadros por segundo; a imagem mostra a cena de abertura inteira, sem os triângulos cortados da imagem feita no processador.
- Limites conhecidos: só a etapa principal da cena; sem texturas, sem os programas de pixel do jogo, sem os alvos de desenho do jogo; leitura de textura em programa de vértice devolve zero; na primeira execução o driver leva 50 s pra preparar os 120 programas (0,6 s cada um dos que têm desvios; a tradução em si leva 0,1 s no total) e o jogo espera; nas seguintes o driver usa o cache dele e leva 0,06 s (resolvido na entrada acima).

### 14/11/2026 — Marco 3: primeira imagem da cena do jogo
- `src\gpu\gcn_interp.cpp`: interpretador dos programas de shader do jogo (código de máquina da placa do PS4), um vértice por vez, no processador. Cobre as instruções que os shaders de vértice usam, as leituras de buffers com todos os formatos de vértice vistos e a chamada da sub-rotina de busca de vértices. Vai servir de gabarito do tradutor.
- `src\gpu\geometry_view.cpp` e as opções `geometry_view=N` e `geometry_save=N`: a cada N quadros, acompanha os desenhos da etapa principal da cena, roda os shaders de vértice do próprio jogo pra cada vértice e preenche os triângulos com um desenhista simples no processador (sombreamento liso, sem texturas). A imagem vai pra janela e pra `local\captures\geometry-<quadro>.png`.
- `src\host\presenter.cpp`: a janela mostra uma imagem montada no processador, copiada direto pra imagem da janela. `src\base\png.cpp`: gravação de PNG.
- `tools\gen_gcn_opcodes.py` gera `src\gpu\gcn_opcodes.h` (números das instruções) a partir da tabela do desmontador.
- Conferido olhando a imagem: a cena de abertura (o personagem no cais de madeira, o prédio com janela, caixotes, boias, corrimão) aparece inteira e na perspectiva certa. Números do quadro: 244 desenhos, 331.819 vértices calculados, 307.530 triângulos, 1,7 s por imagem.
- Limites conhecidos: é imagem de conferência, não o desenho final (sem texturas, sem luz do jogo, feita no processador a 1,7 s por imagem); triângulos que cruzam o plano da câmera são descartados (66 mil no quadro); folhagem e detritos aparecem como cacos porque a forma deles vem da textura; 3 desenhos ficaram de fora por não serem lista de triângulos.

### 14/11/2026 — Marco 3, passo 4 (início): desmontador e raio-x dos shaders
- `tools\gcndis.py` e `tools\gcn_tables.py`: desmontam os programas de shader capturados (código de máquina da placa do PS4) e contam o que todos usam.
- Resultado: 314 programas, 84.098 instruções de uns 170 tipos; os de vértice usam uns 90. Resumo em `docs\PROJETO.md`, seção 9.
- Decisão: escrever primeiro um interpretador de shaders no processador (primeira imagem da geometria e gabarito do tradutor), depois o tradutor pro Vulkan.
- Não conferido: algumas poucas palavras aparecem como instrução desconhecida (dados no meio do código ou instrução ainda sem nome na tabela).

### 14/11/2026 — Marco 3, passo 2: primeira janela, com Vulkan
- `src\host\window.cpp`: janela própria numa thread só dela, aberta sem roubar o foco do teclado, na tela escolhida pela opção `display` (0 = principal, n = n-ésima a partir da esquerda).
- `src\host\vk.cpp`: as funções do Vulkan são achadas em tempo de execução no `vulkan-1.dll` do driver; não precisa de kit instalado pra rodar.
- `src\host\presenter.cpp`: escolhe a placa de vídeo, cria a cadeia de imagens da janela e apresenta uma tela de teste: uma cor que gira com o contador de quadros do jogo. O título da janela mostra o número do quadro.
- Opções novas: `window=1` abre a janela (padrão: sem janela, pra testes automáticos) e `display=N`.
- Dependência de terceiros, fora do repositório: os cabeçalhos oficiais do Vulkan (Khronos, Apache-2.0/MIT), baixados por `tools\fetch-deps.ps1` pra `third_party\`.
- Conferido rodando: janela de 1280x720 na segunda tela, RTX 4060 com Vulkan 1.4, título avançando com os quadros do jogo, três amostras da cor do centro da janela em 6 s, todas diferentes (a tela muda) e iguais ao canto (cor lisa).
- Não conferido: redimensionar a janela e perda do dispositivo (a janela tem tamanho fixo por enquanto); sem as camadas de validação do Vulkan, que só vêm com o kit completo.

### 14/11/2026 — Marco 3, passo 1: raio-x de um quadro
- `src\libs\gnm_census.cpp` e a opção `frame_census=N`: acompanha os comandos com um modelo dos registradores da placa e, no quadro N, grava um relatório em `local\captures\frame-N.txt` (pacotes por tipo, etapas em ordem com alvos e formatos, registradores escritos) e salva cada programa de shader diferente em `local\captures\shaders\`.
- Resultado no quadro 1.200: 1.996 desenhos em 125 etapas, 38 tarefas de computação, 19 tipos de pacote, 314 shaders diferentes (só de vértice, pixel e computação). Três quartos dos desenhos vão pra mapas de sombra de 2048x2048; a cena é montada em 1920x1080. Resumo em `docs\PROJETO.md`, seção 8.
- Não conferido: outros quadros e outras cenas.

### 14/11/2026 — Marco 2 concluído: laço principal estável a 60 quadros por segundo
- `src\libs\savedata.cpp`: a montagem de saves passa pela camada de arquivos (`/savedata0` leva à pasta do save em `local\user\savedata`). O jogo cria os dois saves automáticos de um jogo novo, grava o ícone e desmonta.
- `Runtime::AddShutdownReport`: cada parte pode registrar um relatório de fim de execução. A placa "de mentira" registra os contadores dela.
- Conferido rodando 60 s: 3.586 trocas de tela (59,8 por segundo), 190.520 envios de comandos, 6.759.940 desenhos e 130.916 tarefas de computação contados, 14.850 interrupções, nenhum pacote desconhecido, nenhuma falha. Memória entregue ao jogo: 4.930 MiB.
- Conferido rodando 5 minutos: 17.973 trocas de tela (59,9 por segundo), 35.476.392 desenhos contados, nenhum pacote desconhecido, nenhuma falha, memória parada em 4.930 MiB do começo ao fim.
- Não conferido: o que o jogo está mostrando (não há imagem; pelo volume de desenhos é uma cena 3D completa); entrada do controle; o filme de abertura (a decodificação de vídeo ainda responde zero).

### 14/11/2026 — Marco 1 concluído: primeiro quadro enviado à placa de vídeo
- `src\libs\gnm.cpp`: as 85 funções do driver de vídeo que o jogo usa. As que escrevem comandos conferem o tamanho reservado pelo jogo e escrevem os pacotes palavra por palavra; envio de comandos, filas de computação e interrupções vão pra placa "de mentira".
- `src\libs\gnm_gpu.cpp`: placa "de mentira". Lê os comandos enviados e executa na hora o que o jogo consegue observar sem imagem: escritas em memória, interrupções de fim de quadro e de computação, ponto de troca de tela. Desenhos são só contados.
- `src\libs\videoout.cpp`: saída de vídeo sem janela. Guarda as telas registradas e os contadores de troca, com as trocas no ritmo de 59,94 Hz.
- `src\libs\gnm_init_state.h`: valores padrão de registradores que o driver escreve, pacote por pacote.
- Shaders embutidos do driver: em vez do binário da Sony, um bloco marcador por shader, pra o tradutor de shaders fornecer um equivalente próprio.
- Conferido rodando: `MILESTONE 1: first GPU submit (sceGnmSubmitAndFlipCommandBuffers)` aos 0,297 s, com 4 pares de buffers. Sem parar ali, o laço principal gira a cerca de 60 voltas por segundo durante os 20 s do teste, sem falha.
- Onde para agora: aos 7 s a thread de estado do jogo tenta montar o save `infamousssAuto1`; a montagem responde erro interno (ainda não ligada à camada de arquivos) e o jogo abre um diálogo de save que não existe.
- Não conferido: conteúdo dos pacotes contra um console real (só os tamanhos batem com o que o jogo reserva); `sceGnmDrawOpaqueAuto` usa a codificação natural, sem comparação; dois tipos de desenho raros recusam a chamada.

### 14/11/2026 — O jogo roda pela primeira vez (sem imagem)
- Leitor dos arquivos de programa (`src\loader`): lê SELF/ELF do PS4 com as tabelas da Sony. Teste próprio contra os três arquivos reais e contra cópias danificadas: 1.257 conferências, nenhuma falha.
- Núcleo (`src\core`): memória do jogo em três áreas fixas, ligador (relocações, importações por NID e biblioteca, proteção das páginas), ponteiro de thread reescrito pra um slot do Windows, threads com pilha toda comprometida, stubs que registram chamadas a funções que ainda não existem, relatório de falha e cão de guarda.
- Sistema (`src\kernel`): threads, mutex, variáveis de condição, semáforos, sinalizadores e filas de eventos; memória direta e flexível; arquivos com a atualização sobre o jogo base; relógios (o contador do processador é medido na máquina); informações de módulo e parâmetros do processo.
- Bibliotecas (`src\libs`): funções de C pra biblioteca de arquivos do jogo, usuário, sistema, controle (parado, conectado), saída de som (descarta o áudio, mantém o ritmo), PlayGo (tudo instalado), saves, diálogos, mapa do disco.
- `tools\coverage.py`: lista as funções do censo que ainda não existem.
- Conferido rodando: carga com os números do censo (95.231 relativas, 448 absolutas, 460 de PLT, 3.616 leituras do ponteiro de thread); o jogo inicia `libSceFios2.prx` e `libc.prx`, entra no ponto de entrada, aloca 4,8 GB, cria 18 threads e chega a montar comandos de desenho. Para esperando resposta da placa de vídeo (`sceGnmDingDong` / `sceGnmSubmitDone`), que ainda são stubs.
- Não conferido: comportamento fino de mutex e filas sob disputa (os testes separados dessas partes não foram escritos); as dez bibliotecas de rede, PSN, troféus, AJM e decodificação de vídeo ainda não existem.

### 14/11/2026 — Censo dos arquivos do jogo
- `tools\selfdump.py`: lê os arquivos de programa do PS4 (SELF/ELF) e lista o que o carregador precisa: segmentos, tabelas dinâmicas, módulos e bibliotecas, símbolos, relocações, modelo de TLS e os padrões de bytes do ponteiro de thread. Os relatórios saem em `local\analysis\` e não vão pro repositório.
- Resultado no jogo 1.07: o executável e as duas bibliotecas que ele traz (`libc.prx`, `libSceFios2.prx`) pedem **417 símbolos do sistema em 27 bibliotecas**; outros 153 são resolvidos entre os três arquivos. O executável não exporta nada, tem 95.231 relocações relativas e 3.616 leituras do ponteiro de thread, todas na mesma forma.
- Fato que muda o carregador: o ponto de entrada do executável chama a própria rotina de inicialização; o carregador não pode chamá-la de novo.

### 14/11/2026 — Projeto criado
- Decisão do dono: reescrever o porte do zero, só com código escrito neste projeto. O build anterior (fork do shadPS4 do axylpup) foi separado e fica como versão jogável e modelo de comparação.
- Estrutura do repositório, licença GPL-3.0, compilação com clang-cl + CMake + Ninja (`build.ps1`), conferência de arquivo isolado (`tools\check.ps1`). Conferido: uma chamada na convenção do PS4 (`PS4_ABI`) compila e roda.
- Projeto técnico em `docs\PROJETO.md` (decisões, origem de cada uma, seis marcos) e contrato do marco 1 em `docs\m1-contract.md`.
- Contratos de código do marco 1: tipos e log (`src\base`), registro de funções do PS4 (`src\hle\hle.h`), arquivo de programa lido (`src\loader\module_image.h`), memória do jogo, threads, ponteiro de thread, módulos e execução (`src\core\*.h`), números de erro do PS4 (`src\kernel\errors.h`).
