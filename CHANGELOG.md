# CHANGELOG

Um passo por entrada, com data.

## Não lançado (branch `dev`)

### 21/11/2026 — Aviso na tela do modo de sensor no controle de Xbox
- Ao ligar ou desligar o modo de sensor de movimento num controle de Xbox (L3 + R3 juntos), aparece um aviso por cima do jogo, também em tela cheia, dizendo se ficou ligado e quais botões fazem o quê (A de lado, X sacudir, analógico direito mira). Some sozinho em poucos segundos e não tira o foco do jogo.

### 21/11/2026 — Trocar as teclas dentro do jogo (F1)
- F1 abre a janela "Controles" por cima do jogo, também em tela cheia. O jogo continua rodando por trás, como nas janelas de save. Enquanto ela está aberta o mouse fica solto; quando ela fecha, ele volta a ficar preso (se estava preso antes). F1 ou Esc fecham a janela.
- Uma linha por botão do PS4 que o teclado e o mouse comandam: X (pular), bolinha (esquivar/soltar), quadrado (corpo a corpo), triângulo (interagir), L1, R1, L2 (mirar), R2 (atirar), L3, R3, Options, o touchpad (meio, metade esquerda, metade direita) e as quatro direções do direcional, do analógico esquerdo (andar) e do direito (olhar). Cada linha mostra a tecla como está escrita no teclado ("Espaço", "Shift esq.", "Botão esq. do mouse") e as teclas extras do mesmo botão ("também Num 2").
- Para trocar: escolha a linha e aperte Enter, ou clique nela, e depois aperte a nova tecla ou o botão do mouse. Esc cancela. Com o controle: para cima e para baixo, X escolhe, bolinha cancela ou fecha.
- Uma tecla que já era de outro botão troca de lugar com a dele, e a janela avisa ("Shift esq. era de Bolinha, que ficou com Espaço"). "Restaurar padrão" volta ao arranjo do build antigo.
- A janela recusa, com um aviso curto, as teclas que o porte usa: `-` e `=` (velocidade do mouse), Z, X e T (sensor e dedo no touchpad), F9 (busca de figuras), F1 (a própria janela), Alt e Windows. O direcional e os analógicos só aceitam teclas, não botões do mouse.
- Cada troca vale na hora: os ícones dos botões no jogo mudam junto. As teclas ficam guardadas em `<user_dir>\controls.ini` (por padrão `local\user\controls.ini`) e são lidas quando o porte abre. O jogador não precisa mexer nesse arquivo: é só a memória do porte. Se ele faltar ou estiver estragado, valem as teclas padrão.
- O botão do meio e os dois botões laterais do mouse agora também chegam ao porte (com o mouse preso), para poderem ser escolhidos.
- Conferida só a compilação (clang, com os cabeçalhos do Windows do MinGW). Ainda não conferido com o jogo rodando.

### 21/11/2026 — Efeitos prontos antes de jogar
- Agora tudo o que a placa de vídeo precisa é preparado antes do primeiro quadro do jogo, usando todos os núcleos do processador: os programas de computação, os programas de vértice e de pixel e os pipelines que eles formam. Uma janelinha por cima do jogo mostra o andamento (o título da janela some em tela cheia), e o log também. Quem baixar o porte não deve mais ver chão e objetos faltando na primeira visita a um lugar, nem travadas para montar um efeito.
- Cada pipeline é guardado como uma "receita": quais programas (pelo hash do código), o estado de que a tradução depende e o estado fixo do pipeline, sem a tradução. Assim uma mudança no tradutor não joga mais a lista fora: a partida seguinte traduz tudo de novo antes de começar, e só essa partida demora.
- Duas listas: a do jogador, em `<user_dir>\gpu\pipelines.bin`, que ganha na hora cada pipeline novo (com uma linha no log, para sabermos o que faltava), e a distribuída com o porte, `assets\pipelines.bin`, gerada pelas nossas rodadas de teste com `--pipeline_list_out` (o passo a passo está no README). A lista distribuída ainda não foi gerada.
- As traduções da última preparação ficam num arquivo só por versão do tradutor, e o cache de pipelines do driver é guardado em `<user_dir>\gpu\driver_cache.bin` (refeito quando é de outra placa ou driver): da segunda partida em diante o preparo leva poucos segundos.
- Se ainda aparecer um pipeline que nenhuma lista tinha, ele continua sendo feito sem parar o jogo (os desenhos dele ficam de fora por alguns quadros, como antes) e entra na lista do jogador.
- `--gpu_prepare_at_start=0` volta ao jeito antigo, para testes rápidos.
- Ainda não rodado com o jogo: falta medir o tempo da primeira partida e conferir a validação do Vulkan. As rotinas de leitura de vértices que o jogo monta enquanto roda não vão para o repositório; num computador novo, as receitas que dependem delas só ficam prontas a partir da segunda partida.

### 21/11/2026 — Ícones próprios das teclas, nítidos (4x), seguindo a tecla de cada botão
- As figuras emprestadas de `local\button-icons` não são mais usadas, nem a lista `replacements.txt` e a opção `--button_icons_dir`. No lugar delas entram os ícones desenhados do zero no projeto, em `assets\button-icons` (ou em `assets\button-icons` ao lado do programa). Cada ícone é lido uma vez, quando aparece pela primeira vez.
- O ícone de cada botão do PS4 é o da tecla ou do botão do mouse ligado a ele hoje: Espaço no X, Shift esquerdo no círculo, C no quadrado, F no triângulo, Q e E em L1 e R1, botão direito e esquerdo do mouse em L2 e R2, U e O em L3 e R3, Enter no Options, as setas no direcional, WASD no analógico esquerdo e o mouse no direito. As teclas agora ficam numa tabela que o resto do porte lê; ela ainda é fixa, mas a janela para trocar as teclas dentro do jogo vai usar essa tabela, e os ícones mudam junto.
- A textura dos botões vai para a placa de vídeo com 4 vezes o tamanho (2048x2048 em vez de 512x512): os desenhos do próprio jogo são aumentados com suavização e os ícones vêm das versões @4x, então tudo fica nítido em 1080p ou mais. Um ícone mais largo que o espaço (Espaço e Shift, 58x50, no lugar do X e do círculo, 50x50) é reduzido sem deformar e fica centralizado.
- O jogo continua vendo a textura com 512x512: quando um programa da placa pergunta o tamanho, lê um pixel pela posição ou desloca a leitura em pixels, o porte faz a conta no tamanho do jogo. Como isso muda o tradutor, as traduções guardadas são refeitas uma vez.
- A chave da textura dos botões agora é fixa no código. `--button_icons_find=1` continua mostrando as candidatas. Ainda não conferido com o jogo rodando.

### 21/11/2026 — Ícones de teclado e mouse no lugar dos botões do PS4
- Como no build antigo do dono: enquanto o teclado e o mouse são o último controle usado, os botões do PS4 que o jogo desenha (avisos, menus, tutoriais) aparecem como figuras de teclas e do mouse. Um botão do controle, ou um analógico ou gatilho empurrado além da metade, traz de volta os desenhos do jogo, e a troca vale para os dois lados a qualquer momento.
- Conta como teclado qualquer tecla que o porte usa, ou um clique com o mouse preso na janela. Só mover o mouse não troca nada, para um mouse parado não brigar com o controle. Os botões simulados dos testes (`pad_*`) não contam. O porte começa mostrando os desenhos do jogo.
- Todos os botões do PS4 ficam numa textura só do jogo (a de símbolos da interface, 512x512, igual em todos os idiomas). Só os retângulos da lista são trocados; o resto continua o do jogo. A cada troca de controle, essa textura vai de novo para a placa de vídeo, com as figuras ou com os bytes do próprio jogo. O log ganha uma linha quando a lista é lida e uma a cada troca.
- As figuras são PNG numa pasta, por padrão `local\button-icons` (`--button_icons_dir=` muda; `--button_icons=0` desliga), com a lista `replacements.txt`. Uma figura por linha: `<chave> <largura> <altura> <x> <y> <arquivo.png> [noflip]`, e `#` começa um comentário. A chave tem 16 dígitos hexadecimais; largura e altura são as da textura; x e y são o canto de cima à esquerda da figura na textura em pé. O jogo guarda essa textura de cabeça para baixo, e o porte vira a figura sozinho; `noflip` deixa as linhas como estão. O nome do arquivo não pode ter espaços.
- Para achar a chave, rode com `--button_icons_find=1`: cada textura candidata (512x512, um nível, uma camada, 32 bits) vai para o log uma vez, com a chave, o endereço e o tamanho, e é salva em `local\captures\button-icons\<chave>.png` com as linhas na ordem em que o jogo guarda (a textura dos botões aparece de cabeça para baixo; a transparência não é salva). A chave agora é o FNV-1a de 64 bits dos bytes da textura, e não o XXH3 do build antigo: a lista antiga precisa ser reescrita com as chaves do porte.
- Os PNG são lidos pelo Windows (Windows Imaging Component), em `src\base\png_read.cpp`. Ainda não conferido com o jogo rodando.

### 21/11/2026 — Alt em tela cheia não tira mais o jogador do jogo
- Em tela cheia, apertar Alt soltava o mouse e tirava o dono do jogo. Agora, em tela cheia, o Alt não faz nada; Alt+Tab e a tecla do Windows continuam saindo. Na janela comum, o Alt continua soltando o mouse.

### 21/11/2026 — Desfoque de movimento como no build antigo
- O dono viu as luzes virando rastros longos ao girar a câmera, bem mais do que no build antigo. A causa: o porte marcava o ritmo da tela em 60 por segundo, e o build antigo roda este jogo com 240. O jogo usa esse ritmo na conta do desfoque.
- Comparado no mercado à noite, com a câmera girando: com 60, as lanternas e as vitrines viram manchas compridas; com 240, ficam nítidas, com um desfoque leve.
- O padrão de `vblank_hz` passou de 60 para 240. Isso também tira a trava de 60 quadros por segundo de quem abre o jogo sem a opção.
- A exposição automática foi conferida no caminho e está certa: o jogo mede a cena escura do mercado e sobe a exposição como deve.

### 21/11/2026 — Mouse: a rodinha dá o zoom do mapa
- A pedido do dono, a rodinha do mouse dá o zoom do mapa do menu de pausa, como nos jogos de PC: para a frente aproxima, para trás afasta (cada clique da rodinha empurra o analógico direito para cima ou para baixo por 120 ms). Vale com a janela em primeiro plano, com o mouse preso ou não. Durante o jogo a rodinha não faz nada.
- Nos menus, mover o mouse para cima e para baixo não mexe mais no analógico direito (era isso que dava o zoom sem querer); para os lados continua como antes. Ainda não conferido com o mouse na mão.

### 21/11/2026 — Correções do primeiro teste do dono
- Mapa branco no menu de pausa com o DLSS: o menu era tratado como quadro sem cena 3D e o desenho do mapa ia para a imagem errada. Agora só um filme tocando de verdade (um quadro do decodificador de vídeo nos últimos 250 ms) conta como quadro sem cena 3D. Conferido pelo dono.
- Controle de Xbox: o analógico corta a zona morta do próprio controle e começa logo depois da zona morta do jogo (as duas somadas deixavam a câmera lenta); a vibração ganhou uma curva que fortalece as vibrações leves.
- `--fullscreen=1`: a janela sem borda, cobrindo a tela inteira (a imagem é esticada até ela).
- O log registra a cada 10 s quantos desenhos o DLSS deslocou (na cidade, de 400 a 4.000 por quadro).
- Testado e desfeito: desligar o FXAA do jogo com o DLSS (o caminho "sem anti-serrilhado" do passo de ajuste de tons) deixou a imagem toda amarela.
- As quedas de quadros ao correr pela cidade eram a primeira visita a um bairro novo (o Lantern District): o porte prepara os desenhos dele uma vez (2,4 s num quadro) e guarda para as próximas.

### 21/11/2026 — Controle de Xbox: direcional para cima suga
- Como no build antigo, a pedido do dono: no controle de Xbox, o direcional para cima também põe um dedo no lado esquerdo do touchpad e o aperta (sugar fumaça, neon, dados a qualquer hora), continuando a ser o direcional para cima; o Back faz o mesmo no lado direito (antes, o meio). Os dois juntos são dois dedos, um em cada lado (a cena do carro com o Reggie pede os dois); no teclado, R e G juntos também.

### 21/11/2026 — Controle: teclas fixas para a lata de spray
- A pedido do dono, o teclado não tem mais o modo sensor do F6. Z segurado = controle de lado, X segurado = chacoalhar (os dois juntos: chacoalhar de lado), e o mouse mira a lata enquanto Z ou X está segurado; soltando os dois, ele volta a girar a câmera. Espaço e C continuam sendo X e quadrado o tempo todo.
- M também é o botão Options, como Enter e Esc. O modo sensor do controle de Xbox (L3+R3) e o dedo no touchpad do T não mudaram.

### 21/11/2026 — Controle: botões separados para de lado e chacoalhar; dedo no touchpad
- A pedido do dono, de lado e chacoalhar têm botões próprios (no tutorial é preciso fazer os dois juntos). Controle de Xbox, no modo sensor (L3+R3): A segurado = de lado, X segurado = chacoalhar, analógico direito mira, e o analógico esquerdo vira um dedo no touchpad onde é empurrado. Teclado, no modo sensor (F6): Espaço = de lado, C = chacoalhar, o mouse mira. O Z saiu.
- Teclado: T segurado põe um dedo no touchpad (sem apertar), no meio, e o mouse o move enquanto T está segurado (sugar fumaça, neon, dados). R, G e Tab continuam apertando o touchpad à esquerda, à direita e no meio; no controle de Xbox, o Back aperta no meio.

### 21/11/2026 — Controle: a luz, e duas correções do sensor
- A cor que o jogo pede para a luz do controle vai para o DualSense e o DualShock 4 (com fio ou Bluetooth). No DualSense por Bluetooth, a animação de luz do próprio controle é encerrada antes, como o Linux faz.
- Correção: o PS4 entrega a aceleração ao jogo em g, não em m/s² (o shadPS4 faz o mesmo; o teste de chacoalhar do jogo é 2,5 g). Em m/s², o controle virado de lado contaria como chacoalhando o tempo todo.
- Correção: a escala nominal do giroscópio é 16 unidades por grau por segundo (era 16,4).
- Pesquisa na nuvem sobre os formatos do DualSense e do DualShock 4 (US\$ 2,82): endereços dos sensores, dos dedos, da vibração e da luz conferidos com o Linux e o SDL.

### 21/11/2026 — Controle: vibração no controle de Xbox
- O pedido de vibração do jogo vai para o controle em uso: o Sony (como antes) e agora também o controle de Xbox, pelo XInput (motor esquerdo o forte, direito o leve). Ainda não conferido com o controle na mão.

### 21/11/2026 — Som: o alto-falante do controle
- O jogo abre uma porta de som só para o alto-falante do controle (mono) e toca alguns sons ali, como no PS4. Antes esse som era descartado. Agora ele é misturado ao som principal, dos dois lados, como fazem os jogos de PC (no máximo dois blocos esperam, para não atrasar), e essa porta nunca toma o lugar da principal.
- Conferido: o som principal continua sem perda (0 quadros perdidos em 30 s).

### 21/11/2026 — Controle: o touchpad de verdade
- No DualSense e no DualShock 4, o jogo recebe os dedos que estão no touchpad, até dois, onde estão e com o número de cada toque: deslizar, segurar e dois dedos chegam como no PS4 (antes, só um dedo fixo no meio, na esquerda ou na direita). O touchpad do DualSense, mais alto, é levado à grade do DualShock 4 que o jogo espera (1920x943). Teclado e controle de Xbox continuam com o dedo fixo.
- Ainda não conferido pelo dono com o controle na mão.

### 21/11/2026 — Controle: o sensor de movimento e o DualShock 4
- O jogo lê do controle onde ele aponta (um quaternion), a aceleração e a velocidade de giro: é assim que ele mira a lata de spray e pede o controle "de lado" (o tutorial do grafite). Antes o porte entregava o controle sempre parado, e um jogo novo travava ali.
- DualSense e DualShock 4, com fio ou Bluetooth: o porte lê o giroscópio e o acelerômetro do relatório do controle e calcula para onde ele aponta (o giroscópio gira a estimativa; a gravidade, medida pelo acelerômetro, a puxa devagar de volta para o nível; o desvio do giroscópio é aprendido enquanto o controle está parado).
- O DualShock 4 passa a ser reconhecido (antes só o DualSense): botões, analógicos, gatilhos, sensor e vibração, por USB e por Bluetooth.
- Sem sensor, uma pose feita por teclas (fatos do estudo do jogo feito no build antigo): Z segurado no teclado deixa o controle de lado (depois de um quarto de segundo, um quarto de volta em 0,4 s), um toque rápido chacoalha, e o mouse mira enquanto Z está segurado; no controle de Xbox, L3+R3 juntos ligam o modo sensor, em que A faz o mesmo e o analógico direito mira.
- Parado, o controle agora é entregue deitado (a gravidade no eixo y), como um controle de verdade numa mesa; antes a aceleração era zero.
- Ainda não conferido no tutorial do grafite: precisa do dono com o controle na mão.

### 21/11/2026 — DLSS: filmes, legendas e desenhos por cima da cena em 1920x1080
- Com a cena menor, o jogo desenhava os filmes das cutscenes (1920x1080) e as legendas deles dentro da imagem da cena (1280x720), e eles saíam moles. Agora, com o DLSS, o que o jogo desenha na imagem da cena depois do anti-serrilhado vai direto para a imagem do DLSS em 1920x1080, e nos quadros sem cena 3D (filme, menu) todos esses desenhos vão para lá. Conferido no recorte 1:1 da legenda do save 04: igual à do jogo no tamanho normal.
- Conferido no túnel com combate: imagem certa, validação sem mensagens.

### 21/11/2026 — DLSS nas cutscenes
- Testado em cutscenes. Nas desenhadas pelo jogo (save 17, os desenhos do Fetch) o DLSS roda a cena inteira. Nas que são vídeo pré-gravado (save 04, o carro com o Reggie) o jogo só desenha o vídeo e não há passo de movimento: ali o DLSS não roda, e volta sozinho quando o jogo volta.
- Com o DLSS, o carregador também faz o passo de movimento do jogo rodar em todo quadro (executável + `0x193d58`: `jne` vira `jmp`). Sem o SMAA T2x, o jogo só rodava esse passo com o desfoque de movimento ligado (fato do porte de kam0n4ik).
- O DLSS não se desliga mais de vez numa falha: o quadro fica com o último passo do jogo e ele tenta de novo no seguinte (desiste só depois de 30 falhas seguidas). A ponte não tem mais limite de recriações: a mais antiga das trocadas é solta. O log conta quando o DLSS volta depois de quadros sem ele.
- Achado: o jogo desenha os vídeos pré-gravados (1920x1080) dentro da imagem da cena; com a cena menor eles passam por 1280x720 e ficam mais moles que no tamanho normal (1920x1080, conferido com o rastreio). A corrigir.

### 21/11/2026 — DLSS: correções da revisão na nuvem
- Revisão dos commits do DLSS (US\$ 2,51). Corrigido: `dlss=dlaa` desligava o balanço do jogo sem rodar o DLSS (agora avisa e deixa tudo como sem DLSS); sem `ssn_dlss.dll` ou `nvngx_dlss.dll` a cena ficava menor (agora o porte confere os arquivos no começo e, sem eles, nada muda); faltava barreira se a cena ou os vetores vieram de um programa de computação; o DLSS podia rodar duas vezes no mesmo quadro; a troca de textura no último passo agora usa a visão de mesmo formato de cada uma; as barreiras de imagem incluem as escritas de shaders; desenhos indiretos reconhecidos pelo endereço dos argumentos; textos velhos.
- Os tamanhos reais (múltiplos de 8): Equilíbrio 1112x624, Desempenho 952x536.
- Anotado: o passo dos vetores testa a profundidade deslocada ("maior ou igual") sem ser deslocado, como no porte de kam0n4ik; primeiro suspeito se houver defeito em movimento.
- Conferido no túnel com combate: validação sem mensagens; sem a DLL da NVIDIA o jogo fica no tamanho e no balanço dele.

### 21/11/2026 — DLSS: histórico recomeça depois de uma pausa
- O histórico do DLSS recomeça também quando passa mais de um quarto de segundo sem ele rodar (um menu, uma carga), como no porte de kam0n4ik; antes, só quando um quadro ficava sem DLSS. Conferido no túnel com combate.

### 21/11/2026 — DLSS: texturas mais nítidas nos desenhos da cena
- Os desenhos que o DLSS desloca leem as texturas log2(desenho/saída) − 1 níveis de detalhe acima (o valor do guia da NVIDIA; −1,58 em Qualidade), para a cena menor não sair com texturas borradas. Cada sampler com esse viés é um sampler próprio (no túnel, de 36 para 57; o limite é 128); a resposta guardada do desenho anterior (`gpu_pixel_memo`) leva o viés em conta.
- Conferido no túnel com combate: validação sem mensagens, foto certa.

### 21/11/2026 — DLSS: o balanço da câmera próprio
- Com `--dlss`, o carregador troca uma instrução da função do jogo que balança a câmera para o SMAA T2x (`CameraJitter`, executável + `0x472905`: `and al, dl` vira `xor al, al`; os bytes são conferidos antes). A câmera do jogo não balança mais e o passo do anti-serrilhado roda o FXAA (fato do porte de kam0n4ik).
- O porte desloca o viewport dos desenhos da cena por uma fração de pixel diferente a cada quadro (Halton 2,3 menos meio; 8·(saída/desenho)² posições, pelo menos 8: 18 em Qualidade) e passa o mesmo valor ao DLSS. Só os desenhos na profundidade da cena, com teste de profundidade, antes do passo dos vetores do quadro, e que não são de tela cheia.
- Conferido no túnel com combate: o passo dos vetores continua rodando; uns 4.170 desenhos deslocados por quadro; validação sem mensagens; foto certa; a placa sem mudança (7,93 ms).

### 21/11/2026 — DLSS no jogo
- Com `--dlss=quality` (ou `balanced`, `performance`, `ultra_performance`) a cena 3D é desenhada menor (720, 626, 540 ou 360 linhas, salvo `render_scene_height`) e o DLSS a completa para 1920x1080; a interface continua nítida, em 1080p.
- Como: quando termina o passo dos vetores de movimento, o porte guarda uma cópia da profundidade da cena (o jogo a apaga antes do último passo). No último passo, o DLSS recebe a cena, essa profundidade e os vetores (escala −largura, −altura; profundidade invertida) e escreve uma imagem própria de 1920x1080, que o último passo do jogo lê no lugar da cena. A ponte cria o DLSS de novo quando o tamanho, o modo ou as opções mudam.
- Conferido no túnel com combate: validação do Vulkan sem mensagens, imagem certa. Na placa, 6,49 ms por quadro com o aumento do próprio jogo a 720 linhas contra 7,98 ms com o DLSS (uns 1,5 ms do DLSS em Qualidade).
- Desde a manhã de 21/11 o ritmo fica preso em 100 quadros por segundo no monitor 2 (10,00 ms em todos os testes; de manhã a cidade a 720 linhas dava 8,77 ms): alguma trava de fora do porte. Por ora as comparações usam o tempo da placa.
- Pesquisa na nuvem sobre o porte de kam0n4ik (US\$ 2,36): como ele desliga o jitter do SMAA T2x do jogo, o jitter próprio, o viés das texturas e quando zera o histórico (`docs/dlss.md`). Ainda falta tudo isso aqui.

### 21/11/2026 — DLSS, primeiro passo: a ponte e o teste da memória
- Decisão do dono: o código da NVIDIA entra por uma DLL ponte à parte. `dlss-bridge\ssn_dlss.dll` (licença MIT) é a única parte que fala com a NGX da NVIDIA; o porte (GPL-3) a carrega na hora com `--dlss=<modo>` e roda como antes sem ela. O kit da NVIDIA (cabeçalhos, biblioteca de importação e licença, 4,5 MB) fica em `third_party\DLSS`, baixado por `tools\fetch-deps.ps1 -Dlss`; `nvngx_dlss.dll` (310.9.16, a mesma do build antigo) fica em `local\dlss\` (`dlss_dir`).
- O teste da memória: com a memória do jogo já reservada, o dispositivo foi criado com as extensões da NVIDIA (que ligam o CUDA) e a NGX iniciou nele; o jogo rodou normal (2.023 quadros em 40 s). A armadilha de memória do outro porte não aparece aqui. Tamanhos para 1920x1080, lidos do DLSS: DLAA 1920x1080, Qualidade 1280x720, Equilíbrio 1114x626, Desempenho 960x540, Ultra desempenho 640x360.
- Pesquisa na nuvem sobre o guia da NVIDIA (US\$ 3,72): os fatos (jitter, vetores, profundidade, cor, viés das texturas, ordem de criar e desligar) em `docs/dlss.md`.
- A imagem ainda não muda.

### 21/11/2026 — Revisão final na nuvem da noite
- Revisão dos commits de `ea6907a` a `b81060d` (US\$ 2,47). Nada de corrida nem de trava na thread que entrega os lotes; as tabelas de espalhamento estão certas. Corrigido:
  - se uma entrega à placa falhar (caso raro), os lotes que já estavam na placa eram soltos sem esperar, e eles ainda podiam estar lendo dados que o porte reaproveita. Agora a fila da placa é esperada antes;
  - o reconhecimento do último passo não achava a cena de 960 linhas (1712x960 não é 16:9 exato: o tamanho é arredondado para múltiplo de 8). Agora usa a mesma conta do tamanho, e só procura com `--render_scene_height`;
  - o tamanho só da cena confere também os bytes das instruções antes dos valores; mensagens mais claras; um comentário errado; um diagnóstico de travamento que olhava cercas que a ajudante podia estar usando.
- Conferido no túnel com combate: a cena a 720 e a 960 linhas (8,20 e 10,34 ms por quadro), o último passo achado nos dois tamanhos.

### 21/11/2026 — O porte reconhece o último passo do jogo (o lugar do DLSS)
- Com a cena menor (`--render_scene_height`), o porte acha sozinho o último passo do jogo: um triângulo sobre uma imagem de 1920x1080 que lê uma só imagem menor, de proporção 16:9, a cena. Por enquanto só anota no log, uma vez por tamanho; nada muda na imagem. É o gancho onde o DLSS vai entrar. Achado igual na cidade, no telhado, no mercado e no túnel.
- De quebra, a cena a 720p nos outros lugares: cidade parada 8,77 ms (uns 114 quadros por segundo, contra 88), telhado 10,93 ms (91, contra 80), mercado 12,21 ms (82, contra 77).
- A placa roda na velocidade cheia durante o jogo (túnel: 2.685 MHz, estado P0, 93 a 94% ocupada): para os 144 quadros por segundo o trabalho dela tem que cair um terço.

### 21/11/2026 — O teste da cena menor em outros tamanhos; o programa de iluminação
- `--render_scene_height` em outros tamanhos (quadros por segundo, túnel com combate / mercado): 1080 (normal) 86 / 77; 960 linhas 97 / 82; 864 linhas 107 / 82; 720 linhas 122 / 81. No mercado, abaixo de 960 não ganha mais: ali o leitor segura o quadro. Anotado em `docs/dlss.md` e para o dono.
- O programa de iluminação (CE1675E0) desmontado: dos uns 418 comandos de vetor, só uns 136 (um terço) rodam com todas as pistas ligadas; o resto fica dentro de trechos com pistas desligadas, onde estão os laços. Uma análise por trecho no tradutor ganharia pouco nesse programa; fica de lado.

### 21/11/2026 — Os quatro lugares de teste com tudo da noite: a placa já segura o quadro
- Medido sem a trava de 60, com tudo da noite ligado (uma rodada cada): cidade parada (save 10) 11,41 ms por quadro (uns 88 por segundo; era 13,3 em 20/11); telhado ao pôr do sol (save 32) 12,43 ms (80); túnel com combate (save 06) 11,65 ms (86); mercado à noite (save 34) 13,06 ms (77).
- Nos quatro, a placa (9,2 a 10,2 ms) já trabalha mais que o leitor dos comandos (6,6 a 9,5 ms), e boa parte do trabalho do jogo no caminho é ele esperando a placa. Daqui em diante, o que mais rende é a placa: o DLSS ou desenhar com menos pixels (`--render_scene_height`), e depois os programas da placa (`docs/dlss.md`, README "Próximo passo").

### 21/11/2026 — As tabelas de programas como tabelas de espalhamento (−0,2 ms)
- As tabelas que acham os programas de vértice, de pixel e de computação pelo endereço, e as variantes de cada um, eram árvores de busca (`std::map`): cada desenho fazia de 2 a 4 buscas de umas 10 etapas. Agora são tabelas de espalhamento (`std::unordered_map`) com uma conta curta de espalhamento (uma multiplicação). Os elementos não mudam de lugar na memória, então os ponteiros que o porte guarda para programas e variantes continuam valendo.
- Medido no mercado (o build anterior contra o novo, duas vezes cada): 13,26 e 13,17 ms contra 13,05 e 12,99 ms por quadro; o leitor de 9,77 para 9,37 ms. O trabalho do jogo subiu um pouco (3,47 para 3,64 ms): com o leitor mais rápido, o jogo espera mais a placa, que está perto de segurar o quadro no mercado também. Validação sem mensagens no túnel com combate.
- Também conferido depois da segunda revisão: túnel com combate e `--gpu_sync_gap=2` até o fim (11,58 ms, nenhum quadro acima de 25 ms) e o mercado sem mudança de velocidade (13,28 ms).

### 21/11/2026 — Segunda revisão na nuvem da manhã; 10 minutos andando pela cidade
- **Revisão na nuvem** dos commits de `130d14e` a `f88aea4` (US\$ 2,83). Dois defeitos reais na thread que entrega os lotes ("batch sender"), conferidos e corrigidos:
  - `FinishAll` e `ReleasePrevious` esperavam a cerca (fence) de um lote que a ajudante podia estar entregando naquele instante, e o Vulkan não deixa duas threads usarem a mesma cerca ao mesmo tempo. Agora as duas esperam antes a ajudante entregar tudo (elas já esperam a placa de qualquer jeito);
  - se uma entrega falhasse na ajudante, algumas esperas ficariam paradas para sempre (por cercas e marcas que nunca chegam) e o jogo travaria em vez de só parar a imagem. Agora essas esperas percebem a falha e desistem, e a imagem da janela não é mais pedida depois de uma entrega que falhou.
- Ajustes menores da mesma revisão: a análise do que os programas leem esquece também o par escrito por `v_mad_u64_u32` e `v_mad_i64_i32` e o registrador VCC escrito pelas formas curtas de soma com vai-um e pelas comparações (a análise faz parte do tradutor: as traduções guardadas são refeitas na primeira rodada); a resposta lembrada da escolha do programa de pixel passa a conferir se alguma imagem mudou (e não só quantas existem); o teste do tamanho de desenho confere também os bytes das instruções antes dos valores, arredonda a altura para múltiplo de 8 e trata 1080 como desligado; o tempo da ajudante de entrega aparece separado na linha de ritmo; comentários e o README.
- **10 minutos andando pela cidade** (save 10, `--pad_walk=40`, sem a trava de 60) com as três threads ajudantes: até o fim; memória da placa parada em 6,77 GB do minuto 1,5 ao 10 (sem crescer); nenhum quadro acima de 50 ms durante a caminhada (os 4 que houve foram na carga da cena, entre 13 e 17 s, traduzindo os programas); no fim, 10,2 ms por quadro (uns 98 por segundo) andando pela cidade. Fotos certas.

### 21/11/2026 — Só a cena com menos pixels, a interface em 1080p (teste, o caminho do DLSS)
- Nova opção de teste `--render_scene_height=N` (desligada por padrão): só a cena 3D desenha com N linhas (720: 1280x720). A imagem final e a interface continuam em 1920x1080, e o último passo do próprio jogo aumenta a cena, como o PS4 Pro faz (ele desenha 3200x1800 para uma saída 3840x2160). É nesse passo que o DLSS vai entrar.
- Como: além do tamanho de desenho na função que monta os tamanhos, a função de troca de modo do jogo copia, no modo do PS4 comum, o mesmo par 1920/1080 para o tamanho de desenho e para o de saída. Essas duas cópias viram instruções que não fazem nada, e o tamanho de desenho do modo Pro, que elas substituiriam, passa a ser o da cena. Os bytes dos seis lugares são conferidos antes de qualquer troca (atualização 1.07; outro executável fica como está). Fatos da desmontagem do executável, em `local\`.
- Medido: túnel com combate, 8,23 ms por quadro (uns 122 por segundo, contra uns 86), o mesmo ganho de desenhar tudo a 720p, mas com as legendas, o mapa e a interface nítidos; mercado, de 13,35 para 12,42 ms (de uns 75 para 81 por segundo), a placa de 10,24 para 6,66 ms. Validação sem mensagens no túnel com combate; fotos certas, a cena só um pouco mais macia.
- Fica desligada: menos pixels é uma troca de qualidade por velocidade, decisão do dono; com o DLSS no último passo a nitidez volta.
- **Tentado e sem ganho:** pedaços maiores de lote (`--gpu_piece_draws` 512 e 1024) no túnel com combate, onde a placa segura o quadro: 11,65 a 11,87 ms contra 11,62 e 11,69 com 256.
- **Medida que não serviu:** traduzir o programa de iluminação (CE1675E0) sem a escolha que mantém o valor antigo nas pistas desligadas, para medir quanto ela custa. Ele ficou 5 vezes mais lento (13 contra 2,5 ms): os laços dele dependem das pistas que desligam para terminar. Medir esse custo pede uma análise por trecho do código; fica anotado.

### 21/11/2026 — No túnel, a placa já segura o quadro: a 720p, 122 quadros por segundo
- Rodada de 5 minutos no túnel com combate com as três threads ajudantes ligadas: até o fim, 11,64 ms por quadro, nenhum quadro acima de 25 ms.
- Nela, o leitor leva só 6,9 ms, e o jogo 4,7 ms: a maior parte é o jogo esperando a placa (10,0 ms por quadro) terminar a computação.
- O mesmo túnel a 720p (`--render_height=720`): o quadro cai de 11,62 para **8,22 ms (de 86 para 122 quadros por segundo)**. A placa vai de 10,15 para 6,73 ms, o trabalho do jogo de 4,74 para 2,51 ms e o leitor de 6,89 para 5,71 ms. Nos lugares mais leves que o mercado, a placa já é quem segura o quadro, e desenhar menos pixels (o DLSS) dá muito já agora. Anotado em `docs/dlss.md`.

### 21/11/2026 — Os lotes entregues à placa por uma thread ajudante (−0,5 ms)
- Nova opção `gpu_submit_thread` (ligada por padrão). Entregar cada lote ao driver da placa (`vkQueueSubmit`) custava ao leitor uns 0,5 ms por quadro, em uns 53 lotes. Agora uma terceira thread ajudante, a "batch sender", entrega os lotes na ordem em que o leitor os deixa, e o leitor segue lendo os comandos. Os bytes das páginas do jogo continuam sendo tirados pelo próprio leitor antes de o jogo poder ver que a placa passou daquele ponto.
- Toda outra entrega para a fila da placa (um lote que é esperado, as texturas, a imagem da janela) espera antes a ajudante entregar tudo o que já tinha recebido. Assim a fila mantém a ordem do leitor e só uma thread a usa por vez.
- Medido no mercado (desligada e ligada duas vezes): 13,42 e 14,02 ms contra 13,17 e 13,25 ms por quadro; a parte do leitor de 10,1 a 10,8 para 9,7 a 9,9 ms. Validação sem mensagens no túnel com combate (a camada de validação também acusa duas threads usando a fila ao mesmo tempo); foto certa; túnel com combate e `--gpu_sync_gap=2` até o fim, sem quadro acima de 25 ms.

### 21/11/2026 — Escolha do programa de pixel: as mesmas texturas do desenho anterior (−0,15 ms)
- Nova opção `gpu_pixel_memo_textures` (ligada por padrão), uma segunda chance da resposta guardada do desenho anterior (`gpu_pixel_memo`). Quando os dados do desenho mudam (muitas vezes só o endereço das constantes de cada objeto), o porte lê as texturas e os samplers como antes. Se eles forem os mesmos do desenho anterior, com os mesmos registradores, imagens e passada, o resto da escolha (achar as imagens lidas, os lugares das texturas, a variante) é o mesmo e é pulado. No mercado, uns 1.200 desenhos por quadro (28% dos que não repetiam o anterior).
- Medido no mercado (desligada e ligada duas vezes): 13,75 e 13,60 ms contra 13,53 e 13,52 ms por quadro; o leitor de 10,55 para 10,34 ms. Validação sem mensagens no túnel com combate; fotos do mercado e do túnel certas.

### 21/11/2026 — Medidas da manhã: 720p, o leitor numa thread própria de novo
- **O jogo a 720p** (`--render_height=720`), mercado, duas vezes cada: a placa cai de 10,16 para 6,72 ms por quadro; o trabalho do jogo no caminho, de 3,13 para 2,79 ms; o quadro, de 13,81 e 13,65 para 13,21 e 13,34 ms (o leitor ainda segura o quadro). Anotado em `docs/dlss.md` (passo 2).
- **O leitor numa thread própria, medido de novo** depois das melhorias da noite: ainda perde (14,49 e 14,24 contra 13,49 e 13,93 ms). A causa ficou clara: sem o trabalho do jogo entre um quadro e outro, o primeiro lote do quadro seguinte espera a olhada na memória inteira (1,6 a 1,7 ms contra 0,1 a 0,2). Continua desligada.
- **Tentado e desfeito:** guardar as respostas de 16 desenhos para a escolha do programa de pixel, em vez de só a do anterior. Só 9 desenhos por quadro acharam uma resposta de alguns desenhos atrás: os que não repetem o anterior têm dados novos de verdade.
- O programa Stream Deck estava usando uns 1,4 núcleos do processador o tempo todo. Numa rodada o jogo teve quadros de 40 a 118 ms que os contadores do porte não explicam (a thread perdeu o processador). Fica anotado para o dono.

### 21/11/2026 — Revisão na nuvem da manhã e o jogo desenhando com menos pixels (teste)
- **Revisão na nuvem** dos commits de `058efd4` a `a7541fd` (US\$ 2,74). Nada achado nos contadores das ajudantes nem nas imagens lembradas do desenho anterior. Conferido e corrigido:
  - com `--gpu_reader_thread=1` (desligada por padrão), o jogo podia ligar ou desligar uma fila de computação enquanto o leitor ainda tinha bilhetes dela (o anel e o ponteiro de leitura). Agora as duas funções esperam o leitor terminar os bilhetes deixados (`Gpu::DrainReader`);
  - a olhada adiante, pulada desde hoje quando os arquivos do jogo dão todos os programas, confiava numa marca que não percebia um registro que não pôde ser gravado. Agora uma falha de gravação deixa a marca como "parcial". E se aparecer um programa de computação sem textura que os arquivos não deram, o porte avisa no log uma vez e a olhada adiante volta a rodar até o fim da partida (cobre programas que estejam fora dos arquivos de shaders);
  - a análise do que os programas leem passa a esquecer também o par de registradores escalares escrito pelas formas longas de `v_add_i32` e parecidas e de `v_div_scale` (risco baixo). Como a análise faz parte do tradutor, as traduções guardadas são refeitas na primeira rodada;
  - comentários e documentos desatualizados (`renderer.h`, `gnm_gpu.h`, `docs/jogo-e-porte-juntos.md`, `README.md`), e um comentário sobre uma ajudante que às vezes dorme com um bilhete na fila (nada trava: quem espera por ela a acorda).
- **Teste `--render_height=N`:** o jogo inteiro, interface incluída, desenha com N linhas em vez de 1080 (720: 1280x720), trocando na carga os oito valores 1920 e 1080 do código do jogo que dão os tamanhos (fatos do build antigo, conferidos na desmontagem; os oito são conferidos antes de qualquer troca, e outro executável fica como está). Primeira rodada no mercado a 720p: a placa caiu de 10,15 para 6,63 ms por quadro, a espera do "gpu deliverer" de 4,4 para 2,1 ms (com 2 lotes por rodar em vez de 7) e o quadro de uns 13,7 para 13,17 ms (o leitor ainda segura o quadro). A imagem sai certa, só menor. É o passo 2 de `docs/dlss.md`: o teto do que o DLSS pode dar na placa.

### 21/11/2026 — Medida: o jogo espera a placa 0,86 ms por quadro
- Um perfil do processador no mercado mostrou 0,86 ms por quadro numa só instrução do jogo: um laço que espera um contador na memória, de 50 em 50 microssegundos. É o jogo esperando o resultado da computação que acabou de mandar (`sceGnmDingDong`), antes de mandar os desenhos. Quem escreve o contador é o ajudante "gpu deliverer", depois que a placa roda o lote.
- Nova linha de ritmo, "the gpu deliverer's waits": o ajudante espera a placa uns 4,4 ms por quadro, em 2 a 3 esperas, com uns 7 lotes ainda por rodar quando cada uma começa. No começo de cada quadro a placa ainda está terminando o quadro anterior, e a computação do jogo fica na fila atrás. Uma placa mais rápida no fim do quadro (DLSS, menos pixels) diminui essa espera. Detalhes em `docs/jogo-e-porte-juntos.md`.
- Também medido e deixado como estava: perguntas mais estreitas ao Windows sobre a memória escrita (`--gpu_sync_gap` 4 ou 2 em vez de 16). As perguntas passam por 25% menos páginas, mas o ganho ficou dentro do ruído (13,33 e 13,50 ms com 4, 13,61 e 13,71 com 2, contra 13,81 e 13,56 com 16).

### 21/11/2026 — A olhada adiante nos comandos só quando falta algum programa (−0,3 ms)
- A cada envio do jogo, o porte percorria a lista de comandos inteira antes de ler, procurando programas de computação novos para preparar mais cedo ("olhada adiante", de 16/11). Desde 18/11 o porte prepara, a partir dos arquivos do jogo, todos os programas de computação que essa olhada poderia achar (os que leem texturas ela já pulava). Nas 709 rodadas guardadas em `out\` desde então, ela não achou nenhum programa novo, e custava 0,29 ms por quadro no mercado.
- Agora ela só roda quando os arquivos do jogo não puderam ser lidos. Nova opção `gpu_foresee_always=1` para rodar sempre, como antes.
- Medido no mercado (pulando e rodando, duas vezes cada): 13,92 e 13,63 ms contra 13,99 e 14,37 ms por quadro. Túnel com combate: 11,70 ms, sem quadro acima de 25 ms (nenhum efeito trava na primeira vez).

### 21/11/2026 — As imagens de cada desenho, lembradas do desenho anterior (−0,2 ms); plano do DLSS
- Nova opção `gpu_target_memo` (ligada por padrão). Cada desenho procurava de novo as imagens em que desenha (até 8 de cor e a de profundidade) numa tabela por endereço. Agora, quando os registradores que dão essas imagens são os mesmos do desenho anterior e nenhuma imagem foi criada, mudou de endereço ou cresceu desde então, o desenho usa as mesmas imagens sem procurar. No mercado, 98,7% dos desenhos (uns 9.800 de 9.900 por quadro) acertam.
- Medido no mercado, desligada e ligada duas vezes: 14,04 e 14,07 ms contra 13,87 e 13,84 ms. A parte "imagens" do leitor caiu de 0,5 para 0,3 ms por quadro. Validação sem mensagens e foto certa no túnel com combate; túnel com combate e `--gpu_sync_gap=2` até o fim, sem quadro acima de 25 ms.
- **Tentado e desfeito:** a mesma ideia para os programas de vértice (`gpu_vertex_memo`). Nenhum desenho acertou (0 de 9.900): os dados de cada desenho mudam sempre (a posição do objeto, por exemplo). A conferência custava uns 0,1 ms. Removida.
- **Plano do DLSS** em `docs/dlss.md`, com os fatos do build antigo e a pesquisa na nuvem de 21/11 (US\$ 4,05): o fork do shadPS4 de eFMann para o Bloodborne (o mais completo), o bbport e um outro porte do próprio Second Son. O achado mais útil: o jogo tem um tamanho de desenho separado do tamanho da tela, os seus próprios vetores de movimento e um desenho final que escala a cena, e é nesse desenho que o DLSS entra. Hoje o DLSS não daria quadros a mais: quem segura o quadro é o leitor, não a placa. Falta uma decisão do dono sobre como entra o código da NVIDIA.

### 21/11/2026 — O leitor e as duas threads ajudantes param de disputar a mesma memória (−0,6 ms)
- O perfil do leitor mostrava uns 0,45 ms por quadro só em passar bilhetes para as duas threads ajudantes ("memory asker" e "draw recorder"). Os contadores de bilhetes do leitor e da ajudante ficavam no mesmo pedaço de 64 bytes da memória (a "linha" que o processador move inteira de um núcleo para o outro). Cada bilhete fazia essa linha ir e voltar entre os dois núcleos, e o leitor esperava por ela. Isso acontece umas 20 mil vezes por quadro no "memory asker" e umas 10 mil no "draw recorder" (cada desenho fecha o seu bilhete).
- Agora cada contador e cada bilhete fica numa linha só sua. O leitor guarda a sua própria cópia de até onde a ajudante chegou e só relê o contador dela quando a fila parece cheia.
- Medido no mercado, o build anterior contra o novo, duas vezes cada: 14,98 e 14,94 ms contra 14,50 e 14,24 ms por quadro. A parte do leitor caiu de 12,0 para 11,2 a 11,4 ms. Validação sem mensagens e foto certa no túnel com combate.
- `tools\speed.ps1` ganhou `-Exes`: alterna entre dois programas compilados (para medir uma mudança que não tem opção para ligar e desligar).
- **Tentados e desfeitos:**
  - perguntar ao Windows por uma parte quieta da memória só uma vez por chamada do jogo, e não a cada lote: 14,79 contra 14,75 ms, e as mesmas ~505 perguntas por quadro. Não economizava nada. As páginas perdidas não subiram (40 contra 43 por lote). Removido;
  - a olhada adiante nos programas de computação copiando só os registradores de que precisa: nada mudou (0,28 ms por quadro dos dois jeitos). Desfeito.

### 21/11/2026 — A leitura numa thread própria tem teto baixo (cerca de 1 ms)
- Medido no mercado, `gpu_reader_thread` sozinha contra o padrão, duas vezes cada: 14,7 e 14,8 ms (desligada) contra 15,5 e 15,5 ms (ligada). A espera pela olhada na memória inteira sobe de 0,2 a 0,4 para 1,6 ms, como previsto.
- O achado principal: com a thread própria, o trabalho do jogo no caminho cai só de 3,0 para 1,8 ms. Depois de esperar a placa terminar a computação, o jogo faz mais um trecho do seu trabalho que depende desse resultado, e esse trecho não pode correr junto com o leitor. O ganho máximo deste passo é de uns 1,2 ms, menos o que a thread própria custa, e não os 3 ms estimados.
- Decisão: a opção fica desligada e o passo 1 do plano dos 144 sai da frente. O próximo foco é o que ainda pesa na leitura dos comandos (11,7 ms no mercado: os desenhos 6,2, a procura de páginas escritas 1,8, a computação 0,7 e a leitura dos pacotes) e o trabalho da placa (10,2 ms).

### 21/11/2026 — A leitura dos comandos numa thread própria (pronta, desligada)
- Nova opção `gpu_reader_thread` (desligada por padrão). As chamadas do jogo só deixam bilhetes numa fila, e uma thread própria ("command reader") roda os comandos na mesma ordem. O ponteiro de leitura do anel de computação é escrito pelo leitor depois do trecho (`Gpu::ReadPointerAfter`).
- Medido no mercado, ligada junto com `gpu_look_read_only`, contra o padrão, duas vezes cada: 15,2 e 14,8 ms (desligada) contra 16,1 e 15,4 ms (ligada). O trabalho do próprio jogo no caminho caiu de 3,0 para 1,8 ms (ele passa a correr ao mesmo tempo), mas o leitor ficou uns 2 ms mais lento:
  - as partes quentes passaram de 0,4 para 2,0 ms por quadro: com a olhada inteira só lendo as marcas, mais partes ficam quentes e são olhadas a cada chamada;
  - os desenhos, de 6,3 para 7,7 ms: o jogo e o leitor disputam o processador ao mesmo tempo.
- Fica desligada. Próximos: medir a thread própria sem `gpu_look_read_only`; deixar as partes quentes mais baratas; pôr o leitor e a thread do jogo em núcleos diferentes.

### 21/11/2026 — Revisão na nuvem dos commits da noite e README novo
- A pedido do dono, cada revisão em lote na nuvem passa a pedir também versões novas dos documentos. Eu confiro de leve (só os defeitos apontados e o que mudou nos documentos), guardo as versões antigas em `local\docs-antigos\<data>\` e troco. Desta vez (US\$ 8,20, o teto de US\$ 8) a sessão gastou o orçamento lendo o código e escrevendo o README: o relatório dos commits e os outros documentos não chegaram a sair.
- **README novo:** as opções úteis organizadas em grupos e o "Próximo passo" reescrito na ordem combinada com o dono (o jogo e o porte ao mesmo tempo, mais threads ajudantes, DLSS, medir; depois programas da placa, esperas e o desenho no nível do motor), com o que está em aberto fora da ordem de velocidade e o que já foi feito. Versão anterior em `local\docs-antigos\2026-11-21\`.
- **Dois defeitos que a revisão achou, conferidos e corrigidos:**
  - num quadro sem nenhum lote, a olhada na memória inteira do quadro seguinte começava por cima da anterior ainda não usada: as páginas que a anterior achou se perdiam e a thread principal esperava ela terminar. Agora, enquanto houver uma olhada não usada, outra não começa;
  - a análise dos programas não esquecia o registrador escalar escrito por `v_readlane_b32` (nem pelas formas longas de `v_readlane_b32` e `v_readfirstlane_b32`), e podia seguir uma leitura até o lugar errado. Nenhum defeito visto por causa disso.

### 21/11/2026 — A olhada na memória inteira só lendo as marcas (pronta, desligada)
- Nova opção `gpu_look_read_only` (desligada por padrão). A olhada na memória inteira, uma vez por quadro, passa a só ler as marcas de página escrita, sem apagar nenhuma, e nada espera por ela. As marcas de "quente" e "quieta" são atualizadas quando ela chega. Quem leva as páginas para a placa são só as olhadas de cada lote (as partes que os programas pedem e as partes quentes). Nova função `AddrSpace::PeekWrittenPages` (pergunta ao Windows sem apagar as marcas).
- Conferido ligada: validação sem mensagens (túnel com combate), foto do mercado certa, túnel com combate e `--gpu_sync_gap=2` até o fim, sem quadro acima de 25 ms.
- Medido no mercado (desligada e ligada duas vezes): 15,8 e 15,5 ms contra 16,7 e 15,8 ms. Com uma thread só ela custa uns 0,3 a 0,6 ms: as páginas que a olhada inteira deixava de pegar passam a ser pegas pela olhada das partes quentes, na thread principal (0,4 a 0,5 para 0,6 a 0,7 ms). Ela só vale com a leitura dos comandos numa thread própria, quando tira do caminho a espera de 2,15 ms da olhada inteira. Fica desligada até lá (passo 3 de `docs/jogo-e-porte-juntos.md`).

### 21/11/2026 — Auditoria: a olhada na memória inteira não acha nada que os lotes não achem
- Nova opção de teste `--gpu_look_audit=1`. As páginas que a olhada na memória inteira acha em cada quadro (2,15 ms por quadro no mercado) são separadas pelo que leu as suas partes no quadro seguinte: partes que os programas pediram (o lote as acha sozinho), partes só de texturas, ou nada.
- Resultado no mercado, no túnel com combate e na cidade, parada e virando a câmera: de 9 a 24 páginas por quadro, todas em partes que os programas pediram no quadro seguinte (no túnel, 0 a 1 em parte que nada leu). Nenhuma página só de textura nesses lugares.
- Conclusão em `docs/jogo-e-porte-juntos.md`: a olhada inteira pode sair do caminho do quadro. Antes, cada textura usada vai pedir as suas partes uma vez por quadro, para cobrir texturas que o jogo reescreve no mesmo lugar, como vídeos.

### 21/11/2026 — Plano do jogo e do porte ao mesmo tempo; a olhada na memória inteira medida
- A linha de ritmo agora mostra quanto a olhada na memória inteira (uma vez por quadro, num ajudante) leva sozinha: 2,15 ms por quadro no mercado à noite. Hoje ela fica escondida atrás do trabalho próprio do jogo (3,2 ms).
- Plano em `docs/jogo-e-porte-juntos.md`. Só pôr a leitura dos comandos numa thread própria ganharia uns 1 ms (a olhada passaria a ser esperada); com a olhada fora do caminho, até uns 3 ms. A ideia nova para isso é as texturas pedirem as suas partes a cada lote, como os buffers, para que a olhada inteira deixe de ser obrigatória antes de cada quadro. Antes, uma auditoria vai contar o que só a olhada inteira acha.

### 21/11/2026 — Um desenho igual ao anterior recebe a mesma resposta do programa de pixel
- **O que era:** para cada desenho, o porte relia na memória do jogo as tabelas de texturas e samplers do programa de pixel, montava o estado de que a tradução depende, procurava as imagens desenhadas que ele lê e o lugar de cada textura e sampler. No mercado isso custava 3,1 ms por quadro da thread principal. Mais da metade dos desenhos repete exatamente o que o desenho anterior pediu (o mesmo material em vários objetos).
- **Agora** (`gpu_pixel_memo`, ligado por padrão): o porte guarda a resposta do desenho anterior e tudo de que ela saiu (o programa, as 16 palavras de dados, os 38 registros que a escolha lê, as imagens em que o desenho pinta e as saídas do programa de vértice). Se o desenho seguinte pede o mesmo, no mesmo quadro, na mesma chamada do jogo e na mesma etapa, sem imagem nova criada no meio, recebe a mesma resposta: o mesmo programa traduzido, os mesmos lugares de texturas e samplers e as mesmas imagens lidas. Não se guarda nada quando alguma textura do desenho ainda estava sendo preparada.
- **Medido no mercado** (desligado e ligado duas vezes, na mesma sessão): 16,1 e 16,0 ms por quadro contra 15,6 e 15,6 ms. 57% dos desenhos reaproveitaram (5.698 de 9.965 por quadro), e a escolha dos programas de pixel caiu de 3,1 para 2,5 ms. No túnel com combate, 73% reaproveitam.
- **Conferido com o reaproveitamento ligado:** camada de validação sem mensagens no túnel com combate e no mercado. Teste do pisca-pisca: numa primeira série, 1 de 3 rodadas teve um salto pequeno (−4 níveis num quadro só, aos 37,7 s); a série seguinte de 6 rodadas passou inteira. O dono achou que não volta e pediu para seguir. `--gpu_pixel_memo=0` desliga.

### 21/11/2026 — Meta de 144 quadros por segundo no plano
- O dono quer o jogo fluido a pelo menos 144 quadros por segundo. Entrou no "Próximo passo" do README, com a ordem combinada: o jogo e o porte trabalhando ao mesmo tempo, mais threads ajudantes, DLSS e, depois de medir o que sobra, traduzir melhor os programas da placa e estudar trocar o jeito de desenhar no nível do motor do jogo. Recompilar o código do jogo não entra: ele já roda direto no processador do PC.

### 21/11/2026 — A gravação dos comandos de cada desenho vai para uma thread ajudante
- **O que era:** no mercado à noite, a thread que lê os comandos do jogo é quem segura o quadro (uns 14,5 ms dos 17,4; a placa faz os seus 10 ms ao mesmo tempo, sem esperar). Dessa thread, 2,5 a 3 ms por quadro iam para gravar no Vulkan os comandos de cada desenho, quase 9.900 por quadro, e boa parte desse tempo era do driver da placa.
- **Agora** (`gpu_record_thread`, ligado por padrão): a gravação de cada desenho vira bilhetes num anel de vagas de 1 KB, com o estado (profundidade, stencil, cull, bias, constantes de mistura), viewport e tesoura, as constantes, o pipeline, o buffer de índices, o desenho e a consulta de oclusão. Uma thread ajudante ("draw recorder") grava os bilhetes no lote, na mesma ordem. Tudo o mais que vai para o lote (troca de etapa, barreiras, cópias, programas de computação, o começo e o fim do lote) passa por `Direct()`, que antes espera a ajudante gravar todos os bilhetes deixados. Cada vaga diz para qual lista de comandos é. Com a ajudante desligada, a própria thread principal grava os bilhetes logo que o desenho termina (os mesmos bilhetes, o mesmo código de gravação).
- **Pool próprio:** o Vulkan só aceita uma thread por vez num pool de comandos, e a thread principal continua gravando em outras listas enquanto a ajudante trabalha (cópias de texturas, cópias da memória). Por isso as listas dos lotes passaram para um pool só delas.
- **Medido no mercado** (desligado e ligado duas vezes, na mesma sessão): 17,9 e 17,5 ms por quadro contra 16,4 e 16,1 ms. A gravação na thread principal caiu de 3,0 para 1,3 ms (só os bilhetes). Desligada, a ajudante custa uns 0,4 ms a mais que o código antigo, que gravava direto. No túnel com combate, a thread principal caiu de 9,3 para 8,2 ms por quadro, e o quadro de 13,2 para 12,1 ms.
- **Conferido com a ajudante ligada:** a camada de validação do Vulkan, que também acusa duas threads na mesma lista ou no mesmo pool, ficou sem nenhuma mensagem no túnel com combate e no mercado; fotos certas nos dois; teste do pisca-pisca 3 de 3; túnel com combate e `--gpu_sync_gap=2` até o fim, com 1 quadro de 25 ms. `--gpu_record_thread=0` faz a thread principal gravar os bilhetes.
- **No mercado, nesta noite:** de uns 19 ms por quadro para uns 16,2 ms (cerca de 62 quadros por segundo sem a trava de 60).

### 21/11/2026 — A conferência da memória de cada desenho vai para uma thread ajudante
- **O que era:** a conferência nova (o que cada desenho lê, pela análise dos programas) custava 1,9 ms por quadro da thread que lê os comandos, e no mercado essa thread é quem segura o quadro (15,7 ms dos 18,7; a placa faz os seus 10 ms ao mesmo tempo).
- **Agora** (`gpu_touch_thread`, ligado por padrão): a thread que lê os comandos só deixa um bilhete com o programa e os seus 16 dados, ou com o trecho de memória dos índices, e segue. Uma thread ajudante ("memory asker") faz a mesma conta de antes, na mesma ordem, e marca as partes a perguntar ao Windows. Antes de cada olhada na memória (`SyncMemory`) e antes da linha de ritmo que lê os contadores, a thread principal espera a ajudante terminar os bilhetes. Se a ajudante estiver dormindo nessa hora, é acordada, então ninguém espera para sempre. Entre um quadro e outro a ajudante dorme.
- **Medido no mercado** (desligado e ligado duas vezes, na mesma sessão): 18,8 e 18,6 ms por quadro contra 17,5 e 17,3 ms. A parte "perguntar pela memória" da thread principal caiu de 1,9 para 0,6 ms (só o bilhete), e os quadros acima de 25 ms de 15 e 4 para 2 e 2.
- **Conferido com a ajudante ligada:** camada de validação sem mensagens (túnel com combate); teste do pisca-pisca 3 de 3; túnel com combate e `--gpu_sync_gap=2` (o teste que travava em 19/11) até o fim, com 1 quadro acima de 25 ms (26 ms). `--gpu_touch_thread=0` volta ao jeito anterior.

### 21/11/2026 — Notas revistas com as respostas do dono
- **Carro do túnel:** o dono disse que não sai diferente do PS5; tirado da lista.
- **Cor geral:** deixada para depois. O dono prefere que eu foque em defeitos de imagem concretos.
- **Chuva, fumaça e faíscas de longe, objetos atrasados:** "provavelmente" resolvidos. No save da cidade, reflexos, pingos e névoa estão "quase perfeitos".
- **Pisca-pisca de vez em quando (20/11):** o dono não o viu mais, e o teste do cais passou nas 6 rodadas seguidas de 21/11. Fica encerrado; o teste continua rodando a cada mudança de risco.
- O README ("Próximo passo") e a lista da área de trabalho do dono (agora em inglês) foram limpos dos itens resolvidos e dos pedidos que ele já respondeu.
- **Busca de textura lembrando a última:** testada e desfeita. No mercado, 18,0 e 18,4 ms por quadro, contra 17,9 e 18,0 antes; os programas de pixel ficaram em 3,3 a 3,4 ms. A segunda busca já era barata.
- **Copiar só as palavras de tabela usadas** (a ideia: as cargas de dados que não levam a descritor guardariam só o endereço): testada e desfeita. "Perguntar pela memória" ficou em 1,9 a 2,0 ms por quadro no mercado, igual a antes.
- **Ligar a memória do jogo uma vez por lote como buffer de índices** (cada desenho diria onde começam os seus índices, em vez de uma ligação por desenho, umas 9.900 por quadro no mercado): testada e desfeita. A camada de validação ficou sem mensagens e o teste do pisca-pisca passou, mas, alternando desligado e ligado no mercado, a gravação dos comandos caiu só de 2,5 a 2,6 para 2,4 ms, e o quadro piorou: 18,9, 18,1 e 17,9 ms desligado contra 18,5, 19,3 e 18,6 ms ligado, com mais quadros acima de 25 ms. O mais provável é que o driver da placa tenha trabalho extra com um buffer de índices do tamanho da memória inteira.

### 21/11/2026 — DLSS entra no plano; fumaça do túnel deixada de lado
- **DLSS** (pedido do dono): ainda falta no porte e entrou no "Próximo passo" do README, antes do contador de FPS. Ajuda na velocidade, e a do build antigo não ficou boa. A referência será o trabalho da comunidade com Bloodborne emulado (só fatos e o jeito de fazer, nunca código). Fato anotado do build antigo: ele também passa pelo DLSS os quadros de 720p das cenas de vídeo do motor (`SHADPS4_DLSS_CUTSCENES`), misturando quadros.
- **Fumaça com o Delsin deitado no túnel** (save 06, cena logo depois da abertura): o dono achou forte demais e pediu todos os quadros dos dois builds. O porte gravou os 1.400 quadros da cena (`--gpu_frame_at=33 --gpu_save=1 --gpu_save_burst=1400`). As fotos gravadas pelo porte têm as mesmas cores da janela (média medida igual). O build antigo só aguenta cerca de 1 s de fotos por quadro por rodada: depois disso a memória da placa acaba e ele fecha. Com o DLSS ligado, a foto "só do jogo" dele sai preta; a que funciona é a da tela. O dono olhou e disse que a diferença é pequena: o trabalho foi interrompido e as fotos apagadas.
- **Referência de PS5** (foto 4K do dono, início da luta no túnel): o build antigo fica bem perto dela. Achei a lateral do carro mais escura no porte; o dono olhou e disse que não é.

### 21/11/2026 — Cada desenho pede ao Windows só a memória que os programas dele leem
- **Antes:** antes de cada lote ir para a placa, o porte pergunta ao Windows quais partes da memória o jogo escreveu, para levar à cópia da placa o que os programas do lote vão ler. Para saber o que eles leem, o porte olhava as 16 palavras de dados de cada programa e tratava como lugar lido tudo o que parecia um endereço, mais 64 palavras de cada tabela apontada. Isso dava muitas partes que nenhum programa lê.
- **Agora** (`gpu_touch_analysed`, a ideia 1 da pesquisa na nuvem de custo por desenho; o shadPS4 faz assim): a análise de cada programa já sabia quais tabelas ele carrega e por quais descritores lê buffers. Ela passou a registrar também as cargas de constantes (`s_buffer_load`), as cargas de dados que não levam a descritor e se o programa lê algum lugar que não dá para seguir (um ponteiro calculado, um deslocamento num registrador). Para cada desenho, o porte pede só as palavras dessas cargas e os buffers lidos ou escritos. Um programa com leitura que não dá para seguir continua com o jeito antigo (no mercado, 28 de 20.500 por quadro).
- **Conferência antes de ligar** (`--gpu_touch_audit=1`, os dois jeitos em cada desenho, um só contado): no mercado à noite, o jeito antigo pedia umas 3.430 partes de 256 KB por quadro, e o novo pede 1.170. O novo também acha umas 8 partes por quadro que o antigo não via (tabelas alcançadas por dois ponteiros seguidos).
- **Medido no mercado** (`tools\speed.ps1 -Scene market`, desligado e ligado duas vezes): quadro de 19,2 e 18,7 ms para 17,9 e 18,0 ms (cerca de 1 ms a menos); quadros acima de 25 ms de 27 e 16 para 7 e 7. As perguntas ao Windows caíram de umas 455 mil para 311 mil páginas por quadro.
- **Conferido:** fotos iguais nos dois jeitos (mercado e túnel); teste do pisca-pisca com o jeito novo, 3 de 3 rodadas sem salto; túnel com combate e `--gpu_sync_gap=2` (o teste que travava em 19/11) até o fim, sem quadro acima de 25 ms. A contagem das páginas que as olhadas normais perderiam (`--gpu_sync_whole_always=1`) ficou parecida: no mercado, 40,0 contra 39,6 por lote; no túnel, 8,3 contra 9,7, valor que varia muito de uma janela para outra durante a luta. Essa contagem inclui páginas que nenhum programa lê, então sobe naturalmente quando se pergunta menos.
- **Tradutor:** como a análise faz parte dele, as traduções guardadas são refeitas na primeira rodada.
- **Tradutor conferido** (save 06, túnel com combate, ``--translator_check --compute_check --vk_validation``): 698 de 698 programas de vértice batem com o interpretador; programas de computação só com diferenças de arredondamento; validação sem nenhuma mensagem; ``spirv-val`` 1.727 de 1.727. A primeira rodada deu 5 programas de vértice diferentes: a conferência roda o programa na placa na mesma hora, antes de o jeito novo pedir a memória do desenho. Agora essa conferência pede a memória do programa de vértice antes de rodar. No jogo normal o desenho só entra no lote depois do pedido.
- **Ligado por padrão;** ``--gpu_touch_analysed=0`` volta ao jeito antigo.

### 21/11/2026 — Correções da revisão na nuvem dos commits de 20/11
- O dono pediu que uma sessão na nuvem revise os commits de cada sessão de trabalho, em lote, no fim. A primeira revisão (US$ 2,83) leu os 9 commits de 20/11 e não achou defeito sério no código arriscado: os bytes escritos à mão para a câmera do mouse batem com os comentários, as constantes do desenho batem com o tradutor (o plano de corte em 232 bytes), o atalho do pipeline não fica com ponteiro solto e o sampler se comporta como antes.
- **Corrigido:**
  - **título da janela:** só mudava quando chegava quadro novo, então um jogo travado continuava mostrando o último número de quadros por segundo. Agora muda a cada meio segundo e mostra 0 quando o jogo trava;
  - **câmera do mouse:** conferido na desmontagem do jogo o que a revisão não pôde ver. Depois do desvio, o jogo não lê as marcas de comparação do processador antes da próxima chamada, e o ponteiro usado para o limite de inclinação é lido pelo próprio jogo logo adiante, nos dois caminhos. A rotina agora também é recusada, com aviso, se um dia o salto curto não alcançar, e o desvio só é instalado quando há janela (não com `--load_only`);
  - **plano de corte:** numa placa sem o recurso de distância de corte, o tradutor não o pede mais (antes a placa recusaria os programas); fica um aviso no log;
  - **sampler:** a procura de um sampler já conhecido faz uma conta só (antes eram duas: uma para saber se existia e outra para pegar o lugar);
  - `mouse_sensitivity` no `ssn.cfg` aceita de 1 a 256, como as teclas `-` e `=`.
- **Sobras tiradas:** a faixa "MILESTONE 1" do log (agora uma linha simples, "first GPU submit"); o resumo do fim do log dizia "desenhos pulados" mesmo quando o porte desenha (agora diz "vistos"); comentários de antes do teclado novo, da câmera do mouse e da janela; três comentários que tinham ficado separados do código que descrevem.
- **README:** a lista de teclas (estava a antiga), o estado atual (falava da "placa de mentira", de "marco 3 de 6" e de 45 quadros por segundo), a opção `--window=1` (falava da "cor que gira") e as opções do mouse, do plano de corte e da inclinação de teste.
- **Não mudado:** a revisão disse que o commit do W A S D trocou o fim de linha de `gamepad.cpp`; o arquivo já estava assim antes. O repositório mistura os dois tipos de fim de linha em 17 arquivos; normalizar mexeria em todos de uma vez e fica para quando o dono quiser.

### 20/11/2026 — Duas cenas de teste mais adiante no jogo
- O dono pôs saves de pontos mais avançados (11 a 34). Todos abriram no porte e as fotos não mostraram defeito novo.
- `tools\speed.ps1` ganhou `-Scene market` (o mercado à noite, save 34, 59% do jogo) e `-Scene roof` (um telhado ao pôr do sol com a cidade lá embaixo, save 32, 44%). As duas são medidas a partir do segundo 27, em rodadas de 75 s.
- Primeiras medidas: mercado 20,1 ms por quadro (placa 9,8, leitura dos comandos 16,9, quase 9.800 desenhos); telhado 19,8 ms (placa 9,6, leitura 16,8). A cidade dá 13,3 ms. No mercado, perguntar pela memória de cada desenho custa 2,1 ms por quadro, os programas de pixel 3,4 e a gravação dos comandos 2,6.
- Os saves 11 (um vídeo) e 17 (um carregamento) não servem para medir velocidade.

### 20/11/2026 — Mouse direto na câmera e W A S D em oito direções (pedido do dono)
- **Mouse na câmera:** imitando o analógico, o mouse tinha a mesma velocidade máxima dele: mesmo com a sensibilidade em 256, a câmera não girava mais rápido. Agora, como no build antigo, o mouse mexe direto no ângulo da câmera do jogo. A última instrução da atualização da câmera (a gravação de pan e inclinação em `câmera + 0x330`, no `eboot.bin` em 0x14ebce, atualização 1.07) vira um desvio para uma rotina curta do porte, numa página reservada logo depois do executável. A rotina soma o movimento do mouse desde a última atualização, mantém a inclinação dentro dos limites do próprio jogo e faz a gravação original. O analógico continua com o comportamento do jogo.
- O porte confere os bytes do jogo nesse ponto antes de mudar qualquer coisa; se não baterem, o mouse volta a mexer o analógico. Também avisa o jogo de que o jogador está guiando a câmera (sem isso a câmera volta sozinha para trás do personagem) e respeita as opções "Vertical" e "Horizontal" do jogo. Nos menus e nas cenas, o mouse continua no analógico.
- Opções: `mouse_camera=0` desliga; `mouse_camera_speed` (5,12 graus por 100 pontos do mouse, o padrão do build antigo); `-` e `=` ajustam durante o jogo; `mouse_camera_flip_x` / `_flip_y` invertem; `mouse_camera_bound=0` tira o limite de inclinação. Os endereços e o jeito de fazer vêm do estudo da câmera feito para o build antigo; o código é deste projeto.
- **W A S D:** duas teclas juntas empurravam o analógico até o canto do quadrado (um empurrão mais comprido e em outro ângulo: "W+D fica bugando"). Agora cada tecla vai a toda velocidade na sua direção e duas juntas dão os 45 graus entre elas, na borda do círculo.
- Testado pelo dono no cais (save 03): "ta perfeito". O sentido vertical saiu invertido no primeiro teste e foi corrigido.

### 20/11/2026 — Faixas escuras no mar corrigidas (plano de corte do reflexo); teclado igual ao do build antigo
- **O defeito (relato e vídeo do dono, comparado com o build antigo no mesmo cais):** em cima da caixa d'água, o mar mostrava faixas escuras compridas que saíam das estacas e mudavam com qualquer movimento da câmera, "como se a fonte de luz fosse eu".
- **A causa:** para refletir o cais no mar, o jogo desenha uma cena pequena e espelhada (480×270) e liga um plano de corte da placa, a linha da água (`PA_CL_CLIP_CNTL` bit 0, plano em `PA_CL_UCP_0`), para que o que está abaixo da água não entre no reflexo. O porte ignorava esse plano, então as estacas inteiras, até o fundo do mar, entravam no reflexo como barras pretas enormes.
- **A correção:** todo programa de vértice traduzido calcula a distância do ponto ao plano (na posição que o jogo exporta) e a entrega à placa como distância de corte. O plano vai em quatro palavras novas no fim das constantes do desenho (de 232 para 248 bytes); com o plano desligado ficam zeradas e nada é cortado. Os planos 1 a 5 não são levados (anotado no log se aparecerem). `--gpu_clip_plane=0` volta ao defeito.
- **Conferido:** fotos do mar no mesmo ângulo, com e sem a correção (o céu rosa e as árvores refletidos, sem as barras); o dono testou em cima da caixa d'água: "funcionando bonitinho". Camada de validação do Vulkan: 0 mensagens. Teste do pisca-pisca: 1 de 3 rodadas com saltos pequenos (±3 níveis), o mesmo defeito de vez em quando já anotado antes desta mudança.
- **Como chegar ao ângulo nos testes:** `--pad_turn=22 --pad_turn_ms=2700 --pad_tilt=25 --pad_tilt_ms=700` no save 03. O rastreio de desenhos (`--gpu_trace_pass`) mostra agora o controle de saída do vértice e os dois primeiros planos de corte.
- **Teclado:** o mesmo arranjo do build antigo (o `default.ini` do dono): W A S D andar, I J K L câmera, Espaço X, Shift esquerdo bola, C quadrado, F triângulo, Q / E L1 / R1, U / O L3 / R3, Enter (ou Esc) options, setas direcional, numérico 8 / 6 / 2 / 4 botões. O touchpad agora manda um dedo encostado, além do clique: R na metade esquerda, G na direita, Tab no meio (e o Back do controle Xbox). Sem o dedo, o jogo não aceitava o "voltar para a margem" na água.
- **Mouse:** sensibilidade padrão de 16 para 32; `-` e `=` deixam mais lento ou mais rápido durante o jogo (um quarto por toque, como no build antigo), e o valor aparece no log para fixar em `mouse_sensitivity`. O mouse ainda inclina o analógico direito; no build antigo ele mexia direto no ângulo da câmera do jogo.

### 20/11/2026 — Reflexo do mar (relato do dono): primeiras medidas
- Relato: faixas escuras no mar, em cima da caixa d'água do cais, que mudam com qualquer movimento da câmera. Um milímetro de câmera faz o reflexo do céu aparecer ou sumir quase inteiro.
- Nova ajuda de teste `--pad_tilt=N --pad_tilt_ms=M` (e `--pad_tilt_down=0` para cima): inclina a câmera no segundo N. Com `--pad_turn=22 --pad_turn_ms=2700 --pad_tilt=25 --pad_tilt_ms=700`, o save 03 mostra o mar com as faixas.
- O que o quadro faz: o jogo desenha uma segunda cena pequena e espelhada (480×270, em `0x1107980000`), vista de baixo da água. As estacas e as traves do cais aparecem nela como barras pretas, que viram as faixas no mar. Antes disso, um programa de computação monta uma imagem de 512×512 com 10 níveis (`0x10f9522000`): o porte lê e grava os níveis certos (conferido na desmontagem, `image_load_mip` na leitura e `image_store` com o nível do descritor na gravação).
- Com a câmera parada olhando o mar, o brilho da água não pisca (1.224 quadros, nenhum salto). O reflexo só muda quando a câmera se mexe. Falta saber se o jogo de verdade mostra o reflexo assim: a comparação é com o build antigo no mesmo lugar.

### 20/11/2026 — Desenhos um pouco mais baratos, pelas ideias da pesquisa na nuvem
- Pesquisa na nuvem (US$ 2,64): como o shadPS4 e o RPCS3 deixam cada desenho barato. O shadPS4 não é mais barato por desenho que o porte (o jeito de ligar as texturas do porte é melhor que o dele). As sobras apontadas estão no próprio porte: cada textura procurada duas vezes, o sampler fazendo a mesma conta três vezes, o pipeline procurado numa árvore mesmo quando é igual ao do desenho anterior (cerca de 3 em cada 4 desenhos), uma árvore por desenho só para contar desenhos por etapa, uma lista nova criada a cada desenho e leituras repetidas das opções dentro de laços.
- Feito agora (as de risco baixo):
  - o pipeline igual ao do desenho anterior é usado sem procurar (`--gpu_pipeline_memo=0` desliga);
  - a contagem por etapa virou uma lista pelo número da etapa;
  - a lista de texturas do desenho é reaproveitada;
  - o sampler faz a conta uma vez só;
  - a memória curta das texturas cresceu de 1.024 para 8.192 lugares (a cidade usa umas 1.650 texturas por quadro) e a dos samplers de 256 para 1.024;
  - as opções são lidas uma vez fora dos laços.
- Medido com amostras da thread do porte (cidade, 40 s, antes e depois): procurar o pipeline caiu de 0,20 para 0,07 ms por quadro, a contagem por etapa de 0,09 para zero, os samplers de 0,12 para 0,07 e a busca de texturas de 0,29 para 0,23. São uns 0,3 ms por quadro somados. O quadro inteiro não mostrou diferença (13,65 e 13,76 ms): o PC estava em uso ao mesmo tempo e a variação entre rodadas é maior que isso.
- Conferido: teste do pisca-pisca no cais. Passou em 6 rodadas com as mudanças. Em duas séries anteriores, o mesmo build teve de 1 a 2 rodadas com saltos de clarão (+2 a +21 níveis, aos 30-31 s e aos 55 s), que não se repetiram com a mesma configuração. Fica anotado como defeito de vez em quando, a investigar.

### 20/11/2026 — FPS no título da janela; espera parcial pela placa conferida e descartada
- **FPS no título:** o título da janela agora mostra os quadros por segundo do jogo logo depois do nome ("Second Son Native — 78 FPS — ..."), contados pelas trocas de imagem do jogo e atualizados a cada meio segundo. Pedido do dono, que quer ver o FPS jogando. Um contador desenhado num canto da imagem, no estilo do da Steam, fica para o fim do projeto.
- **Amostragem da thread do porte na cidade** (`--cpu_samples=1000`, 40 s): as maiores partes próprias foram o código do jogo (2,5 ms por quadro), o driver da placa (1,5 ms), as perguntas ao Windows sobre memória escrita (1,1 ms), a procura das partes da memória que cada desenho usa (`TouchFrom`, 1,0 ms) e a escolha dos programas de pixel (0,6 ms). Por pilha: 0,4 ms por quadro esperando a placa terminar tudo, quando uma página que o jogo escreveu cai num buffer que um lote a caminho também escreve (de 7 a 13 vezes a cada 50 quadros), e 0,3 ms esperando a olhada na memória inteira que corre no ajudante.
- **Pular a procura de memória de um desenho com os mesmos 16 registros de outro do mesmo lote:** testado (cidade, 2 rodadas de cada, com o dono usando o PC ao mesmo tempo). Pula 29% das procuras (2.850 de 9.900 por quadro), mas são justamente as mais baratas: cada pedaço já era pulado por uma memória que existia. O tempo de "perguntar pela memória" ficou em 1,1 ms com e sem a mudança, e o quadro variou de 13,6 a 15,7 ms entre rodadas iguais. Desfeito.
- `tools\speed.ps1` abre a janela no monitor 2 por padrão (`-Display`), a pedido do dono.
- **Esperar só o lote que escreve aquela página, não todos:** testado (cidade, 2 rodadas de cada). Em todas as esperas o lote que escreve a página era o último enviado (por exemplo, 205 de 205 lotes), então não sobra nada para pular: quadro de 13,62 e 13,70 ms com a mudança, contra 13,64 e 13,76 sem. Desfeito.

### 20/11/2026 — Alarme nas gavetas da memória: engavetado; engasgo ao virar a câmera conferido
- A contagem ganhou uma segunda medida (com `--gpu_track_census=1`): das perguntas ao Windows sobre as partes que os programas de cada lote apontam, quantas são só sobre gavetas paradas há 300 quadros ou mais (o alarme não as faria) e quanto custam.
- Medido: cidade virando a câmera, 0,56 ms por quadro nessas perguntas, das quais 0,22 ms só sobre gavetas paradas e 0,34 ms em perguntas mistas (83% das gavetas perguntadas estavam paradas); túnel com combate, 0,38 ms, 0,15 e 0,23. O alarme tiraria de 0,3 a 0,45 ms por quadro na cidade (uns 3%) e nada que encurte o quadro no túnel, onde o limite é a placa (9,9 ms contra 9,3 do leitor).
- Decisão: a contagem passou, mas o ganho medido é pequeno demais para a mudança mais arriscada do plano. Fica engavetado (`docs/rastreio-por-protecao.md`, seção do resultado); as medidas continuam no porte.
- Engasgo ao virar a câmera: 5 rodadas da cena de virada, de 0 a 2 quadros acima de 25 ms por rodada (o pior de 28 ms, fora um de 54 ms sem nada novo, já descrito). Quadro médio de 12,2 a 12,7 ms.

### 20/11/2026 — Testes de velocidade mais curtos (`tools\speed.ps1`)
- Para onde iam os ~40 s antes de cada teste medir (caches prontos): 3 s abrindo, 10 s do vídeo de abertura do jogo (308 imagens, sempre inteiro: apertar botões não o pula), 4 s no menu e na carga do save, e a cena estável perto do segundo 20 (na cidade, 13,3 ms por quadro já no segundo 20). O resto era espera à toa.
- Nova ferramenta `tools\speed.ps1`, que junta os scripts de teste de velocidade que viviam fora do projeto. Tem três cenas prontas (cidade parada, cidade virando a câmera, túnel com combate), alterna uma opção (A/B) e resume cada rodada. A cidade passa a ser medida a partir do segundo 23 a 25, e uma rodada leva de 70 a 85 s em vez de 90 a 120.
- Achado no caminho: andar (`--pad_walk`) já vira a câmera devagar o tempo todo, e isso esconde o engasgo da primeira olhada, que se espalha por muitos quadros. A cena de virada fica parada e só gira.
- Primeiras rodadas da cena de virada (duas): quadro médio de 12,3 a 12,7 ms. Uma rodada não teve nenhum quadro acima de 25 ms e a outra teve um de 54 ms. Esse quadro não tinha nada novo (nem programa, nem textura): tudo nele ficou umas 4 vezes mais lento por igual, o que parece a thread do porte perdendo o processador por um instante, não o trabalho da primeira olhada.

### 20/11/2026 — Contagem para o alarme nas gavetas da memória: passou
- Nova opção de medida `--gpu_track_census=1`: a cada relatório do ritmo, conta por quadro quantas gavetas de 256 KB da memória do jogo chegam a 300 (e 60) quadros sem ser escritas, e quantas dessas voltam a ser escritas. É o primeiro passo (M2) do plano em `docs/rastreio-por-protecao.md`: trocar as perguntas ao Windows sobre memória escrita por um alarme nas gavetas paradas só vale se elas acordarem pouco.
- Medido (240 Hz, depois do segundo 40): cidade andando e virando a câmera, 0,42 gavetas por quadro chegam aos 300 quadros e 0,35 acordam (soma 0,77; pico 4,6); túnel com combate, 0,05 e 0,02. A regra do plano era seguir com umas 5 ou menos e parar com 25 ou mais: segue. Com 60 quadros a conta quase não muda.
- Ainda falta, antes de construir: medir quanto do tempo das perguntas de cada lote cai em gavetas paradas (o ganho real) e conferir as pilhas que o próprio jogo monta.

### 20/11/2026 — Engasgo ao virar a câmera: as traduções guardadas lidas antes, na abertura
- O que pesava: cada programa de vértice ou de pixel que a câmera vê pela primeira vez tinha a tradução lida do disco na hora do desenho, um arquivo por programa, numa pasta com as traduções de todas as versões do tradutor (152.548 arquivos, 9,6 GB). Medido com os arquivos fora da memória do Windows (a primeira partida depois de ligar o PC): 30 a 96 leituras num quadro, uns 0,3 ms cada, até 29 ms de um quadro de 53 ms.
- Agora cada versão do tradutor tem uma lista das traduções que usou (`translations\used_<versão>.txt`, escrita por um ajudante no fim de cada quadro, nunca no meio). Na abertura, um ajudante lê para a memória as traduções da lista enquanto o jogo carrega (2.450 traduções, 158 MB, em 170 ms com os arquivos já na memória do Windows). O desenho que precisa de uma a tira da memória; a que ainda não foi lida vem do disco como antes. Cada uma é entregue uma vez e sai da memória (o programa fica com ela). `--gpu_translation_preload=0` volta ao jeito antigo.
- Medido virando a câmera (cidade, save 10, rodadas alternadas, arquivos já na memória do Windows por causa das rodadas anteriores): leitura de traduções nos quadros lentos, somada, 33 e 35 ms com a leitura antecipada contra 99 a 126 ms sem; nos quadros lentos das viradas, 1,4 a 3,4 ms por quadro contra 5,2 a 6,9 ms. Os engasgos das viradas estão agora em 25 a 33 ms (eram 60 a 88 ms no começo da noite, antes dos blocos de memória das texturas). Fotos com e sem a mudança diferem tanto quanto duas rodadas iguais.
- O que sobra nesses quadros é o trabalho dos desenhos novos em si: escolher os programas de pixel (7 a 9 ms, com variantes e lugares de textura) e de vértice (2 a 5 ms).

### 20/11/2026 — Menos engasgo ao virar a câmera: memória das texturas novas tirada de blocos grandes
- O que pesava: na primeira vez que a câmera olha para um lado, chegam de 24 a 64 texturas novas num quadro. Para cada uma o porte pedia ao driver um pedaço próprio de memória da placa (uma chamada que vai ao kernel do Windows), a uns 0,1 ms cada: até 5,6 ms num quadro de 34 ms.
- Agora as imagens das texturas tiram a memória de blocos de 256 MB guardados para elas. Cada bloco é cortado no alinhamento que a imagem pede, e um pedaço devolvido (quando a textura sai por não ser usada) se junta ao espaço livre vizinho. Uma imagem acima de 64 MB, ou uma que não ache lugar, ganha memória própria como antes (no máximo 16 blocos, 4 GB). Só imagens de arrumação ótima ficam nos blocos. `--gpu_texture_blocks=0` volta ao jeito antigo.
- Novas medidas por quadro nas linhas dos engasgos (com `--gpu_times=1`): as partes do porte e o tempo próprio do jogo, e as texturas por caminho (novas na placa e quanto custou fazer as imagens, novas no processador, enviadas de novo, terminadas pelos ajudantes, e as limpezas de texturas paradas, que antes não eram contadas).
- Medido virando a câmera (cidade, save 10, 0,6 s a cada 4 s, 120 s, rodadas alternadas): fazer as imagens das texturas custou 286 e 271 ms na rodada inteira sem os blocos, 9,8 e 8,6 ms com eles (cerca de 30 vezes menos); quadros acima de 25 ms depois do segundo 39: 10 e 12 sem, 10 e 3 com. Os engasgos que sobram, de uns 29 ms, vêm quase todos dos programas de vértice e das variantes de pixel tirados das traduções guardadas: é o próximo passo.
- Conferido: camada de validação do Vulkan com a câmera virando, 0 mensagens (3 blocos feitos, 768 MB); fotos do segundo 60 com e sem os blocos diferem tanto quanto duas rodadas iguais (a câmera está em movimento), sem textura errada à vista; teste do pisca-pisca no cais: PASS nas 3 rodadas (0 quedas de brilho).

### 20/11/2026 — Teste com a câmera virando: os engasgos aparecem na primeira vez que a câmera vê um lado novo
- Relato do dono: ao virar a câmera, mesmo um pouco, o jogo engasga e depois volta.
- Duas ajudas de teste novas: `--pad_turn_every=N` repete a virada de `--pad_turn` a cada N segundos (por `--pad_turn_ms`), e `--gpu_hitch_ms=N` escolhe a partir de quantos ms um quadro entra no log com o que gastou o tempo (antes fixo em 50). A linha agora diz também o tempo achando páginas escritas, os lotes e os desenhos.
- Medido na cidade (save 10, 240 Hz, virando 0,6 s a cada 4 s desde o segundo 40, caches quentes): o tempo do quadro varia de 11,7 a 15 ms conforme o lado para onde a câmera olha, e nenhum quadro passa de 25 ms depois que cada lado já foi visto uma vez. Os engasgos são da primeira vez: 3 quadros de 38, 60 e 43 ms no segundo 48,5. No de 60 ms: 16 ms mandando texturas novas e 130 programas tirados do cache guardado; nos 50 quadros em volta, a escolha dos programas de pixel subiu de 1,4 para 4,3 ms (lugares de textura de 0,5 para 2,2 ms) e o processo teve 214 faltas de página por quadro, contra 5.

### 20/11/2026 — Duas ideias para o lado do processador, conferidas e descartadas
- **Pipelines compartilhados por mistura de cores dinâmica:** na cidade são umas 1.120 trocas de pipeline por quadro. O log do porte já diz o motivo de cada uma: 962 porque os dois programas mudaram (outro material), 115 só o de pixel, 13 só o de vértice, 4 os formatos, 25 outros, e **nenhuma** só por mistura de cores ou máscara de escrita. Tornar a mistura dinâmica não tiraria troca nenhuma; não foi feito.
- **A olhada na memória inteira em pedaços, em vários núcleos:** é ela que fez a tentativa da thread própria de 19/11 perder (a leitura dos comandos passava a esperá-la). Dividida em 8 pedaços pedidos ao mesmo tempo, levou 2,3 ms no ajudante, contra 2,1 ms num pedaço só (cidade, duas rodadas de cada; o tempo foi medido no próprio ajudante). O Windows responde essas perguntas uma de cada vez, mesmo vindas de vários núcleos. Desfeita. A thread própria continua sem caminho por aqui.
- **Programas de computação do próprio porte entre os desenhos:** o rastreio contou umas 1.300 rodadas de computação e 213 trocas entre desenho e computação por quadro na cidade, contra umas 600 rodadas pedidas pelo jogo. Uma contagem temporária no porte mostrou que as dele são poucas: 24 expansões de quadriláteros e 19 a 22 devoluções de memória por quadro (nenhuma preparação de textura com a cidade carregada), e 60 trocas entre desenho e computação no que o porte grava. O resto vem de dentro do driver. Nada a cortar aqui; a contagem foi retirada.

### 20/11/2026 — O que o driver faz com cada programa de computação (opção de medida nova)
- Opção nova `--gpu_pipeline_stats=1` (desligada por padrão): o porte pede ao driver, pela extensão `VK_KHR_pipeline_executable_properties`, o que a versão compilada de cada programa de computação usa, e escreve no log (linha "compute program ..., compiled part 0: Register Count ...; Shared Memory Size ..."). É o número que decide quantos grupos de threads a placa roda ao mesmo tempo. Com a opção desligada nada muda.
- Tempo de cada programa no túnel com combate (save 06, `--gpu_program_times=1`, cada um medido sozinho): a iluminação (CE1675E0) leva 2,76 ms dos 4,17 ms de computação por quadro. As "640 rodadas pequenas" do começo do quadro são quase todas um programa só (5B1E2375): 493 por quadro, 0,4 microssegundo cada, uns 0,22 ms no total; não são o problema.
- O que o driver diz da iluminação: 80 registradores por thread e 20 a 22 KB de memória compartilhada, em grupos de 256 threads. Na RTX 4060 isso cabe 3 grupos por vez em cada unidade (metade do máximo de threads). Para caber um quarto grupo precisaria de até 64 registradores, e o Vulkan não tem como pedir isso ao driver da NVIDIA. A tradução em si não tem o padrão lento comum (registradores em listas que vão para a memória lenta): são variáveis simples, 8 laços e 3 barreiras.
- No resto dos programas de computação, a maioria usa de 40 a 72 registradores; 27 compilações chegam a 255.

### 20/11/2026 — Perfilador da placa (Nsight GPU Trace) na cidade, e uma tentativa sem ganho
- Primeiro rastreio da placa com o Nsight Graphics 2026.4 pela linha de comando (save 10, começa aos 150 s, meio segundo, 28 quadros; o relógio da placa fica preso no básico durante o rastreio, por isso o quadro dá 17,5 ms ali, contra 9,0 ms de placa no uso normal). Cuidados que valeram: não passar `--platform` (o Qt do Nsight entende como opção dele e abre uma janela de erro), e esperar uns 5 minutos de tela preta na primeira preparação dos efeitos, porque o Nsight desliga o cache do driver.
- O que a placa faz num quadro da cidade, em média: desenhos 6,4 ms, programas de computação 5,4 ms, cópias 0,7 ms (relógio básico). As unidades de shader ficam 33% ocupadas e a memória 13%: a placa não está no limite de força. O que aparece é espera: 29% do quadro com a placa parada em ordens de "esperar tudo terminar", umas 377 dessas paradas por quadro e 213 trocas entre o modo de desenho e o de computação.
- O log do porte conta 175 trocas de formato de imagem por quadro (de "desenhada" para "lida" e de volta), cada uma com a sua barreira completa. Tentei mandar as trocas seguidas numa barreira só (no começo de cada conjunto de imagens desenhadas, nas texturas de um desenho e nas de um programa de computação): as barreiras caíram de 175 para 150 por quadro, e o tempo ficou igual (13,28 e 13,23 ms sem, 13,32 e 13,27 ms com; placa 9,0 ms nos dois). A mudança foi desfeita. A maioria das trocas não vem em sequência.
- A conta que explica: na cidade a placa trabalha 9,0 ms por quadro e a leitura dos comandos do jogo leva 10,3 ms. Quem segura a cidade é o lado do processador; menos paradas na placa só ajudam onde a placa é o limite, que é o túnel com combate (save 06: placa 10,0 ms, leitura 8,7 ms).
- Rastreio do túnel com combate (save 06, ataques a cada 3 s, começo aos 150 s): ali a placa fica ocupada 88% do tempo, as unidades de shader 44%, e 32% do quadro com a placa parada em barreiras (umas 334 paradas e 177 trocas entre desenho e computação por quadro). Desenhos 7,1 ms, umas 680 rodadas de computação 6,3 ms, cópias 0,7 ms (relógio básico).
- A mesma junção das trocas de formato, refeita e medida no túnel em rodadas alternadas: barreiras de 173 para 146 por quadro; quadro 12,39 e 12,37 ms sem, 12,31 e 12,34 ms com (placa 10,39 e 10,35 contra 10,31 e 10,32 ms; a primeira rodada sem a mudança saiu 13,30 ms, aquecimento, e ficou de fora). Diferença de 0,05 ms, dentro da variação entre rodadas iguais. Desfeita de novo: tirar 27 de 334 paradas não encurta o trabalho da placa.
- O tempo por programa do perfilador (`--architecture Ada --real-time-shader-profiler`) não veio nas tabelas que o servidor local lê, em duas tentativas. Para isso continua valendo a medida do próprio porte (`--gpu_program_times=1`).
- As tabelas exportadas do rastreio (`out\nsight\city\BASE\*.xls`) só trazem o resumo; as linhas por passo saem do servidor local que vem com o Nsight (`ngfx-mcp.exe`, só escuta no próprio PC), que abre o arquivo `.ngfx-gputrace` e responde perguntas sobre ele. O tempo por programa de shader precisa do modo de amostragem do perfilador (`--real-time-shader-profiler`), que este rastreio não usou.

### 20/11/2026 — Rodada longa com as mudanças da madrugada: estável
- Com as texturas preparadas pela placa e as minúsculas na hora (agora padrão) e a chave nova das traduções, 10 minutos andando pela cidade (save 10, `--pad_walk=40`), uma foto por minuto e a memória da placa lida pelo `nvidia-smi` a cada 30 s:
  - 2.996 a 2.998 quadros por minuto do minuto 1 ao 9 (60 por segundo o tempo todo), nenhum quadro lento;
  - memória da placa (total, com o resto do sistema): 0,8 GB antes de abrir, 6,0 a 6,8 GB enquanto partes novas da cidade carregavam, parada em 6,8 a 6,86 GB do minuto 2 ao 10, e 0,8 GB de novo ao fechar (as rodadas longas de 19/11 pararam em 6,7 GB);
  - 4.810 lugares de textura em uso de 8.191 no fim; nenhum aviso novo (só os conhecidos da abertura e de 4 texturas que o porte lê como zero);
  - as fotos mostram a cidade certa.
- O mesmo no túnel com combate (save 06, ataques a cada 3 s, 10 minutos): 2.997 a 2.998 quadros por minuto do minuto 1 ao 9, nenhum quadro lento, memória da placa parada em 6,76 GB do minuto 2 ao fim (em 19/11 eram 6,44 a 6,49 GB; a diferença deve vir das texturas que a placa prepara agora, e não cresce com o tempo). Validação do Vulkan no túnel com combate (90 s): 0 mensagens. As fotos mostram o combate certo.

### 20/11/2026 — Medidas de velocidade: túnel com combate e o programa de iluminação otimizado por fora
- Túnel com combate (save 06, ataques a cada 3 s, sem a trava de 60): 12,2 ms por quadro (82 por segundo); aqui a placa é o limite (10,0 ms, contra 8,7 ms da leitura dos comandos). O que mais pesa na placa é o programa de iluminação (2,45 ms num disparo só), depois os cerca de 640 disparos pequenos do começo do quadro (1,7 ms) e os materiais (1,5 ms). Na cidade é o contrário: 13,3 ms, a leitura dos comandos (10,3) acima da placa (9,0).
- Teste: o programa de iluminação da cidade passado pelo otimizador oficial do SPIR-V (`spirv-opt -O`, o código cai de 282 para 191 KB e passa no `spirv-val`), usado no lugar da tradução com a opção nova de teste `--gpu_spirv_override=1`. Tempo na placa: 1,97 ms com e sem (duas rodadas de cada). O compilador do driver já faz essas otimizações; limpar o código traduzido de forma genérica não é caminho. Para ir além, falta ver no perfilador da placa (Nsight) o que segura esse programa.

### 20/11/2026 — Texturas minúsculas preparadas na hora (as últimas esperas por textura ao andar)
- Depois que a placa passou a preparar as texturas novas, ainda sobravam umas 90 a 110 esperas por textura num passeio de 150 s pela cidade. Um registro temporário mostrou quais eram: 78 de 85 eram texturas de 1x1 pixel (enchimentos do jogo, quase todas do tipo unidimensional, que o caminho da placa não aceita), mandadas para a fila dos ajudantes; o desenho esperava um quadro por elas.
- Agora uma textura nova de até 64x64 elementos é posta em ordem na hora, pelo mesmo caminho que já servia às primeiras 32 texturas novas de cada quadro.
- Medido no mesmo passeio (save 10, `--pad_walk=40`, 150 s): esperas por textura 111 sem a mudança e 1 com ela; somando programas, texturas e pipelines, 14 desenhos esperaram no passeio inteiro. Os quadros lentos são os mesmos nas duas rodadas (4, na carga da cena); a imagem sai igual.
- `--gpu_tiny_textures_here=0` volta ao que era.
- Tentado e desfeito na mesma madrugada, sem ganho medido: pular a varredura dos 16 registradores de um desenho quando o mesmo bloco já passou no lote (29% dos desenhos, mas o tempo do quadro não mudou).
- Também tentado e desfeito (manhã de 20/11): mandar à placa só o trecho das constantes de cada desenho que mudou desde o anterior. Os bytes mandados caíram de 1,16 MB para 0,35 MB por quadro, e o tempo do quadro ficou igual (13,56 e 13,50 ms contra 13,58 e 13,51 ms). O custo do driver ao gravar os desenhos não está no tamanho das constantes.

### 20/11/2026 — Build novo não joga mais fora as traduções guardadas (menos objetos sumindo depois de atualizar)
- O que acontecia: as traduções dos programas de vértice e de pixel guardadas entre partidas tinham no nome o tamanho e a data do `ssn.exe`. Qualquer build novo, mesmo sem mexer no tradutor, refazia todas. Na primeira partida depois de cada atualização, os desenhos esperavam pelos programas e os objetos sumiam e apareciam ao andar.
- Medido andando pela cidade (save 10, `--pad_walk=40`, 150 s), logo depois de um build sem mudança no tradutor: 9.229 desenhos esperaram por programa (5.782 de vértice, 3.447 de pixel); na segunda partida do mesmo build, 5.
- A mudança: a compilação calcula um resumo (SHA-256) dos arquivos do tradutor (`gcn_spirv.cpp`, `gcn_spirv.h`, `gcn_opcodes.h`, `spirv.cpp`, `spirv.h`; `tools\translator_stamp.cmake`), e é esse resumo que entra no nome das traduções guardadas, junto com a chave do fluxo estruturado. O log diz qual é, na linha "translations kept between runs belong to the translator's source ...".
- Provado: (1) com um comentário a mais no tradutor o resumo mudou, e voltou ao mesmo valor quando o comentário saiu; (2) depois de um build com uma mudança fora do tradutor, o mesmo passeio teve 11 desenhos esperando por programa (9 de vértice, 2 de pixel), contra 9.229 antes desta mudança. Os pipelines já eram guardados pelo conteúdo e continuam igual (2 esperas na primeira partida).
- Mudou o tradutor, as traduções são refeitas uma vez, como devem. `--gpu_cache_by_build=1` volta ao jeito antigo.
- Também medido nesta noite e anotado para não repetir: um atalho que reaproveita a escolha do programa de pixel quando o desenho repete o estado do anterior (52% dos desenhos) não mudou o tempo do quadro (13,66 contra 13,63 ms) e foi desfeito; a leitura dos comandos numa thread própria já tinha sido tentada em 19/11 sem ganho.

### 20/11/2026 — Esquina com chuva comparada com a foto do PS4: o tom bate
- A foto 2 que o dono mandou em 18/11 (`local\refs\feedback-2026-11-18\2.webp`) é de um vídeo do PS4 na mesma esquina, com a câmera um pouco mais à frente na rua. É uma régua melhor que as fotos do build antigo, que não é o PS4 e cujas fotos dessa esquina são de outra câmera.
- Média de cor por região (vermelho/verde/azul), PS4 / porte de hoje (save 10, aos 235 s, com as correções da semana):
  - parede bege do prédio da esquina: 88/85/72, 86/81/72 (a exposição é a mesma);
  - céu acima dos prédios: 178/181/180, 195/196/201 (uns 10% mais claro no porte);
  - asfalto perto da câmera: 48/51/52, 40/40/42 (uns 20% mais escuro e menos azulado no porte);
  - asfalto mais longe: 54/55/57, 70/68/70.
- A olho, as duas têm o mesmo aspecto: névoa cinza, prédios lavados ao fundo, asfalto escuro com brilho de molhado. As diferenças que sobram são pequenas e podem vir da câmera, do momento da chuva e da compressão do vídeo. Nada mudado no porte.

### 20/11/2026 — Texturas novas desembaralhadas pela placa, agora ligado por padrão (menos objetos atrasados)
- O que é: ao andar para uma área nova, alguns objetos apareciam 1 a 3 quadros depois, porque o desenho esperava o processador pôr em ordem de linhas as texturas que o jogo acabou de carregar. A opção de 19/11 que faz isso na própria placa, no mesmo lote do desenho, sem espera, passa a vir ligada.
- Medido andando pela cidade (save 10, `--pad_walk=40`, 150 s, com o cache já pronto, as duas rodadas uma depois da outra): desenhos que esperaram por textura, 1.581 sem a opção e 89 com ela (94% a menos); as esperas por programa e por pipeline também ficaram perto de zero (2, 1 e 21, contra 50, 7 e 140). Uma rodada anterior com o cache ainda frio foi descartada da comparação.
- Conferido com a opção ligada: validação do Vulkan com 0 mensagens (cidade, andando, 90 s); teste do pisca-pisca `PASS` nas 3 rodadas (0 quedas de brilho); nas fotos do passeio as texturas saem certas; na enfermaria parada, com e sem a opção no mesmo segundo, só o personagem difere (a pose muda de rodada para rodada, como entre duas rodadas sem a opção).
- `--gpu_card_textures=0` volta ao caminho antigo.

### 20/11/2026 — Censo dos programas do jogo inteiro: o que o tradutor ainda recusa
- Rodado `--scan_packs=1 --scan_translate=1` (os 1.621 pacotes de shaders do jogo, 30 s): de 8.049 programas de computação, 1.986 de pixel e 339 de vértice, só 5 são recusados.
- Os 4 de computação (`AA2BB7C0`, `3CB121FC`, `5C5DF01A`, `0F8A8FED`) usam uma forma de instrução das placas AMD mais novas (operando `0xF9`, a palavra de controle vem logo depois e o tradutor a lê como instrução inexistente). O PS4 comum não tem essa forma; o mais provável é que sejam versões para o PS4 Pro, que o porte não roda. Nada a fazer.
- O de pixel (`A55DAC75`) é de verdade: mede a luminância de cada pixel, e os muito claros vão para uma lista (contador na memória global da placa, `ds_append`, e duas gravações num buffer), o jeito clássico de fazer os brilhos redondos do desfoque das cenas de cinema. Para aceitá-lo, o porte precisa tratar um desenho que grava na memória do jogo (hoje só programas de computação gravam). Nenhuma rodada registrou esse programa em uso até agora (só os censos), então a mudança fica parada até haver uma cena de teste onde ele apareça; testado e desfeito: liberar só o contador não basta, a tradução para na gravação do buffer.
- Na esquina com chuva (save 10): 912 programas de vértice e 957 de pixel traduzidos, nenhum recusado, nenhum desenho nem disparo deixado de fora.

### 20/11/2026 — Enfermaria: as caixas claras demais eram o defeito das partículas, já corrigido
- Em 19/11 as caixas de papelão à direita da enfermaria saíam quase brancas no porte e laranja no build antigo (2,5 a 9 vezes mais luz por canal), sem causa achada.
- Conferido hoje no save 01, aos 95 s, contra a foto sem DLSS que o teste do build antigo tirou no mesmo momento (`WIP\scripts\bench-shots\20261118-170202-01-enfermaria-akomish-semdlss-r1-jogo.png` na pasta do build antigo), média de cor por região (vermelho/verde/azul), build antigo / porte:
  - caixas do meio: 172/96/45, 185/106/49;
  - caixas de baixo: 137/88/50, 153/99/56;
  - lençol: 83/63/71, 84/64/72; painel de raio X: 225/226/228, 225/226/228; chão: 32/17/8, 33/17/8;
  - imagem inteira: 53/39/32, 53/39/31.
- Num quadriculado de diferenças, só 4,6% dos pixels diferem mais que 24 (de 255), quase todos no personagem, que está em outra pose. Na borda direita o porte sai de 8% a 17% mais claro.
- A prova de quem corrigiu: com `--gpu_flat_parameters=0` (a correção das partículas de 19/11 desligada) as caixas voltam a sair quase brancas (caixas do meio 218/173/126) e 11,3% dos pixels diferem. Era uma partícula lendo o registro e a figura de outra (o mesmo defeito dos discos brancos da chuva), desenhada sobre as caixas.
- Também olhado hoje: o céu e o asfalto da esquina com chuva não têm foto do build antigo da mesma câmera (a foto guardada com o save 10 é de outro lugar, porque o jogo volta ao último ponto de salvamento). Medido no programa de iluminação: a lisura do chão molhado sai certa (poças e paredes escorridas bem lisas) e a razão de luz que ajusta o reflexo de cada caixa de reflexo fica em 0,71 no asfalto; o formato dos mapas de reflexo é o mesmo do build antigo. A comparação do céu e do asfalto fica para quando houver uma foto do build antigo do mesmo ponto.

### 20/11/2026 — Os pontinhos brancos na roupa, na chuva, vinham da ferramenta de fotos, não do jogo
- Nas fotos de teste da esquina com chuva (save 10) apareciam dezenas de pontinhos brancos sobre o capuz, os ombros e os braços do Delsin, sempre nos mesmos lugares. Não estão no build antigo.
- Caçada: tirar etapas do quadro uma a uma apontou a penúltima etapa (o programa de pixel `0x10edadfe00`, que aplica uma distorção à imagem final), mas nenhuma imagem que o porte grava por dentro tinha os pontos: nem a imagem final, nem a cópia reduzida que vai para a janela (opção nova `--gpu_save_window=1`), nem o canal de transparência (opção nova `--gpu_save_alpha=1`, tudo 255). Com 120 quadros seguidos gravados por dentro e uma foto da janela no meio deles, o quadro igual à foto (diferença média 0,01) tem cor 13/11/12 exatamente onde a foto tem os pontos.
- Causa: `tools\shots.ps1` pedia a foto à janela numa imagem do GDI+ (`Graphics.GetHdc`), que usa uma cor como marca de "ninguém desenhou aqui"; todo pixel da janela que saísse exatamente com essa cor (um cinza quase preto, comum na roupa escura) voltava como preto transparente, e o visualizador mostra transparência como branco. Tirar a etapa da distorção mudava as cores um pouco e por isso os pontos sumiam.
- Correção: a ferramenta agora pede a foto numa imagem simples do Windows (DIB de 32 bits) e grava o PNG sem transparência. Prova: na mesma esquina, aos 50 e 60 s, 0 pixels transparentes e 0 pixels pretos em volta do personagem (antes: 30 a 66 transparentes por foto).
- Consequência: as fotos de teste antigas da chuva e do túnel têm esses pontos falsos; o que o dono vê jogando nunca teve. A queixa dele dos pingos de chuva claros demais continua aberta e precisa do olho dele.

### 20/11/2026 — Cais conferido contra o build antigo depois das correções dos níveis: o piso na sombra bate
- O piso do cais na sombra estava anotado desde 18/11 a 67% do brilho do build antigo, sem causa. Era o mesmo defeito corrigido em 19/11: a madeira é áspera, lê o mapa de reflexo num nível borrado, e esse nível vinha preto.
- Medido no save 03, aos 95 s, contra a foto sem DLSS do build antigo (`local\captures\legacy-semdlss-03.png`), média de cor por região (vermelho/verde/azul, 0 a 255), build antigo / porte antes / porte depois:
  - piso à esquerda: 29/26/22, 18/19/15, 29/27/23;
  - piso à direita: 33/30/27, 24/23/21, 34/30/27;
  - tanque grande: 75/36/30, 74/35/29, 75/36/30;
  - guindaste: 96/60/27, 94/58/24, 97/61/28;
  - imagem inteira: 88/74/63, 84/71/61, 88/74/64.
- O que ainda difere um pouco é o céu (198/171/157 no build antigo, 191/169/155 no porte), com as nuvens em outra posição nas duas fotos.

### 20/11/2026 — Auditoria dos níveis de todas as texturas da esquina com chuva (nenhum outro erro de disposição)
- Para não depender de achar caso a caso, a auditoria `--gpu_dump_textures=N` passou a ler de volta também os cubos e as pilhas de camadas (a última camada, a que mais se desloca quando o número de camadas guardadas está errado), e a linha do log passou a dizer o tipo da textura.
- Resultado no save 10, com as duas correções de 19/11 ligadas: 1.292 texturas lidas de volta. Nos formatos BC1 (305), BC4 (540), BC5 (249), BC6H (46 comuns e 2 cubos) e RGBA de 8 bits (2), nenhuma tem nível longe do anterior reduzido. Só aparecem distâncias altas em texturas BC3 (19 de 143 comuns e 2 de 3 pilhas), o formato com transparência: nelas o desenho costuma estar na transparência, que a ferramenta não compara (a cor do nível maior é lisa e a dos menores já vem recortada), então não é sinal de bytes fora do lugar.
- Pistas descartadas no mesmo dia, para não repetir: os desenhos que o porte conta como "não desenham nada" são só a preparação da profundidade para leitura (controle 0x60), sem limpeza nem cópia escondida; na chuva o sol está desligado (as máscaras de sombra do sol não são desenhadas, e a profundidade de 1024x1024 daquele quadro é outro mapa); o cubo pequeno de luz ambiente lê as três cores separadas (na enfermaria vem quase cinza por dado do jogo); as fotos da enfermaria e do cais não mudam de forma visível com as correções dos níveis (as caixas claras da enfermaria continuam abertas).

### 19/11/2026 — O mesmo acerto nas pilhas de camadas (texturas de partículas)
- O que é: a correção dos mapas cúbicos (entrada abaixo) vale para toda textura "arredondada" com camadas. As pilhas de camadas com níveis menores e número de camadas que não é potência de dois também guardam, em todos os níveis, o número arredondado para cima (16 para uma pilha de 10), e o porte contava o número simples: todos os níveis depois do primeiro eram lidos do lugar errado.
- Quais: no save 10 são quatro pilhas no formato das partículas (BC3), de 128x128 (duas), 256x256 e 512x512. O porte agora avisa no log quando encontra uma textura desse tipo (linha "padded texture with levels...", só nas rodadas de teste em que as texturas passam pela CPU).
- A prova, com a leitura de volta dos níveis da pilha de 512x512 (10 camadas, 7 níveis): antes, o segundo nível saía com lixo (distância de 37 a 255 para o primeiro reduzido) e todos os seguintes pretos; depois, nas camadas com desenho na cor, distância de 2 a 10 em todos os níveis (nas outras a forma está na transparência, que a ferramenta não compara).
- Nas fotos de teste (esquina com chuva e túnel, mesmo segundo, com e sem a correção) não há diferença acima do ruído entre duas rodadas iguais: essas texturas aparecem em efeitos vistos de longe, que não estavam em cena. O ganho visível fica por conferir jogando (fumaça, faíscas e chuva à distância).
- `--gpu_stack_pad=0` volta ao que era.
- Conferências: save 06, 685 de 685 programas de vértice batem com o interpretador; 162 de computação comparados, 32 diferem só em valores que dependem de arredondamento e 1 sem conclusão; save 10, 904 de 904 e 101 comparados com 21 só de arredondamento; nenhum número absurdo; validação do Vulkan com 0 mensagens; 3.009 módulos aprovados no `spirv-val`; teste do pisca-pisca `PASS` nas 3 rodadas (rodado ao lado da área de trabalho remota).

### 19/11/2026 — Níveis menores dos mapas cúbicos lidos do lugar errado (céu estourado, névoa lavada, véu cinza na roupa)
- O que o dono apontou: céu branco sem as nuvens do build antigo, névoa e prédios lavados, pingos da chuva claros demais. Durante os testes ele mesmo notou, no túnel, a calça e os braços do personagem cinza-claros antes e certos depois ("bem melhor no teste de agora").
- O caminho até a causa (tudo medido no save 10, a esquina com chuva):
  - o programa do céu está certo: o céu bruto tem nuvens com contraste (de 0,15 a 1,0);
  - a cor dos materiais está certa (o buffer guarda sRGB e o programa de iluminação desfaz a curva uma vez só);
  - a luz ambiente está certa: vem de sondas de luz lidas pelos programas de vértice, e a conta do interpretador na CPU bate com o que a placa grava;
  - o que estava errado era o reflexo das superfícies ásperas: o asfalto molhado refletia cerca de 0,4% da luz do céu. Com o chão (quase metade da tela) escuro demais, a exposição automática do jogo subia e estourava o céu, a névoa e os pingos.
- A causa: o jogo lê os mapas cúbicos de reflexo num nível mais borrado quanto mais áspera a superfície (nível = 5 x (1 - brilho)). Nas texturas cúbicas "arredondadas", o PS4 guarda um número de faces arredondado para cima até uma potência de dois em TODOS os níveis, o primeiro também (8 faces para um cubo, 2.048 para o conjunto de 256 cubos de reflexo da cidade). O porte só contava essa sobra a partir do segundo nível: todos os níveis depois do primeiro eram lidos do lugar errado (o segundo saía preto, os outros com lixo). Reflexo nítido (poça, nível 0) saía certo; reflexo borrado (asfalto, tecido, pele) saía preto ou cinza. O fato veio do código do build antigo (como ele calcula o número de camadas e o tamanho de cada nível).
- A prova, com a ferramenta nova que lê os níveis de volta da placa e mede a distância de cada um para o anterior reduzido (0 a 255, brilho x8): no cubo que o chão usa (o 228 do conjunto), distâncias de 30 a 229 antes e de 1 a 20 depois; num cubo sozinho (o reflexo geral), de 3 a 255 antes e de 0,2 a 20 depois. Nas imagens, cada nível passa a ser a cópia reduzida do anterior.
- Resultado nas fotos (média de cor, 0 a 255), esquina com chuva: céu de 227 para 217, parede bege de 120 para 101, prédio do fundo de 115 para 100, asfalto de 25 para 40. No build antigo (outra câmera): céu de 172 a 243, o mesmo prédio 85, asfalto 74. Foi na direção certa e não chegou lá: o céu ainda sai mais claro. No túnel: a calça de 75/56/47 para 65/39/27 (o véu cinza sumiu).
- `--gpu_cube_pad_first=0` volta à disposição antiga.
- Ferramenta: `--gpu_dump_texture=0x<endereço>` passa a ler de volta os níveis da textura escolhida, de qualquer tipo, a cada envio (uma textura que o jogo preenche aos poucos é enviada várias vezes), para seis camadas a partir de `--gpu_dump_layer`, com `--gpu_dump_gain` para clarear imagens escuras de faixa alta.
- Conferências: save 06, 662 de 662 programas de vértice batem com o interpretador; 152 de computação comparados, 28 diferem só em valores que dependem de arredondamento e 1 sem conclusão; save 10, 895 de 895 e 106 comparados com 19 só de arredondamento; validação do Vulkan com 0 mensagens; 2.951 módulos aprovados no `spirv-val`; teste do pisca-pisca `PASS` nas 3 rodadas (rodado ao lado da área de trabalho remota).
- Ainda aberto na mesma esquina: o céu mais claro que no build antigo e o asfalto menos brilhante; os pingos da chuva esperam o olho do dono.

### 19/11/2026 — Janelas distantes pretas: os programas de vértice agora leem texturas (a névoa de vidros e efeitos)
- O que o dono apontou: "janelas, e névoa". Na esquina com chuva, as janelas dos prédios mais distantes apareciam como placas pretas no meio da névoa.
- Como o jogo faz: a névoa das superfícies opacas é uma etapa de tela cheia (lida inteira hoje: mistura de 8% perto a 90% longe da cor de um mapa de céu; nada de errado nela). O que é desenhado depois (vidros, letreiros, efeitos, partículas: 263 desenhos nesse quadro) calcula a própria névoa no programa de vértice, lendo duas texturas: o mapa de céu da névoa e uma imagem pequena de máscara.
- A causa: o porte entregava zero em toda leitura de textura feita por programa de vértice (23 dos programas de vértice guardados leem texturas; 241 dos 264 desenhos dessa etapa usam um deles). A cor da névoa desses desenhos saía preta: quanto mais longe o vidro, mais preto.
- A correção: o tradutor passa a traduzir as leituras de textura dos programas de vértice (até 4 texturas e 8 amostradores por programa; o tipo de cada textura entra na tradução, como nos programas de pixel), e o desenho passa a achar essas texturas, dar a elas um lugar na placa e esperar quando ainda não chegaram.
- Resultado nas fotos do mesmo ponto (save 10): com a correção, as janelas do prédio da esquerda e do prédio do fundo somem na névoa como as paredes em volta; com `--gpu_vertex_textures=0` voltam as placas pretas.
- Velocidade: sem diferença medida (3.343 quadros do jogo em 60 s com a correção, 3.362 sem). A primeira partida depois desta mudança refaz uma vez a preparação dos programas de computação (cerca de 2 minutos e meio), porque a descrição das texturas para a placa mudou.
- Conferências: save 06, 492 de 492 programas de vértice batem com o interpretador (a conferência compara as posições, que não dependem dessas leituras); 124 de computação comparados, 28 diferem só em valores que dependem de arredondamento; save 10, 896 de 896 e 84 comparados com 17 só de arredondamento; nenhum número absurdo; validação do Vulkan com 0 mensagens; 2.604 módulos aprovados no `spirv-val`; teste do pisca-pisca `PASS` nas 3 rodadas.
- Ainda aberto na mesma esquina: o céu sem o contraste de nuvens que o build antigo mostra.

### 19/11/2026 — Asfalto molhado sem reflexo: a textura dos mapas de reflexo tem vários cubos e o porte só via o primeiro
- O que o dono mostrou: na esquina com chuva o chão saía quase preto e fosco; na foto do mesmo ponto num PS4 (vídeo, mandada por ele hoje) as poças refletem o céu claro.
- A causa: o jogo guarda os mapas de reflexo da cidade (cubos de 256×256) numa textura só, com vários cubos um depois do outro, e o programa de iluminação escolhe o cubo de cada caixa de reflexo pelo número. O porte tratava toda textura de cubo como um cubo só (seis faces): qualquer caixa que não usasse o primeiro cubo lia sempre a mesma face do primeiro. Medido num ponto do asfalto: a cor lida do mapa era 0,002, contra 0,06 do céu.
- A correção, em duas partes: (1) a descrição da textura passa a contar os cubos (o campo de profundidade do descritor é o número de cubos menos um; seis camadas para cada); (2) o programa do jogo conta oito camadas por cubo (camada = 8 × cubo + face) e a imagem tem seis, então o tradutor converte. Os dois fatos foram conferidos no código do shadPS4 do build antigo.
- Resultado medido no chão da esquina (save 10, mesmos quadros nas duas rodadas): a claridade média subiu de 9,3 para 15,9 (quadros 3100 a 3400) e de 12,3 para 23,4 (quadros 2200 a 2500). Nas fotos, o asfalto mostra o céu nas poças e o brilho de molhado; no túnel (save 06) o carro vermelho ganhou o reflexo da lataria.
- A conclusão da entrada abaixo ("os trechos que leem os mapas de reflexo nunca rodam") estava errada. O laço das caixas sempre rodou (2 caixas por pedaço de chão). Os zeros vinham da ferramenta de medição: o programa de iluminação grava em três pontos (a luz difusa em `0x10fdde0000`, o resultado completo em `0x10fcdf0000`, zeros num atalho), a captura só aparece nas gravações que vêm depois dela, e eu lia a primeira imagem; uma das leituras ainda veio de um arquivo de uma rodada anterior.
- Teste de regressão: a conversão da camada é uma função pequena (`Gcn::CubeArrayLayer`) conferida na própria compilação; `--gpu_cube_arrays=0` mostra o defeito de novo.
- Conferências: save 06, 674 de 674 programas de vértice batem com o interpretador; 154 de computação comparados, 27 diferem só em valores que dependem de arredondamento, 1 inconclusivo; save 10, 887 de 887 e 87 comparados com 12 só de arredondamento; nenhum número absurdo; validação do Vulkan com 0 mensagens nas duas rodadas; 2.942 módulos aprovados no `spirv-val`; teste do pisca-pisca `PASS` nas 3 rodadas.
- Ferramentas: `tools\shots.ps1` e `tools\flicker_test.ps1` ganharam a chave `-Shared`, para as rodadas que o dono autoriza com a placa em uso por outra coisa (área de trabalho remota, navegador); um jogo aberto continua impedindo a rodada.
- Ainda abertos na mesma esquina: céu e névoa brancos demais, o prédio da esquerda lavado, janelas.

### 19/11/2026 — Chão molhado sem reflexo: o programa de iluminação nunca chega aos mapas de reflexo
- Desligando uma etapa do quadro por vez (36 rodadas): a etapa 30 é a que molha as superfícies (sem ela o chão fica seco e fosco); nenhuma etapa separada põe o reflexo. Quem tem de pôr o reflexo do céu e dos prédios no asfalto molhado é o programa de computação que ilumina a cena, a partir dos mapas de reflexo do jogo.
- Medido dentro desse programa: os trechos que leem os três mapas de reflexo nunca rodam no porte, em nenhum ponto da tela. O laço que percorre as caixas de reflexo é pulado inteiro. A proteção geral do programa passa; falta achar por que a contagem de caixas (ou o valor da memória compartilhada do grupo que o laço consulta) chega como zero. Nada corrigido ainda.
- Ferramenta: `--gpu_debug_int=1` (com `--gpu_debug_cs`) grava os registradores capturados como números inteiros.

### 19/11/2026 — Respingos da chuva ainda claros: o que está errado é o chão escuro
- O dono conferiu a chuva no build antigo, no mesmo save: ela aparece bem de leve. No porte, depois da correção das partículas, os riscos conferem, mas ainda aparecem pontos brancos pequenos no chão (os respingos), uns dez a cada 12 quadros.
- Medido no programa da chuva: os respingos leem a figura certa (figuras 123 a 126 de um álbum de 200, com desenho, não brancas) e valem de 0,005 a 0,035 na imagem da cena. O chão em volta vale 0,0027 e o céu 0,06. Ou seja: o respingo não é forte; é o asfalto que está escuro demais. No build antigo o asfalto molhado reflete o céu e as poças ficam claras, e o respingo some no meio delas.
- Conclusão: o próximo defeito a atacar é o reflexo do céu no chão molhado (o "asfalto preto"), que também é o que mais difere das fotos do build antigo, junto com o céu e a névoa brancos demais.
- Anotado para essa busca: no quadro rastreado nenhuma etapa desenha os mapas de sombra do sol (pilha de 2048×2048) nem as máscaras de sombra em tela cheia, e os programas de computação só escrevem duas imagens (a da cena e uma de 512×512).
- Ferramenta: `--gpu_debug_end=N` (com `--gpu_debug_ps` e `--gpu_debug_at`) grava, como terceiro valor, o registrador N no fim do programa.

### 19/11/2026 — Chuva em discos brancos e fumaça em faixas: toda partícula lia o registro 0 e a figura 0
- O que o dono mostrou: na cidade, quando a chuva começa, pingos como discos brancos no chão e riscos claros demais; no túnel, faixas claras sobre o corpo do Delsin.
- A causa: o programa de vértice das partículas entrega ao programa de pixel, para cada partícula, dois números inteiros: qual registro ela usa (transparência, recorte, qual álbum de figuras) e qual figura do álbum. Esse dado vem marcado como "plano" (o mesmo valor no quadrilátero todo, sem interpolar). O registrador do PS4 que descreve esse dado (`SPI_PS_INPUT_CNTL`, valor `0x427`) tem um bit que o porte lia como "use um valor fixo no lugar"; esse bit só vale isso quando o dado não é plano. Resultado: todas as partículas do jogo que usam esse caminho liam o registro 0 e a figura 0, em vez dos seus.
- A conclusão de hoje cedo ("os discos são o que o jogo pede") estava errada: ela descrevia certo o que o porte desenhava, mas o porte desenhava com os dados da partícula errada.
- Como foi achado: medindo, dentro do programa de pixel da chuva, onde cada ponto confere a profundidade; a tradução do programa mostrou que o número da partícula era sempre zero; o rastreio do desenho mostrou o valor `0x427` do registrador. O fato (com o bit de "plano", o parâmetro é lido mesmo assim) foi conferido no código do shadPS4 do build antigo.
- Resultado medido na cidade (save 10, mesmo quadro): os pontos de partícula com opacidade acima de 5% caíram de 12.146 para 577; as figuras lidas passaram de "sempre 0" para as próprias (78 a 80 e 122 a 126 no quadro medido). Nas fotos, os discos brancos e os riscos claros sumiram. No túnel (save 06), as faixas laranja largas sobre o rosto e o corpo do Delsin na cutscene sumiram (ficam brasas finas na jaqueta), e o redemoinho largo e cinza do tiro carregado virou faíscas pequenas na mão.
- A chuva fina agora quase não aparece numa foto parada (como no build antigo). Falta o dono conferir jogando se é assim mesmo que ela deve ser.
- Teste de regressão: a regra virou uma função pequena (`Gcn::PixelInputControl`) conferida na própria compilação (`0x427` tem que dar "parâmetro 7, plano"); com a regra antiga a compilação falha. `--gpu_flat_parameters=0` mostra o defeito de novo.
- Conferências: 567 de 567 programas de vértice batem com o interpretador; 239 de computação comparados, 47 diferem só em valores que dependem de arredondamento; nenhum número absurdo; validação do Vulkan com 0 mensagens; 1.424 módulos aprovados no `spirv-val`; teste do pisca-pisca `PASS` nas 3 rodadas.
- Ferramentas: o rastreio de desenho (`--gpu_trace_target`) mostra a linha "pixel inputs" (o que alimenta cada atributo do programa de pixel); `--gpu_debug_at` passa a valer também com `--gpu_debug_ps`. Aviso: enquanto `--gpu_debug_ps` está ligado, as partículas aparecem como formas pretas opacas na janela (as "esferas" que o dono fotografou durante os testes); é a medição, não um defeito.

### 19/11/2026 — Texturas novas desembaralhadas pela placa (opção, desligada) e a ordem nova do trabalho
- Nova opção `--gpu_card_textures=1`: uma textura nova, em vez de ser posta em ordem de linhas pelo processador (ou por um ajudante, com o desenho esperando), é desembaralhada pela própria placa, a partir da cópia da memória do jogo que ela guarda, no mesmo lote do desenho que a pede. Nada espera. As páginas da textura são conferidas antes do lote ir para a placa, para a cópia ter o que o jogo escreveu.
- Vale para texturas planas (também em camadas) de 4, 8 ou 16 bytes por elemento, em linhas ou em blocos 8×8; as outras seguem o caminho de antes.
- Conferido na cidade (save 10): 1.685 a 1.712 das cerca de 1.900 texturas passaram pela placa; validação do Vulkan com 0 mensagens; as fotos com e sem a opção no mesmo segundo mostram as mesmas texturas; as texturas reenviadas porque o jogo as mudou ficam no mesmo número (21.645 sem a opção, 21.846 com, em 105 s).
- Fica desligada por padrão. Faltam medir se tira o atraso dos objetos ao andar e rodar o teste do pisca-pisca com ela ligada.
- Pedido do dono em 19/11, com prints da chuva antes e depois de começar: primeiro deixar a imagem toda certa, depois otimizar. A ordem do trabalho passa a ser: a chuva (os pingos no chão e o brilho dos riscos), a névoa e o céu brancos demais na cidade, as janelas, e os outros defeitos de imagem abertos.

### 19/11/2026 — Objetos que aparecem atrasados ao andar: agora são as texturas novas
- Andando pela cidade (save 10, `--pad_walk=40`), objetos novos às vezes aparecem 1 a 3 quadros depois. Medido duas vezes, com o mesmo build:
  - na primeira rodada depois do build, centenas de desenhos esperam pelo pipeline (os mapas de sombra dos objetos novos), porque cada build novo refaz o cache;
  - na segunda rodada, o mesmo passeio: só 5 desenhos esperaram por pipeline em 2 minutos. O resto esperou por texturas novas que o jogo acabou de carregar e que um ajudante do porte ainda estava desembaralhando (o PS4 guarda as texturas em blocos): 85, 20, 11, 6 e 5 desenhos em momentos diferentes.
- O próximo passo para tirar esse atraso é desembaralhar as texturas mais depressa (por exemplo, na própria placa). O README foi atualizado com isso.

### 19/11/2026 — Rodadas longas com o build do dia: estável
- Depois das mudanças do dia (estado por desenho, a tabela das imagens, o recorte de janela, as janelas de save, o controle preso durante elas), duas rodadas de 10 minutos, com uma foto por minuto e a memória da placa anotada a cada 30 s:
  - cidade (save 10), o Delsin andando e olhando em volta o tempo todo: 60 quadros por segundo do começo ao fim (3.575 a 3.605 quadros por minuto), a memória da placa subindo de 6,0 para 6,7 GB enquanto partes novas da cidade carregavam e parada em 6.743 MB do minuto 7 ao 10;
  - túnel com combate (save 06, os ataques apertados a cada 3 s): 60 quadros por segundo, a memória da placa entre 6.438 e 6.493 MB o tempo todo.
- Nenhum erro, nenhuma travada, nenhum aviso além dos conhecidos da abertura (troféus, SSL). As fotos mostram as cenas certas.

### 19/11/2026 — Por que o pipeline muda: quase sempre é outro material
- Na cidade a placa troca de pipeline umas 1.100 vezes por quadro, e cada troca custa ao driver. A ideia era juntar pipelines que só diferem na mistura de cores ou na máscara de escrita, deixando essas partes para cada desenho (o recurso "extended dynamic state 3" das placas novas).
- Medido antes de mexer: a linha `pace, recording:` do log agora diz o que mudou em cada troca. Na cidade, de 1.107 trocas por quadro: 950 mudam os dois programas (outro material), 115 só o programa de pixel, 13 só o de vértice, 4 só os formatos, 0 só a mistura ou a máscara, 25 outras (o começo de cada lote). No túnel com combate: 572 trocas, 543 por programa, 1 só pela mistura.
- Conclusão: deixar a mistura por conta de cada desenho não tiraria nenhuma troca; a ideia foi descartada sem escrever o código. As trocas vêm da ordem dos desenhos do próprio jogo (um material depois do outro), que o porte não pode mudar.

### 19/11/2026 — Varredura dos menus do jogo com botões simulados
- Com `--pad_script` e fotos da janela (`tools\shots.ps1`), no save 10: o mapa (aberto com OPTIONS) e as abas trocadas com R2 (poderes, perfil do Delsin, mapa), os detalhes do mapa (mapa grande com a vista de satélite) e dos poderes (o vídeo de demonstração do poder tocando, a descrição, "LOCKED"), o menu de opções rolado até o fim, Save Game, Load Game e New Game.
- Tudo desenhado certo depois das correções do dia (o recorte das listas). Nenhum defeito novo.
- New Game pergunta "salvar antes de começar um novo jogo?". Com Não, o jogo começa o jogo novo, e os saves automáticos passam a ser dele: é o comportamento do próprio jogo, igual no PS4. A cópia de segurança do porte (`local\user\savedata-backup`) guarda os saves anteriores.

### 19/11/2026 — Revisão do código do dia: uma tecla segurada não responde mais as janelas de save
- O código novo do dia passou por uma revisão independente só de leitura: quatro revisores, um por área (janelas de save, controle, desenho e ferramentas), e cada achado conferido por outro que tentava derrubá-lo. O desenho (estado por desenho, a tabela das imagens, o recorte de janela) passou sem achado.
- Achado sério, confirmado e corrigido: segurando Enter, a repetição automática do teclado respondia as janelas seguintes sem você ver. O jogo abre a próxima pergunta poucos milissegundos depois da anterior. Assim, um Enter segurado depois de "salvar antes de carregar?" escolhia o save em foco e confirmava "salvar por cima": dava para perder o conteúdo de um save. O controle já estava protegido (o botão precisa ser apertado com a janela aberta). Agora o teclado também: só conta uma tecla apertada com a janela aberta, e as setas continuam repetindo para andar na lista. Provado com a tecla mandada direto à janela: no código anterior, um Enter de tecla segurada respondeu "Sim" na hora; agora é ignorado, e um Enter novo responde.
- No modo sem janela dos testes (`--save_dialog_window=0`), uma lista para apagar agora é cancelada (antes apagaria o save em foco) e, para salvar, o jogo vai para um save novo quando a lista oferece.
- `tools\shots.ps1`: se a janela de pergunta fecha entre a busca e a foto, o script diz isso em vez de anunciar uma foto que não gravou.

### 19/11/2026 — Menus: a lista não vaza mais do painel, e o controle não passa pela janela de save
- A lista do menu de opções (Options and Saves), quando rola, aparecia por cima do título "OPTIONS" e abaixo da borda do painel. Rastreando o quadro do menu (agora o rastreio mostra todos os recortes de cada desenho), os desenhos da lista usam o recorte de janela do PS4 (window scissor: de y 225 a 987 na tela de 1920x1080, a área da lista). O porte só usava os recortes de tela, genérico e da primeira viewport. Agora usa também o de janela, com o deslocamento de janela como o PS4 aplica (fato conferido no código do build antigo). A lista fica dentro do painel. `--gpu_window_scissor=0` volta ao jeito antigo.
- Enquanto a janela de save do porte estava aberta, os botões também chegavam ao jogo: o "para cima" que escolhia a linha na janela também subia o cursor do menu do jogo. Agora, como no PS4, o jogo vê o controle parado enquanto a janela está aberta, e só volta a recebê-lo depois que todos os botões forem soltos (o X que confirmou não chega ao jogo).
- Testado: o menu rolado até o fim fica recortado no painel; salvar pelo menu (Save Game, novo save) mantém o cursor do jogo no lugar; cidade e túnel com a mesma imagem de antes; validação do Vulkan com zero mensagens no túnel com combate; teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 19/11/2026 — Marco 5: o menu de carregar funciona, e as janelas de save perguntam a você
- Antes: escolher Load Game no menu do jogo não carregava nada. O jogo pergunta pela janela de saves do sistema (no PS4, desenhada pelo console por cima do jogo), e o porte respondia OK na hora sem dizer qual save foi escolhido. O jogo ficava parado no menu.
- Agora o porte abre uma janela própria por cima da do jogo:
  - a lista de saves para carregar, para salvar por cima (com a linha "novo save") ou para apagar, com a data e o texto que o jogo guardou em cada um (onde está a história e a porcentagem), e o foco onde o jogo pede (o save mais novo, por exemplo);
  - as perguntas do jogo e do sistema ("salvar antes de carregar?", "salvar por cima deste save?"), com Sim e Não. Antes era sempre Sim, sem você ver.
- A janela responde ao controle (para cima e para baixo, X confirma, círculo volta), ao teclado (setas, Enter, Esc) e ao mouse. Enquanto ela está aberta o jogo espera, como no PS4. Ela só pega o teclado se a janela do jogo estava com ele, então os testes sem mãos não tiram o teclado do que você estiver usando.
- Testado no save 10 com botões simulados: Load Game, "salvar antes?" Sim, escolher onde salvar, "por cima?" Sim, escolher o save a carregar: o jogo carrega o save escolhido e volta à cena. Também com Não (vai direto à lista) e Voltar (não carrega nada).
- Para testes sem mãos: `--save_dialog_window=0` volta às respostas na hora (agora escolhendo o save em que o jogo põe o foco); `--pad_script=40:options,43:triangle,46:down,49:cross` aperta botões em segundos marcados (250 ms, ou o tempo dado em `segundo:botão:ms`); e `tools\shots.ps1` também fotografa a janela de pergunta do porte quando ela está aberta (`out\<nome>-<segundo>-question.png`).

### 19/11/2026 — Tentativa: os comandos da placa numa thread própria (desfeita)
- A ideia: o porte processa os comandos da placa dentro da chamada do jogo (uns 10 ms dos 13,3 ms do quadro na cidade). Numa thread própria, o jogo seguiria com o trabalho dele enquanto isso, como no build antigo.
- O que o jogo faz a cada quadro (lido nas pilhas da amostragem): manda o trabalho de computação, espera a placa terminar tudo e só então manda o quadro de desenho e a troca de tela. O trabalho próprio dele nessa thread é pequeno (cerca de 1,5 ms por quadro), então é só isso que poderia correr junto.
- Medido (cidade, save 10): 13,57 ms por quadro, contra 13,25 ms sem a thread própria. A olhada na memória inteira (uma vez por quadro, 2,1 a 2,8 ms, feita por um ajudante enquanto o jogo trabalha) passa a ser esperada pela thread nova, que já tem o próximo envio na fila: de 0,2 para 1,7 ms por quadro no caminho principal.
- Desfeita (o código ficou guardado fora do repositório). Só volta a valer a pena se a olhada na memória inteira ficar mais barata ou mudar de lugar.

### 19/11/2026 — Achar as imagens já desenhadas mais depressa
- Para cada textura de cada desenho (umas 23 mil por quadro na cidade), o porte pergunta se aquele endereço é uma imagem que a própria placa desenhou. Essa lista ficava numa árvore ordenada, e a ordem nunca era usada. Agora fica numa tabela de acesso direto, com as imagens de cada endereço na mesma ordem de antes (o resultado da busca não muda).
- Cidade parada (save 10, três rodadas): de 13,3 a 13,6 ms por quadro (média 13,44) para 13,2 a 13,3 ms (média 13,25; 75 quadros por segundo). A parte "imagens" do tempo dos desenhos caiu de 0,4 para 0,2 ms por quadro, e o tempo do porte dentro do quadro, de 10,3 para 10,0 ms.
- Conferido: validação do Vulkan com zero mensagens no túnel com combate (85 s) e o teste da caixa com PASS nas três rodadas.

### 19/11/2026 — Menos comandos de estado por desenho
- Na cidade, a cada quadro o porte grava uns 4.700 desenhos. Quando um desenho muda qualquer coisa do estado (teste de profundidade, máscara, referência e operações do stencil, faces escondidas, desvio de profundidade, cores de mistura), o porte mandava de novo os 20 comandos desse estado ao driver, mesmo que só um tivesse mudado. Isso acontecia umas 560 vezes por quadro: cerca de 11.300 comandos.
- Agora ele guarda o que já mandou e só manda o que mudou: cerca de 1.600 comandos por quadro.
- Cidade parada (save 10, três rodadas de cada): de 13,7 a 13,9 ms por quadro para 13,3 a 13,6 ms (média de 13,8 para 13,4 ms; de 72 para 74 quadros por segundo). O tempo de gravar os comandos caiu de 1,4 para 1,2 ms por quadro. O túnel com combate não muda (12,44 ms), porque ali o limite é a placa.
- A linha de ritmo do log ganhou uma linha nova (`pace, recording:`) com os desenhos gravados por quadro, quantas vezes o estado mudou, quantos comandos isso custou e quantas trocas de pipeline houve (1.100 por quadro na cidade).
- Conferido: validação do Vulkan com zero mensagens na cidade, o teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas e a imagem do túnel normal.

### 19/11/2026 — Os pingos de chuva como discos brancos: é o que o jogo pede (e rastreio novo)
- Na cidade (save 10), os pontinhos brancos redondos no chão molhado e os riscos da chuva que cai saem do mesmo programa de partículas. Seguindo o que ele lê:
  - enquanto roda, o jogo monta um álbum de 180 figuras de 64×64 (com os tamanhos menores de cada uma), copiando cada figura de uma imagem de efeito, e refaz umas 120 figuras por segundo;
  - a chuva inteira (riscos e respingos) usa a figura 1 desse álbum, copiada de uma imagem que tem um único ponto, branco;
  - o próprio programa da partícula recorta cada uma num círculo suave. Um ponto branco recortado em círculo é exatamente o que o jogo pede para os respingos; esticado, vira o risco da chuva.
- Como foi provado: lendo como zero só essa imagem de um ponto (`--gpu_zero_texture=10dfd25f00`), somem os discos e os riscos; lendo como zero as outras três texturas que o programa usa, nada muda. Os discos mudam de lugar de um segundo para o outro (a simulação das gotas está rodando).
- O build antigo, na mesma esquina, não mostra nem os discos nem os riscos: ali a chuva não aparece. O mais provável é um defeito do build antigo (a imagem de um ponto é de um tipo raro, de uma dimensão e comprimida), mas sem uma imagem do PS4 com chuva nesse lugar não dá para provar. O porte fica como está.
- Tentativas que não mudaram nada e foram desfeitas: deixar o álbum ser lido também pelos tamanhos menores que o jogo desenha (funcionou, mas a imagem ficou igual) e aceitar mais de 64 camadas por imagem.
- Ferramentas:
  - `--gpu_trace_target=<endereço>` sem `--gpu_trace` registra os desenhos nessa imagem em todos os quadros (antes, só num quadro escolhido, e a montagem do álbum cai num quadro diferente a cada rodada);
  - `--gpu_trace_target_to=<endereço>` estende o registro até esse endereço (as outras camadas e tamanhos da imagem);
  - cada desenho registrado mostra a imagem de destino (endereço, formato, camada, formato de saída do programa);
  - `tools\gcndis.py` mostra a constante das instruções `v_madak_f32`/`v_madmk_f32` e o destino das comparações.

### 19/11/2026 — Correção: as medidas da cidade variam meio milissegundo de uma rodada para outra
- A mesma versão do porte, rodada três vezes na cidade (save 10, parado), deu 13,41, 13,85 e 13,91 ms por quadro. O trânsito, as pessoas e a chuva nunca se repetem igual, então o trabalho de cada rodada muda um pouco.
- Por isso o ganho anotado para as cópias pequenas pela placa na cidade (de 13,87 para 13,41 ms) não está provado: pode ser em boa parte essa variação. O que se repetiu em todas as rodadas foi o fim das esperas completas por cópias e a placa trabalhando um pouco menos (de 9,22 para 8,96–9,12 ms por quadro). No túnel com combate a variação é menor (12,40 e 12,38 ms em duas rodadas).
- Também testado e desfeito: esperar só o lote que escreve o buffer, em vez de tudo o que está a caminho, quando o jogo escreve uma página dele. A cidade deu 13,81 ms, dentro da mesma faixa, e o túnel teve um quadro de 42 ms. Sem ganho provado, e por mexer numa parte delicada, a mudança não entrou.
- Daqui em diante, cada comparação na cidade usa pelo menos três rodadas de cada versão.

### 19/11/2026 — As esperas pela placa dentro da olhada na memória, contadas
- A cada 50 quadros, o log agora conta as esperas completas pela placa que acontecem dentro da olhada na memória. Elas são de dois tipos: uma página que o jogo escreveu cai dentro de um buffer que um lote a caminho escreve; ou falta lugar para preparar as páginas.
- Na cidade (save 10) foram de 6 a 12 esperas a cada 50 quadros, todas do primeiro tipo, e nenhuma por falta de lugar. Cada uma espera tudo o que a placa ainda tem, uns 2 ms, e na média dá uns 0,46 ms por quadro.
- Essa espera existe porque, se o porte pegasse a página na hora, os bytes velhos dela passariam por cima, na cópia da placa, do que o próprio lote escreveu. O próximo passo é esperar só o lote que escreve aquele buffer, e não todos.

### 19/11/2026 — Cópias pequenas pela placa, com as barreiras agrupadas
- Na cidade, o jogo pede umas 150 cópias de 4 bytes por quadro: as contagens de cada sistema de partículas, copiadas para uma tabela. O porte fazia essas cópias no processador, e às vezes tinha antes de esperar a placa terminar tudo.
- Primeira tentativa: passar as cópias pequenas (até 4 KiB) entre partes da memória do jogo para a própria placa, como já acontecia com os zeramentos pequenos. As esperas sumiram, mas o quadro não mudou (cidade 13,87 para 13,82 ms), porque cada cópia feita pela placa vinha cercada de duas barreiras completas, que fazem a placa parar tudo. Essa tentativa foi desfeita.
- Agora as cópias seguidas dividem as barreiras: uma no começo da sequência e outra antes do próximo desenho, do próximo programa de computação, da expansão das partículas ou do fim do lote. No meio da sequência só entra uma barreira quando uma cópia lê ou escreve bytes que outra anterior escreveu.
- Com as duas coisas juntas (`--gpu_card_fills=0` volta tudo ao jeito antigo):
  - cidade (save 10, parado): o quadro passou de 13,87 para 13,41 ms (de 72 para 75 quadros por segundo). A placa também ficou mais rápida (9,22 para 8,96 ms), porque deixou de parar a cada cópia, e o quadro mais lento caiu de 20 para 18 ms;
  - túnel com combate: o quadro passou de 12,60 para 12,40 ms (81 quadros por segundo).
- Conferido:
  - teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas;
  - validação do Vulkan com zero mensagens no túnel com combate (85 s) e na cidade (60 s);
  - nenhum congelamento.

### 19/11/2026 — A causa do congelamento achada e corrigida: memória "quente" escrita no meio de uma chamada
- **O defeito:** as partes "quentes" da memória (escritas nos últimos quadros) eram olhadas uma vez só, no começo de cada chamada do jogo, e nunca entravam na lista do que cada lote pede. Se outra thread do jogo escrevia numa delas entre dois lotes da mesma chamada, a placa lia a versão velha até a chamada seguinte. Foi o que aconteceu com os dados de partículas de um efeito de ataque: com perguntas mais estreitas (`--gpu_sync_gap=2`), os programas novos do efeito leram dados velhos e a placa travou. Com o padrão (16), as perguntas largas passavam por cima dessas partes por acaso.
- **A correção:** as partes quentes que os programas de um lote apontam agora também entram na lista do lote. `--gpu_ask_hot=0` volta ao jeito antigo.
- **Teste de regressão:** túnel com combate (save 06, `--pad_attack_every=3`) com `--gpu_sync_gap=2`. Antes da correção, o jogo congelou nas 4 rodadas, por volta do segundo 37. Depois dela, as rodadas foram até o fim.
- **O que foi descartado no caminho:** ler mais de cada tabela e perguntar a cada lote só sobre as partes frias. Com isso sozinho o jogo ainda congelava.
- **Custo:** nenhum no túnel (12,60 ms por quadro, contra 12,58). Na cidade, 0,17 ms por quadro (13,87 contra 13,70).
- Com a correção, perguntas estreitas ou largas dão o mesmo resultado. O padrão continua 16.
- **Conferido:**
  - teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas;
  - validação do Vulkan com zero mensagens em 85 s de túnel com combate, sem a placa ser reiniciada.

### 19/11/2026 — Relatório de travamento, e o congelamento com perguntas estreitas investigado
- Quando a imagem para por 10 s, o log já dizia onde estava cada thread do jogo. Agora diz também:
  - se a placa terminou tudo o que recebeu;
  - quantos lotes estão a caminho e quantas escritas de "a placa chegou aqui" esperam por ela;
  - o que tem no primeiro lote que a placa não terminou: os programas de computação, com os grupos ou com as contagens lidas da memória, e os primeiros desenhos.
- Esse relatório explicou o congelamento achado antes com `--gpu_sync_gap=2` (túnel com combate, por volta do segundo 37). A placa ficou presa: depois de 10 s ainda não tinha terminado os 15 lotes que recebeu. Numa das rodadas, o Windows reiniciou a placa (`VK_ERROR_DEVICE_LOST` no segundo 38,9). O travamento começa junto com 16 programas de partículas novos, de um efeito de ataque.
- Uma auditoria nova, `--gpu_sync_gap_audit=1`, usada junto com um `--gpu_sync_gap` menor que 16, registra as páginas escritas nos intervalos que só uma pergunta de 16 cobriria (sem tirar a marca delas). Logo antes do travamento ela achou 2 páginas em `0x1070040000..0x1070140000` e, antes, em `0x106e2c0000..0x106e440000`. Os programas desse efeito recebem descritores de buffers exatamente ali (`0x106e2f9300`, `0x10700b4b00`), em tabelas que o porte já lê.
- Duas hipóteses testadas e descartadas (nas duas, o jogo congelou igual):
  - ler mais de cada tabela (`--gpu_touch_table_words=256`, contra 64);
  - perguntar sobre as partes de memória a cada lote, e não uma vez por chamada do jogo (`--gpu_ask_every_batch=1`).
- A causa exata segue em aberto. Com os valores padrão (16) o jogo não congela; uma rodada de conferência no túnel com combate foi até o fim a 12,1 ms por quadro.

### 19/11/2026 — As perguntas sobre a memória escrita, medidas (e um aviso)
- A linha do log sobre achar as páginas escritas agora diz quantas perguntas ao Windows a thread do porte fez por quadro e quantas páginas elas cobriram. Na cidade (save 10): 441 perguntas por quadro, cobrindo umas 375 mil páginas (1,5 GB de endereços).
- Duas opções novas de teste, com os valores de sempre como padrão:
  - `--gpu_sync_heat=N` (padrão 60): por quantos quadros um pedaço de memória escrito continua "quente" e é olhado a cada chamada do jogo;
  - `--gpu_sync_gap=N` (padrão 16): quantos pedaços de 256 KiB sem nada pedido uma pergunta pode atravessar para juntar duas partes pedidas.
- Medido na cidade: com `--gpu_sync_heat=4` ou `12`, nada mudou no quadro. Com `--gpu_sync_gap=2` foram 585 perguntas sobre 273 mil páginas, e o quadro ficou 0,14 ms mais curto.
- **Aviso:** no túnel com combate, com `--gpu_sync_gap=2`, o jogo congelou duas vezes no mesmo ponto (quadro ~2.849, segundo ~37), parado no laço em que ele espera a placa terminar. Com 16 a mesma rodada vai até o fim. Então há dados que o jogo escreve e a placa lê no mesmo quadro, alcançados por um endereço dentro de outro dado, que hoje só chegam a tempo porque as perguntas largas também passam por cima deles. O padrão continua 16. Achar que dados são esses ficou para depois: a auditoria (`--gpu_sync_whole_always=1`) deixa o jogo lento demais para chegar a esse ponto em 50 s.
- Também medido: pedaços maiores de lote (`--gpu_piece_draws=512` ou `1024`) não ajudaram na cidade (13,81 e 14,21 ms, contra 13,70 com 256): a placa começa mais tarde e o jogo espera mais no fim do quadro.

### 19/11/2026 — O tempo de cada programa de computação na placa
- Opção nova de teste: `--gpu_program_times=1`, junto com `--gpu_times=1`. O porte lê o relógio da placa logo antes e logo depois de cada programa de computação, e a cada 10 s o log lista os 20 programas que mais custaram: tempo por quadro, quantas vezes rodaram e quanto custa cada vez. Como a leitura do relógio faz cada programa esperar os anteriores, o tempo é o de cada programa sozinho.
- Medido no túnel com combate (4,0 ms de computação por quadro, 675 programas rodados por quadro):
  - a iluminação (`CE1675E0`): 2,56 ms numa única vez;
  - `C73C37C1`: 0,52 ms (2,7 vezes de 195 µs);
  - `64AD2129`: 0,32 ms numa vez (um filtro de tela inteira);
  - os 509 programas pequenos (`5B1E2375`) somam só 0,23 ms (0,5 µs cada).
  - O custo do começo do quadro, então, não vem das centenas de programas pequenos, e sim de três programas pesados.
- O código traduzido da iluminação foi olhado: 1.423 instruções do PS4 viram uns 70 mil números de SPIR-V. Cada instrução vira a conta mais uma escolha que mantém o valor antigo nas pistas desligadas. Não há variáveis indexadas nem nada fora do comum. Achar onde a placa perde tempo ali exige o medidor de shaders da NVIDIA (Nsight Graphics, que está instalado). Ele foi tentado pela linha de comando e ficou parado sem nenhuma mensagem, até com um programa trivial: deve estar esperando alguma confirmação na tela (licença, firewall do Windows).

### 19/11/2026 — Texturas: só conferir se mudaram as que estão em memória escrita
- Para saber se o jogo mudou uma textura, o porte lia 64 pontos dos bytes dela uma vez por quadro, para cada textura usada. Na cidade eram umas 1.650 leituras por quadro (0,7 ms), e só umas 8 achavam mudança.
- Agora o porte anota, para cada pedaço de 256 KiB da memória do jogo, o quadro da última escrita conhecida ali. Entram as páginas que as olhadas na memória acham escritas e o que a placa escreve de volta na memória do jogo; essas últimas contam como escritas dois quadros adiante, porque os bytes chegam até o fim do quadro seguinte. Uma textura cuja memória ninguém escreveu desde a última conferência não é lida de novo.
- A diferença: uma primeira escrita numa parte quieta, feita no meio de um quadro, só é vista pela olhada na memória do fim desse quadro. Nesse caso a textura é mandada de novo um quadro depois. Texturas que o jogo muda sempre (vídeos, umas texturas pequenas animadas) continuam conferidas a cada quadro.
- `--gpu_quiet_textures=0` volta ao jeito antigo.
- O log diz a cada 600 quadros quantas conferências foram feitas, quantas acharam mudança e quantas foram poupadas. Na cidade:
  - conferências: de 1.650 para 16 por quadro;
  - mudanças achadas: as mesmas (de 4.604 a 4.620 a cada 600 quadros, contra 4.616 a 4.640 antes).
- Medido:
  - cidade parada (save 10, 4.600 a 4.800 desenhos): o quadro passou de 14,4 para 13,7 ms (de 70 para 73 quadros por segundo), e o tempo do porte de 11,3 para 10,4 ms;
  - túnel com combate: o quadro passou de 12,85 para 12,55 ms (80 quadros por segundo). Ali o limite agora é a placa (10,2 ms por quadro).
- Também medido e descartado: guardar os blocos de 16 registradores já percorridos em busca de endereços, e pular a memória dos buffers pequenos nessa busca (a busca custa 1,2 ms por quadro na cidade). Nenhum dos dois ganhou nada.
- Conferido: teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 19/11/2026 — Os zeramentos pequenos que o jogo pede à placa: feitos pela placa, sem cortar lotes
- Depois da mudança anterior, o que mais cortava lotes no combate eram 36 pedidos por quadro para a placa zerar 256 bytes da memória do jogo, um antes de cada sistema de partículas. O porte fazia esses zeramentos no processador, e antes de cada um mandava o lote, para que os desenhos anteriores ainda vissem os bytes antigos.
- Agora um zeramento pequeno (até 4 KiB) vai para a placa, na ordem dos comandos, como já era feito com as cópias de contadores das partículas. A placa escreve os zeros na cópia dela e nas páginas do jogo quando chega naquele ponto, como no PS4.
- Isso trouxe uma espera nova: quando o jogo escreve outra coisa na mesma página, o porte esperava a placa terminar o zeramento antes de pegar a página (1,3 ms por quadro). Agora ele pega a página sem os bytes que a placa ainda vai escrever. O resultado final é o mesmo de antes com a espera, sem a espera.
- `--gpu_card_fills=0` volta ao jeito antigo nas duas partes.
- Medido no túnel com combate:
  - lotes por quadro: de 67 para 31;
  - quadro: de 13,6 para 12,85 ms (de 73 para 78 quadros por segundo);
  - tempo do porte: de 10,9 para 10,0 ms por quadro;
  - trabalho da placa: 10,0–10,1 ms por quadro (sem mudança).
  - O porte e a placa agora levam quase o mesmo tempo por quadro: daqui em diante os ganhos precisam vir dos dois lados.
- Somando os passos de hoje, no mesmo trecho do combate o quadro passou de 14,2–15,7 ms para 12,85 ms.
- Conferido:
  - teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas;
  - validação do Vulkan com zero mensagens em 85 s de túnel com combate;
  - imagens do tiro carregado (faíscas e fogo) e da fumaça sem defeito à vista.

### 19/11/2026 — Menos lotes por quadro: as marcas de "fim de etapa" esperam o próximo lote
- O jogo põe nos comandos marcas que dizem "a placa chegou até aqui": um valor gravado na memória quando a placa termina uma etapa (fim do desenho, fim dos programas), e às vezes um aviso para o sistema. Até aqui, cada marca dessas cortava o lote na hora: o porte mandava para a placa o que tinha gravado, junto com a memória que aqueles desenhos leem, e só então escrevia a marca. No combate do túnel isso dava 27 lotes a mais por quadro, muitos com um desenho só.
- Agora a marca espera o próximo lote que for para a placa por qualquer motivo, o fim da submissão do jogo ou a troca de quadro. Só depois que esse lote leva a memória que os desenhos leem é que o jogo vê a marca, então ele continua sem poder reaproveitar um buffer antes da hora. No PS4 a própria placa só consegue ler de volta uma marca dessas depois de uma espera; por isso os desenhos que vêm depois dela não veem diferença.
- Continuam cortando o lote, como antes:
  - as escritas pequenas de dados (WRITE_DATA), que um desenho seguinte pode ler;
  - as cópias;
  - as marcas que gravam o relógio da placa, porque o valor delas é o momento da escrita.
- `--gpu_hold_marks=0` volta ao jeito antigo.
- Medido no túnel com combate, no mesmo build, ligando e desligando a opção:
  - lotes por quadro: de 89 para 67;
  - quadro: de 14,2 para 13,6 ms (de 70 para 73 quadros por segundo);
  - tempo do porte: de 11,5 para 10,9 ms por quadro.
  - O que ainda corta lotes: 36 cópias de memória (DMA_DATA) por quadro.
- A lista de lotes do log (`--gpu_times=1`) agora diz qual comando cortou cada lote ("by DMA_DATA" e assim por diante).
- Correção da mudança anterior (a olhada na memória inteira rodando ao lado do jogo): a validação do Vulkan, numa rodada com combate, achou cópias para a placa com a mesma página duas vezes no mesmo comando. Era uma página achada pela olhada inteira e de novo pela olhada do lote, porque o jogo a escreveu outra vez no meio, e isso dava 10 mensagens. Agora a lista de cópias é sempre ordenada e juntada. A rodada seguinte deu zero mensagens.
- Conferido:
  - teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas;
  - validação do Vulkan com zero mensagens em 85 s de túnel com combate;
  - imagens do combate sem defeito à vista.

### 19/11/2026 — A conferência de memória legível de cada recurso ficou quase de graça
- Antes de ler um recurso (textura, buffer, tabela), o porte confere se aquele endereço pertence a um trecho da memória do jogo que existe de verdade. Isso acontece umas 12 mil vezes por quadro, e cada vez trancava a lista de trechos da memória do jogo e procurava nela.
- Agora cada thread lembra os últimos trechos que achou. Eles continuam valendo até o jogo mapear, cortar ou soltar algum trecho; então tudo é procurado de novo.
- Medido no túnel com combate (`--cpu_samples`): a leitura dos recursos caiu de 0,60 para 0,29 ms por quadro, e o tempo do porte tratando os comandos de 11,7 para 11,3 ms. O quadro quase não mudou (14,27 para 14,20 ms), porque o jogo espera a placa terminar tudo a cada quadro.
- O que a mesma medida mostrou para o próximo passo: o quadro sai em 87 lotes para a placa, muitos com um desenho só. A cada marca que o jogo põe nos comandos ("a placa chegou até aqui"), o porte manda o que gravou, com a memória que aqueles desenhos leram. Mandar os lotes e olhar a memória custam juntos uns 3,4 ms por quadro.
- Conferido:
  - rodada com a conferência do tradutor e a validação do Vulkan no save 06: os 692 programas de vértice batem com o interpretador;
  - dos 205 programas de computação, 38 diferem só em arredondamento, e não houve nenhum aviso de número absurdo;
  - zero mensagens de validação;
  - `spirv-val` sem erro nos 1.650 programas gerados.

### 19/11/2026 — Ferramenta que mostra onde o porte gasta o tempo, e a olhada na memória fora do caminho do quadro
- Primeiro, uma comparação com o build de antes de hoje (`61df2bb`), na mesma rodada do túnel com combate: no mesmo ponto do jogo (umas 3.600 imagens desenhadas por quadro), a thread do porte usou 9,6–10,1 ms de processador por quadro no build antigo e 9,4–9,6 ms no atual. As mudanças de hoje não deixaram o porte mais lento. Os 10,7 ms vistos antes eram de um trecho mais pesado (4.800 desenhos por quadro), a que o build atual chega antes porque começa mais rápido. O custo cresce com o número de desenhos: uns 2 microssegundos de processador por desenho (640 desenhos: 3,3 ms; 3.600: 9,5 ms; 4.800: 10,7 ms).
- Ferramenta nova de teste: `--cpu_samples=1000 --cpu_samples_at=50`. A partir do segundo 50, ela olha mil vezes por segundo onde está a thread que lê os comandos do jogo. No fim da rodada, escreve no log as funções onde a thread mais estava (o tempo dela mesma e o tempo contando tudo o que ela chamou, em ms por quadro) e os lugares do código do jogo onde ela mais estava, com quem os chamou. As pilhas inteiras vão para `local\captures\cpu-samples.txt`. O medidor do próprio Windows precisa de administrador; esta ferramenta não precisa.
- O que a ferramenta achou: a "olhada na memória inteira" (perguntar ao Windows quais páginas, dos 3,6 GB de memória do jogo, foram escritas desde o quadro anterior; leva de 2,1 a 2,8 ms) devia correr numa thread auxiliar enquanto o jogo prepara o quadro seguinte. Mas desde 18/11, quando o fim do quadro deixou de esperar a placa, ela começava logo antes do último lote do quadro, e esse lote esperava por ela na hora: 1,9 ms parado em todo quadro. Um teste à parte mostrou que dividir essa pergunta entre várias threads não adianta, porque o Windows responde uma de cada vez (com 1, 2, 4 ou 8 threads, sempre de 2,1 a 2,8 ms).
- Agora ela começa depois do último lote e corre enquanto a imagem vai para a janela e o jogo prepara o quadro seguinte. Medido no túnel com combate (save 06, `--vblank_hz=240`): a espera por ela caiu de 1,8–2,0 para 0,4–0,6 ms por quadro, o tempo do porte por quadro caiu de 1,2 a 1,4 ms, e o quadro ficou de 0,3 a 1,0 ms mais curto (no trecho mais pesado, de 14,9–15,7 para 14,0–14,5 ms). Na cidade (save 10, parado, uns 4.700 desenhos por quadro), contra o build antigo: o quadro passou de 15,3–16,1 para 14,8–15,1 ms.
- Por que o quadro não caiu tudo o que o porte economizou: depois de entregar o quadro, o jogo espera a placa terminar tudo o que foi mandado. É um laço que relê um contador escrito pela placa, com pausas de 50 microssegundos; a ferramenta achou esse laço no código do jogo. Como o porte agora devolve o controle mais cedo, uma parte do ganho virou espera pela placa. Daqui em diante, cada milissegundo a menos no porte vira quase um milissegundo a menos no quadro, enquanto a placa acompanhar.
- Para onde vai o tempo hoje no combate (14,3 ms por quadro):
  - 11,7 ms com o porte tratando os comandos do jogo:
    - desenhos: 6,2 ms, dos quais 3,0 escolhendo os programas de pixel;
    - olhar a memória: 2,4 ms, metade disso dentro do próprio Windows;
    - programas de computação: 1,9 ms;
    - driver da placa: uns 3 ms.
  - 1,3 ms com o jogo esperando a placa.
  - 1 ms com o jogo trabalhando.
- Conferido: teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 19/11/2026 — Traduções dos programas de vértice guardadas também: a cena aparece inteira de uma vez
- Faltavam as traduções dos programas de vértice, que ainda faziam uns 4.300 desenhos esperarem na carga da cidade. Agora elas também são guardadas em `local\cache\<nome>\translations`, com um nome que junta o código do programa, o código da rotina que ele chama para ler os vértices (até o retorno dela), os formatos dos dados que ele lê e a marca do executável do porte.
- Medido na cidade (save 10), duas rodadas seguidas: na segunda, na janela da carga, esperou 1 desenho por programa de vértice (eram 4.347), nenhum por programa de pixel (eram 3.090), nenhum por textura e nenhum por pipeline; 893 traduções de vértice, 948 de pixel e 976 pipelines vieram do que a rodada anterior guardou. Da segunda vez em diante, a cena aparece inteira de uma vez.
- Com `--translator_check=1` ou `--shader_dump=1` os programas de vértice são sempre traduzidos de novo (a conferência precisa da tradução feita na hora).
- Conferido: rodada no save 06 com a camada de validação do Vulkan usando as traduções guardadas (zero mensagens); teste da caixa (`tools\flicker_test.ps1`) com PASS.

### 19/11/2026 — Traduções dos programas de pixel guardadas entre execuções
- Mesmo com os pipelines guardados, na primeira vez de cada execução os desenhos ainda esperavam a tradução dos seus programas (na carga da cidade, uns 3 mil desenhos esperando programas de pixel). Agora cada programa de pixel traduzido é guardado em `local\cache\<nome>\translations`, com um nome que junta o código do programa, todo o estado de que a tradução depende e uma marca do próprio executável do porte (tamanho e data): qualquer versão nova do porte traduz tudo de novo uma vez, e nunca usa uma tradução de outra versão.
- Medido na cidade (save 10), duas rodadas seguidas: na segunda, 952 das 953 traduções de pixel vieram do que foi guardado e nenhum desenho esperou por programa de pixel (eram 3.061); os pipelines também saíram quase todos prontos (974 guardados usados, 3 feitos na hora). Ainda esperam, na primeira vez de cada execução, as traduções dos programas de vértice e as texturas: os de vértice são o próximo passo.
- O registro final de cada rodada (linha `GPU view:`) agora diz também quantas traduções de pixel e quantos pipelines vieram do que as rodadas anteriores guardaram.
- Conferido: rodada no save 06 com a camada de validação do Vulkan (zero mensagens) e os programas de vértice batendo com o interpretador, já usando as traduções guardadas; teste da caixa (`tools\flicker_test.ps1`) com PASS.

### 19/11/2026 — Pipelines gráficos guardados de uma execução para a outra
- Até aqui, cada pipeline gráfico (a combinação dos dois programas de um desenho com o seu estado) era montado pelo driver na primeira vez que aparecia em cada execução; enquanto isso, o desenho ficava de fora por um ou mais quadros. Numa rodada de 50 s na cidade, 3.294 desenhos esperaram por um pipeline (mais de 3 mil deles numa imagem que o jogo não desenha de novo no quadro seguinte, ou seja, algo que aparece atrasado), e a carga ficou parada 0,7 s montando pipelines.
- Agora cada pipeline montado é guardado em `local\cache\<nome>\graphics`: um registro pequeno com o estado e os nomes dos dois programas já traduzidos, e cada programa uma vez só (vários pipelines usam o mesmo). Na partida seguinte, os ajudantes montam todos esses pipelines enquanto o jogo carrega, sem passar na frente de nenhum trabalho mais urgente, e o desenho que pede um deles o encontra pronto. Os nomes vêm do próprio conteúdo: se o tradutor mudar, o conteúdo muda e o registro antigo simplesmente deixa de ser usado.
- Medido na cidade (save 10), duas rodadas seguidas: na segunda, 975 dos 977 pipelines guardados saíram prontos na partida, os desenhos que esperaram por um pipeline caíram de 3.294 para 11, e a carga não ficou mais parada esperando pipelines. O que ainda faz desenhos esperarem na primeira vez de cada execução é a tradução dos programas (uns 4.400 de vértice e 3.700 de pixel na carga) e as texturas: guardar também as traduções é o próximo passo.
- Conferido: rodada com a camada de validação do Vulkan no save 06 (zero mensagens) com os programas de vértice batendo com o interpretador; teste da caixa (`tools\flicker_test.ps1`) com PASS.

### 19/11/2026 — Instruções novas no tradutor, e o que sobra recusado
- Memória compartilhada do grupo: `ds_write2_b64` e `ds_read2_b64` (dois valores de 64 bits de uma vez, cada um no endereço mais o seu deslocamento, contado em 8 bytes) e as formas `st64` (deslocamento 64 vezes maior), também para valores de 32 bits.
- Divisão exata do processador gráfico, em três passos: `v_div_scale_f32` (prepara a escala), `v_div_fmas_f32` (multiplicação e soma que desfaria a escala) e `v_div_fixup_f32` (confere os casos especiais e entrega o quociente). Para números na faixa normal a escala não é usada, então o porte passa o valor direto, faz a multiplicação e soma comum e entrega a divisão do numerador pelo denominador, que já trata zero, infinito e "não é número".
- O que sobra recusado no censo do jogo inteiro (5 programas, nenhum nas cenas testadas): quatro programas de computação foram escritos na codificação da geração seguinte de placas (um operando que leva uma palavra a mais, e essa palavra aparecia como instrução desconhecida); o porte emula o PS4 comum, que não roda esses programas. E um programa de pixel monta uma lista com um contador global e grava os dados num buffer, o que o tradutor ainda não faz em programas de pixel; liberar só o contador deixaria quem lê a lista lendo dados que não existem, então ele fica de fora de propósito.
- Conferido: dois testes novos no teste de unidade do interpretador (falham sem a mudança e passam com ela; 0 falhas no total); censo com 4 programas de computação recusados em vez de 6, todos pela codificação da geração seguinte; rodada padrão no save 06 com os programas de vértice batendo com o interpretador, zero mensagens da camada de validação e os módulos novos aprovados no `spirv-val`; teste da caixa (`tools\flicker_test.ps1`) com PASS.

### 19/11/2026 — Enfermaria: de onde vem a luz das caixas, e ferramentas novas de teste
- Seguindo a medida do tom (as caixas de papelão à direita da enfermaria saem mais claras e mais brancas que no build antigo): toda a luz que chega nelas vem de um cubo pequeno de luz ambiente (8x8 pontos por face, em números de 16 bits) que o próprio jogo calcula e grava na memória uma vez depois de carregar. Lido como zero, a luz da caixa cai a quase nada; as outras texturas de luz não mudam nada ali.
- O que foi conferido e está certo no porte: o cubo chega inteiro à placa (os 3.072 bytes, reenviados quando o jogo o grava); as seis faces que o jogo grava são todas de um cinza neutro (médias de 0,03 a 0,21); no ponto da caixa, o programa de luz usa a direção da face lateral da caixa, escolhe a face certa do cubo e lê ali 0,079 (cinza). A leitura do cubo (face e posição) segue a convenção do PS4, e o shadPS4 do build antigo lê do mesmo jeito.
- Ou seja: a diferença para o build antigo não vem do cubo, e a causa continua aberta. Como o build antigo não é o PS4, falta uma referência confiável: a foto da enfermaria que o dono mandou concorda com o build antigo, mas não se sabe se ela veio de um vídeo do PS4 ou do próprio build antigo. Até lá, nada foi mudado na luz.
- Ferramentas novas de teste (desligadas por padrão, no README): `--gpu_zero_texture`, `--gpu_dump_texture` e `--gpu_debug_cs` com `--gpu_debug_at` e `--gpu_debug_reg` (o mesmo jeito de ver valores internos que `--gpu_debug_ps`, agora também para programas de computação).
- Conferido (são mudanças no tradutor, mesmo que só ajam com as opções ligadas): rodada padrão no save 06 com os programas de vértice batendo com o interpretador, zero mensagens da camada de validação e os módulos novos aprovados no `spirv-val`; teste da caixa (`tools\flicker_test.ps1`) com PASS.

### 19/11/2026 — Medidas: clarão amarelo da carga e tom da imagem contra o build antigo
- Clarão amarelo no fim da carga (relato de 19/11): não se repetiu no build de hoje. A cor média de cada quadro mostrado, gravada do começo ao fim da carga (`--gpu_watch` na tela inteira): na cidade (save 10) os primeiros quadros da cena são cinza neutros, só com o brilho se ajustando; o mais provável é que o clarão fosse o mesmo defeito das partículas corrigido hoje (uma partícula com brilho absurdo vira um clarão de um instante). No túnel (save 06) aparece outra coisa: quando a cena surge, uma luz vermelha forte no pilar da esquerda se apaga sozinha em cerca de 20 quadros (um terço de segundo). Ainda não se sabe se é do jogo ou do porte; fica para comparar com o build antigo.
- Tom da imagem: fotos do porte na enfermaria (save 01) e no cais (save 03) 95 s depois de abrir, comparadas com as fotos sem DLSS que o próprio teste do build antigo tirou no mesmo momento. O tom geral é o mesmo: o painel de raio X, o lençol e o chão da enfermaria saem com quase a mesma cor no porte, no build antigo e na foto de referência do dono (o lençol, por exemplo, 69/51/56 no porte e 70/51/56 no antigo). A diferença é localizada: as caixas de papelão à direita, iluminadas pela luminária, saem quase brancas no porte (241/211/165) e laranja no build antigo (196/123/64) e na foto do dono (192/110/51); a caixa de cima sai 2,5 a 9 vezes mais clara por canal, e a luz que sobra é mais branca. No cais, o porte sai um pouco mais escuro nas partes mais escuras e igual no resto. Próximo passo: achar, no cálculo de luz do jogo, que luz chega às caixas.

### 19/11/2026 — Tela preta, e não vermelha, enquanto o jogo abre
- O que o dono viu (relato de 19/11, com captura): toda vez que o porte abria, a janela ficava inteira vermelha por 1 a 2 s, com o título "tela de teste", e só depois a abertura seguia. Parecia um erro.
- A causa: antes de o jogo entregar o primeiro quadro, a janela mostrava uma cor de teste que girava com o contador de quadros do jogo (uma sobra dos primeiros marcos, para ver se o jogo estava vivo); no quadro 0 essa cor é exatamente o vermelho da captura.
- Agora a janela fica preta até o primeiro quadro do jogo, e o título diz "carregando" (o contador de quadros continua no título, que basta para ver se o jogo está vivo).
- Conferido com `tools\shots.ps1 -From 1 -Every 1` no save 06: as imagens dos segundos 1 a 3 são pretas (média 0, 0, 0) e o título do segundo 1 é "carregando"; depois vêm as telas do próprio jogo.

### 19/11/2026 — O clarão do tiro carregado e as faixas laranja da fumaça: uma instrução lida errado
- O que o dono viu (relatos de 18/11 e 19/11): o tiro carregado de fumaça (R2) virava um clarão branco que tomava o meio da tela, com manchas pretas dentro; e na cutscene do túnel a fumaça que o Delsin solta saía como faixas laranja largas e claras, onde a referência mostra fumaça escura e sutil.
- A causa: no processador gráfico do PS4, a instrução que lê constantes (`s_load` e `s_buffer_load`, família SMRD) pode trazer, logo depois dela, um número de 32 bits que diz de onde ler. O tradutor de shaders, o interpretador que confere o tradutor e a ferramenta `tools\gcndis.py` não conheciam essa forma: tomavam o número como se fosse um registrador, liam a constante no lugar errado e ainda executavam o próprio número como se fosse uma instrução. Os programas de partículas do jogo usam essa forma para ler as curvas de intensidade; com a curva errada, a conta de brilho (2 elevado a um valor da curva) dava até 10^17. Algumas partículas da fumaça saíam com essa cor, o desfoque do jogo espalhava os pontos e o brilho (bloom) virava o clarão. No jogo inteiro, uns 850 pontos de programas de computação usam essa forma.
- Por que a conferência não pegou: o interpretador errava do mesmo jeito que o tradutor, então os dois concordavam. Agora a conferência dos programas de computação também avisa quando um programa escreve um número absurdo, mesmo que os dois concordem.
- Como foi achado, passo a passo: tirar desenhos até o clarão sumir (era um único desenho, o das partículas de fumaça); medir, com uma ferramenta nova, os valores que o programa de pixel da fumaça recebe (a cor de emissão chegava a 5 x 10^17); seguir esse valor até o programa da simulação que o grava; ler esse programa. O código do shadPS4 (build antigo) confirmou o fato: nessa forma o número é o deslocamento, contado em palavras de 4 bytes.
- Resultado no túnel (save 06) com o R2 segurado: a imagem da cena, que tinha mais de 13 mil pontos acima de 1.000, agora não tem nenhum acima de 100; no lugar do clarão aparece o efeito de fogo e fumaça em volta do Delsin. Na cutscene, as faixas largas sumiram: a jaqueta e o rosto aparecem, com uma labareda e faíscas.
- Ferramentas novas de teste (desligadas por padrão, no README): `--gpu_trace_target`, `--gpu_skip_ps`, `--gpu_debug_ps` com `--gpu_debug_attr` ou `--gpu_debug_reg`, e a tabela de endereços dos programas de computação em `--gpu_trace_buffers`.
- Conferido: teste novo no teste de unidade do interpretador (falha sem a correção, passa com ela; 0 falhas no total); censo do jogo inteiro sem recusa nova (os mesmos 6); rodada padrão no save 06 com 685 de 685 programas de vértice batendo com o interpretador, 210 de computação comparados (162 batem, 48 diferem só em valores que dependem de arredondamento), nenhum número absurdo, zero mensagens da camada de validação e 1.641 módulos aprovados no `spirv-val`; teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 19/11/2026 — Leitura do pixel vizinho no tradutor, e o tiro carregado nos testes
- O tradutor de shaders passou a entender `ds_swizzle_b32` nos programas de pixel. Na placa do PS4, os pixels são pintados em grupos de 2x2, e essa instrução deixa um pixel ler um valor do vizinho do grupo (é assim que efeitos suaves, como fumaça e desfoque, medem quanto um valor muda de um pixel para o outro). No Vulkan não há leitura direta do vizinho dentro de um programa de pixel; o valor do vizinho é montado com as derivadas da placa (a diferença entre os pixels do grupo), o que dá o mesmo número até o último ou penúltimo bit. Com isso, 10 dos 11 programas de pixel que o censo mostrava como recusados passam a ser traduzidos; no jogo inteiro sobram 6 recusados (1 de pixel, 5 de computação).
- Opções novas de teste, para o relato do dono sobre o tiro carregado: `--pad_r2_every=10` segura o R2 sozinho a cada 10 s, por `--pad_r2_ms=4000` milissegundos (padrão 3000). No túnel (save 06) o defeito aparece em toda rodada: durante cada R2 seguro o meio da imagem fica todo branco (média 255 de 255 na área observada, contra uns 88 fora disso).
- O que já se sabe do clarão (causa ainda não provada): no fim do quadro, a imagem da cena (antes do brilho e do tom final) tem uns 9.200 pixels acima de 1.000, muitos no maior valor que o formato guarda (65.504); o brilho do jogo (bloom) espalha esses pixels pela tela. Eles ficam no canto de cima à esquerda, dentro de um quadrado de 1024x1024, e todo quadro tem etapas quadradas desse tamanho (mapas de sombra, que só deveriam gravar profundidade) que o porte registra com a imagem da cena como destino de cor. A suspeita é que o porte esteja pintando cor de etapas que no PS4 não gravam cor. É o próximo passo.
- Na cutscene do túnel (uns 38-40 s do save 06), um único desenho de partículas de fumaça clareia a cena mais de dez vezes no ponto medido. O programa de vértice dele lê duas texturas, e o tradutor hoje dá zero para leituras de textura em programas de vértice; fica para depois do clarão.
- Conferido: o programa novo passa no `spirv-val`; rodada padrão no save 06 com 700 de 700 programas de vértice batendo com o interpretador, 223 de computação comparados (186 batem, 37 diferem só em valores que dependem de arredondamento), zero mensagens da camada de validação e 1.689 módulos aprovados no `spirv-val`; teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 19/11/2026 — Capturas nas rodadas de teste, e a esquina da cidade conferida
- Ferramenta nova, `tools\shots.ps1`: roda um save de teste e guarda imagens do que a janela do porte mostra, em segundos escolhidos (`-At 30,50,66`) ou de tantos em tantos segundos (`-From 20 -Every 5`), em `out\<nome>-<segundo>.png`. Motivo (observação do dono): as rodadas de combate mediam só travadas e não guardavam imagem, então um defeito de imagem passava sem ser visto. A imagem é pedida à própria janela do porte; nada mais que esteja na tela entra nela.
- Relato do dono (18/11): na cidade, janelas "sem fundo" (pretas) e carros brancos. Conferido no save de teste 10, que carrega na mesma esquina (loja "Poem Tree"): no build de hoje as janelas do prédio de pedra aparecem acesas e os carros com cor, tanto com tudo guardado (aos 30, 50 e 66 s) quanto numa primeira partida de todas (cache novo: a primeira imagem da cena, depois do aviso "preparando os desenhos da cena", já vem inteira). A imagem do relato era de antes da correção de 18/11 que só mostra a cena quando ela está inteira, ou de uma versão anterior.
- Ainda aberto nessa esquina, à espera de comparação com o build antigo no mesmo ponto: vidros escuros no prédio branco da esquerda e nos prédios do fundo, céu e névoa muito brancos, pingos de chuva como discos brancos opacos, asfalto muito preto.

### 19/11/2026 — Três instruções novas no tradutor
- O tradutor de shaders passou a entender `v_bfrev_b32` (inverte a ordem dos bits de um número) e as somas e subtrações "com vai-um" `s_addc_u32` e `s_subb_u32` (a metade de cima de uma conta de 64 bits). Com isso, dois dos programas que o censo de 18/11 mostrou como recusados passam a ser traduzidos: um de pixel e um de computação. No jogo inteiro sobram 16 recusados (11 de pixel, 5 de computação), contra 18.
- Opções novas para o censo: `--scan_dump_a=N` e `--scan_dump_b=N` (o nome do programa, em decimal) gravam a tradução desses programas em `local\captures\spirv-packs`, para passar no `spirv-val`.
- Conferido: os dois programas novos passam no `spirv-val`; rodada padrão no save 06 com 693 de 693 programas de vértice batendo com o interpretador, 205 de computação comparados (165 batem, 40 diferem só em valores que dependem de arredondamento), zero mensagens da camada de validação e 1.657 módulos aprovados no `spirv-val`; teste da caixa (`tools\flicker_test.ps1`) com PASS nas três rodadas.

### 18/11/2026 — Censo do tradutor sobre o jogo inteiro
- Até aqui só se sabia o que o tradutor de shaders recusa nas cenas que já foram rodadas. Agora `--scan_packs=1 --scan_translate=1` passa pelo tradutor todos os programas dos 1.621 pacotes do jogo, sem placa de vídeo e sem iniciar o jogo (32 s nesta máquina), e lista o que é recusado, programa por programa e somado por motivo. O código dos recusados fica em `local\captures\refused-packs` para estudo com `tools\gcndis.py`.
- Resultado na versão 1.07 (10.374 programas, o mesmo total contado em 16/11): de 8.049 programas de computação, 6 recusados; de 1.986 de pixel, 12 recusados; dos 339 de vértice, 30 traduzem inteiros e 309 param na chamada da rotina que busca os vértices (ela vem da memória do jogo, não é recusa; só o trecho antes da chamada é conferido).
- O que falta, no jogo inteiro: nos programas de pixel, `ds_swizzle_b32` (10 programas: leitura do valor do pixel vizinho, usada para derivadas), `ds_append` (1) e `v_bfrev_b32` (1); nos de computação, `v_div_scale_f32` (2), `ds_write2_b64` (1), `s_addc_u32` (1) e um operando de número 249 que leva uma segunda palavra e que nenhuma tabela lida até agora nomeia (2). São os próximos itens do tradutor (README).
- Tamanho das traduções: 229,6 milhões de palavras de SPIR-V para os programas de computação (28,5 mil por programa, em média), o que explica boa parte dos 118 s de preparo da primeira partida.

### 18/11/2026 — O porte não espera mais a placa no fim de cada quadro
- Até aqui, no fim de cada quadro o porte parava até a placa de vídeo terminar tudo, e só então começava o quadro seguinte. No túnel a placa trabalha uns 11 ms por quadro e o porte 3 ms: os dois se revezavam em vez de trabalhar juntos, e o quadro levava 14,5 ms.
- Agora a cópia da imagem para a janela é gravada junto com os últimos comandos do quadro e vai para a placa sem espera; a janela mostra a imagem quando a placa chega lá. O porte segue direto para o quadro seguinte e só espera o quadro anterior a este, ou seja, a placa nunca fica mais de um quadro atrás.
- O que precisou mudar para isso: os buffers de trabalho (páginas a caminho da placa, índices e argumentos dos quadriláteros) viraram duas metades, uma por quadro em andamento; as listas do que cada lote escreve na memória do jogo são liberadas por quadro; as escritas que avisam o jogo de que "a placa chegou até aqui" passam a ser feitas quando os lotes anteriores a elas terminaram (antes, só quando tudo terminava); a janela ganhou um rodízio de semáforos (a validação do Vulkan acusou o reuso do mesmo semáforo antes de a placa usá-lo).
- Medidas com `--vblank_hz=240`, mesmo trecho da cena nos dois modos. Túnel: de 14,1–14,9 para 12,6–13,4 ms por quadro (de 69 para 77 quadros por segundo); o limite agora é só o trabalho da placa (11,5 ms). Cidade andando: de 65–68 para 74–76 quadros por segundo.
- Quando alguma coisa precisa ler o quadro pronto (salvar imagem, sondas, rastreios, comparações com o interpretador), o fim de quadro antigo continua valendo sozinho. O teste do pisca-pisca passou a funcionar no modo novo: a parte observada da imagem é lida junto com o quadro e conferida um quadro depois.
- Conferências: teste do pisca-pisca `PASS` nos dois modos (no novo, 4.348 de 4.348 quadros pelo caminho novo); validação do Vulkan com 0 mensagens no túnel com combate; combate e cidade sem nenhum quadro acima de 50 ms; a imagem da janela confere com a do modo antigo. `--gpu_frame_ahead=0` volta ao fim de quadro antigo.
- O padrão do ritmo continua 60 por segundo (o do PS4): para passar disso, `--vblank_hz=240` (ou `vblank_hz=240` no arquivo `local\ssn.cfg`).

### 18/11/2026 — Velocidade acima de 60: opção de ritmo e o fim de quatro esperas por quadro
- O porte marcava o ritmo dos quadros em 59,94 por segundo fixos (o do PS4). Opção nova `--vblank_hz=N` (padrão 60, que continua sendo o do PS4): com 240, como o dono usa no build antigo, o jogo desenha quantos quadros conseguir. O jogo tira o tempo entre quadros do próprio relógio, então não acelera.
- Medido com 240 no túnel: a tela de carregamento vai a 144 quadros por segundo, mas a cena ficava entre 59 e 65. O limite é o tempo do próprio porte: de 14,6 a 16,4 ms por quadro, dos quais 1 ms é do jogo, uns 11 ms são trabalho da placa e 7,8 ms eram o porte parado esperando a placa quatro vezes por quadro.
- Essas quatro esperas vinham de cópias que o jogo pede à placa no meio dos comandos, todas de contadores das partículas: zerar o contador do "armazém global" da placa, copiá-lo para a memória (4 bytes) e copiar a contagem de cada sistema de partículas do buffer dele para uma tabela (umas 40 cópias de 4 bytes). O porte fazia essas cópias no processador, e para isso esperava a placa terminar tudo o que tinha sido enviado.
- Agora a própria placa faz essas cópias, na ordem em que aparecem nos comandos, sem ninguém esperar. O destino na memória do jogo é escrito nos dois lugares (na cópia da placa e nas páginas do jogo), e uma página do jogo que encoste num destino desses não é levada para a placa antes de a cópia ter rodado. `--gpu_card_copies=0` volta ao comportamento antigo.
- A regra de quem faz cada cópia (acertada no mesmo dia, depois de um primeiro corte por tamanho): a placa faz as que mexem no armazém global e as que saem de um trecho de memória que ela mesma ainda vai escrever (os bytes ainda não existem nas páginas do jogo). As outras o processador faz na hora, sem esperar a placa, desde que nada pendente toque nos bytes lidos ou escritos (nem escrita da placa, nem escrita dos comandos ainda retida); basta mandar antes para a placa o que já estava gravado. É o caso de 4 cópias de 320 a 1.408 bytes por quadro (dados que o jogo preenche e os programas das partículas leem) e das cópias que montam texturas na carga. Só quando há algo pendente nos bytes vale a espera antiga.
- Resultado no túnel: as esperas no meio do quadro sumiram (zero esperas por cópia) e o quadro passou a 14,0 ms (71 por segundo). O ganho ainda é pequeno porque o tempo foi parar na espera do fim do quadro: a placa leva uns 11 ms por quadro e o porte só começa o quadro seguinte quando ela termina. Tirar essa espera é o próximo passo (README). Um experimento sem essa espera (e sem mostrar a imagem) deu 12 ms por quadro no mesmo trecho da cena (83 por segundo), com o mesmo gasto de processador (3,1 ms por quadro dentro do porte).
- Cuidado ao medir: comparar "o último trecho" de duas rodadas engana, porque a rodada mais rápida chega antes às partes pesadas da cena. O log de tempos agora diz também quanto de processador a thread do porte usou por quadro e o tamanho das listas internas.
- Conferências: validação do Vulkan com 0 mensagens (túnel com combate, 90 s); teste do pisca-pisca `PASS`; imagens do cais no mesmo segundo com e sem a mudança diferem em média 0,4 nível de 255 (a mesma rodada, 20 s depois, difere 2,8: a névoa e a água se mexem).
- Ferramenta: `--gpu_copy_trace=35` lista, a partir do segundo 35, as próximas 60 cópias dos comandos (de onde, para onde, quantos bytes, quem fez).

### 18/11/2026 — A cena só aparece quando está inteira (objetos surgindo um a um na carga)
- Relato do dono: quando um save carrega, a cena aparece ainda sendo montada, com os objetos surgindo um a um ("não carrega como um jogo deveria").
- Causa, medida antes de mexer: um desenho cujo programa ou pipeline ainda está sendo feito pelas threads auxiliares é deixado de fora (o jogo não espera, para não travar). Na carga de uma cena são milhares de uma vez. Túnel, com tudo já guardado pelo driver: os 4 primeiros quadros da cena saíam com 4.963, 3.046, 1.478 e 249 dos cerca de 5.350 desenhos de fora. Na primeira vez de todas (driver compilando tudo), a cena levava uns 6,5 s para se completar, com o jogo já rodando.
- Mudança: um quadro com muitos desenhos de fora (um oitavo ou mais, e pelo menos 48, esperando programa ou pipeline) não é mostrado; o jogo fica parado no fim desse quadro enquanto todos os núcleos terminam o que falta, e isso segue até um quadro vir praticamente inteiro (menos de 16 de fora). A tela fica com a imagem anterior (a de carregamento) e o título da janela diz "preparando os desenhos da cena: N de M" quando demora.
- Medidas, túnel: com tudo guardado, os 4 quadros incompletos deixam de ser mostrados e não há espera perceptível; na primeira vez de todas, a espera soma 6,0 s e a cena aparece inteira, e depois disso foram 100 s de combate sem nenhum quadro acima de 50 ms. Cidade andando, com tudo guardado: 5 quadros escondidos na carga e 50 s sem nenhum quadro acima de 50 ms.
- O que não muda: poucos desenhos de fora no meio do jogo (um objeto novo ao longe, um efeito visto pela primeira vez) continuam aparecendo com atraso, sem parar o jogo: 3 quadros com tudo guardado; uma fração de segundo na primeira vez de todas. Para acabar com isso falta guardar entre as partidas o que cada pipeline de desenho precisa e preparar tudo na partida (próximo passo no README).
- Conferido que nada se perde de vez: as imagens que ficam mais de um quadro sem os desenhos são duas de sombra que o jogo desenha em quadros alternados e uma cadeia de imagens pequenas desenhada a cada 8 quadros; não apareceu nenhuma imagem desenhada uma única vez.
- O log agora diz, a cada 10 s e no fim, quantos desenhos ficaram de fora e por quê (programa de vértice, programa de pixel, pixels de textura, pipeline), e lista os quadros com 16 ou mais de fora. `--gpu_draw_hold=0` volta ao comportamento antigo.
- Conferências: validação do Vulkan com 0 mensagens (cidade); teste do pisca-pisca `PASS`.

### 18/11/2026 — Travada na primeira vez de cada efeito: tudo pronto antes do jogo começar (segunda parte)
- Pedido do dono: "se um jogo roda, ele deve rodar sem travar; a ideia é esses programas já estarem feitos previamente". A primeira parte (entrada abaixo) achava os programas na memória do jogo quando a fase carregava. Agora o porte lê os programas direto dos arquivos do jogo, antes de o jogo começar.
- O que os arquivos trazem: os 1.621 pacotes de shaders (`*.xpps`, 21,7 GB) guardam o código de cada programa de computação e, numa tabela à parte, os registradores de cada disparo dele (tamanho do grupo de threads e afins). Nada na tabela diz onde está o código, mas as duas listas estão na mesma ordem e os tamanhos batem par a par; isso foi conferido em todos os pares dos 326 pacotes que têm programas de computação (nenhum pacote recusado). São 37.069 programas, 8.049 diferentes.
- Na primeira partida o porte lê os pacotes (21 s) e prepara os 8.049 programas (118 s nesta máquina), com o título da janela dizendo o andamento ("lendo os arquivos do jogo", depois "preparando os efeitos: N de M"). Isso acontece uma vez só; nas partidas seguintes o preparo leva 1 segundo.
- Conferência de que os programas preparados são os que o jogo pede: os registros de cache feitos a partir dos arquivos têm exatamente o mesmo nome dos que o jogo gerou ao rodar (túnel e cais, quatro rodadas): dos programas sem textura, nenhum ficou de fora.
- Programas que leem textura (97 dos 8.049): o tipo da textura só é conhecido na hora do disparo. O porte prepara com o palpite "todas de duas dimensões", que acerta 13 dos 15 que as cenas testadas usam. Os dois que sobram (o de iluminação, que tem variantes, e um que lê uma tabela de uma dimensão) são feitos no primeiro uso, nos primeiros segundos da primeira cena, e ficam guardados dali em diante.
- Medida a frio (nada guardado, driver obrigado a compilar tudo), túnel, combate com todos os ataques apertados sozinhos: depois que a cena abre, 240 s seguidos sem nenhum quadro acima de 50 ms. Nos primeiros 4 s da cena, 2 quadros esperaram o programa de iluminação (0,4 s cada), só nessa primeira vez. Antes de qualquer mudança eram 59 quadros e 26,5 s de espera em 150 s.
- Segunda partida (tudo guardado): preparo de 1,0 s e nenhum quadro acima de 50 ms em 80 s de combate.
- A busca na memória do jogo (primeira parte) agora só liga se os arquivos do jogo não puderem ser lidos: a varredura que ela fazia a cada 10 s deixava um quadro de 55 a 60 ms a cada 10 s exatos (medido: com ela, 13 quadros lentos em 130 s; sem ela, zero).
- Conferências: validação do Vulkan com 0 mensagens; teste do pisca-pisca `PASS`. Atenção ao teste do pisca-pisca: na primeira vez com um cache novo ele cai em cima do preparo único e acusa falta de quadros; é só rodar de novo.
- Ferramentas: `--scan_packs=1` lê os pacotes e grava os registros sem abrir janela nem iniciar o jogo (diz quantos programas achou); `--gpu_pack_programs=0` desliga a leitura dos arquivos.
- Falta: os pipelines de desenho (objetos aparecendo um a um na carga) e encurtar os 118 s da primeira vez.

### 18/11/2026 — Travada na primeira vez de cada efeito: programas prontos antes do uso (primeira parte)
- Relato do dono: no túnel, quase toda vez que um efeito novo de fumaça aparecia, o jogo travava forte; com uma ult nova, a mesma coisa; depois da primeira vez não travava mais. Conferido antes de mexer: ele jogava o build antigo, e o cache desse build ganhou 636 programas novos durante a sessão de 17/11, em rajadas (181 num único minuto). É trabalho feito no primeiro uso e guardado depois.
- O porte tinha o mesmo defeito. Medida a frio (nada guardado: pasta de cache vazia e driver obrigado a compilar tudo), túnel, 150 s, com os botões de ataque apertados sozinhos: 59 quadros acima de 50 ms, 28,6 s parado, dos quais 26,5 s esperando pipelines de computação, espalhados pela rodada inteira (pior quadro: 2 s).
- O que o jogo sabe e o porte não usava: ao carregar uma fase, o jogo preenche na memória dele um registro para cada programa de computação, com os sete registradores de um disparo (endereço do código, tamanho do grupo de threads e afins). É tudo de que a tradução depende quando o programa não lê textura.
- Mudança: uma thread em segundo plano acha esses registros (procura código de computação novo nas páginas que o jogo escreveu e, logo depois, varre a memória própria do jogo, cerca de 0,2 s por varredura) e manda cada programa novo para as threads auxiliares. No fim do quadro o jogo espera até todos ficarem prontos, com o título da janela dizendo "preparando os efeitos: N de M"; enquanto espera, mais núcleos ajudam.
- Medidas com a mudança, mesma rodada a frio estendida a 300 s: uma espera de 75 s na carga (4.546 programas; a cena tem 4.681 sem textura e o jogo usou 355), três esperas de cerca de 1 s, e depois 2,4 s de espera por pipeline em 5 quadros nos 200 s seguintes; dos 130 s em diante, nenhuma. Com o cache do driver já cheio, a espera da carga é de 1,1 s.
- O que sobra (as 5 travadas): programas que leem uma textura e programas de pacotes que o jogo carrega e usa no mesmo instante. E a espera de 75 s da primeira vez é longa. As duas coisas têm caminho: os arquivos do jogo trazem código e configuração de todos os programas de computação, então dá para preparar tudo antes de qualquer fase carregar (próximo passo no README).
- Sem a espera (só segundo plano) o resultado piora enquanto a fila está cheia (42 s de espera), porque o que o jogo precisa na hora disputa com a fila; por isso a espera fica ligada.
- Ferramentas: `tools\hitches.py` (soma as travadas de um log por causa; sai com erro se algum quadro esperou mais de 30 ms por pipeline de computação), `--pad_attack_every`, `--gpu_cache_name`, `--gpu_scan_programs`, `--gpu_scan_hold`. Os scripts de teste agora se recusam a rodar quando outro programa está usando a placa de vídeo (um jogo aberto estraga as medidas e seria atrapalhado por elas).
- A rodada de validação do Vulkan e o teste do pisca-pisca, que ficaram pendentes aqui (a placa estava ocupada), foram feitos junto com a segunda parte (entrada acima): 0 mensagens e `PASS`.

### 18/11/2026 — A luz calculada pela placa ia para uma imagem de 8 bits
- O jogo usa o mesmo bloco de memória para várias imagens ao longo do quadro. No endereço `0x10fdde0000` ficam, com o mesmo tamanho, a imagem de luz em ponto flutuante de 16 bits (escrita pelo programa de computação que ilumina a cena) e, mais tarde, a imagem final de 8 bits. O porte escolhia a imagem só pelo endereço e pelo tamanho, ficando com a desenhada por último: o programa de iluminação gravava a luz na imagem de 8 bits. Todo valor pequeno (sombra, interior) virava zero ou um degrau de 1/255.
- Agora, entre as imagens do mesmo endereço e tamanho, a textura fica com a que tem o formato dela; e um programa de computação que escreve numa textura de outro formato ganha uma imagem própria. Sem imagem do mesmo formato, vale a regra antiga (é assim que a profundidade é lida como número).
- Como foi achado: uma sonda nova mostra o que um programa de computação deixou num ponto logo depois de rodar; ela mostrou a luz saindo numa imagem de formato de 8 bits.
- Medido: no cais, o tanque grande na sombra passou de 83% para 95% do brilho do build antigo, e o guindaste subiu nos tons escuros; na enfermaria aparecem detalhes que antes eram pretos (vigas do teto, moletom, cortinas). Conferência do tradutor no save 06 sem nenhuma mensagem de validação (685 programas de vértice batem, 1.648 módulos aprovados); teste do pisca-pisca `PASS`.
- Ainda em aberto: o piso do cais na sombra (67% do build antigo) e, na enfermaria, caixas e mesa mais claras e lavadas que no build antigo. Descartado por medida: a espera entre programas de computação e os dois atalhos de tradução de computação não mudam o resultado. A tabela de cores 3D de 32×32×32 que a enfermaria usa está na memória do jogo e é suave (não explica a diferença).
- Os saves de cena também abrem no porte: a cena do caderno (save 11) aparece com legenda e os vídeos desenhados da Fetch (saves 17 e 31) tocam.

### 18/11/2026 — Céu e sombras: o que foi medido
- "Céu em manchas" (anotado em 16/11 a partir de capturas): não é defeito do porte. Medido na imagem final: trechos iguais têm em média 2,8 pixels e mais de 80% dos degraus mudam de sentido, ou seja, o ruído fino que o jogo aplica está lá; ampliado duas vezes, o céu é liso. As manchas apareciam só no visualizador usado para olhar as capturas, que reduz as cores da imagem. O mesmo vale para as fotos do F7 do build antigo.
- Comparação por regiões da mesma vista do cais (build antigo × porte, mediana do brilho de 0 a 255): tanque pequeno ao sol 130 × 128, árvores 109 × 110, céu 201 × 207; piso na sombra 27 × 18, tanque grande 43 × 36, guindaste 52 × 45. As áreas claras batem; as sombras saem mais escuras no porte. Causa ainda não achada (item no README).
- Ferramentas: o rastreio das etapas mostra a camada quando ela não é a primeira (`/layer N`); `--gpu_dma_census=1` lista as cópias de memória de 1 MiB ou mais pedidas à placa (no cais não há nenhuma; as cópias menores montam os atlas de partículas a partir dos arquivos).

### 18/11/2026 — O relógio da placa que o jogo lê
- O jogo carimba o começo e o fim da etapa das partículas e do quadro inteiro com o "contador de desempenho" da placa e, quando a etapa parece demorada, passa a desenhar as partículas numa imagem com metade ou um quarto do tamanho. Ele faz a conta com 800 MHz, o relógio do núcleo da placa do PS4, número que está fixo no código dele. O porte entregava o contador do processador do PC (4,7 GHz nesta máquina), e todo intervalo parecia 5,9 vezes maior.
- Agora o "contador de desempenho" anda a 800 MHz e o "relógio da placa" conta nanossegundos (os fatos vêm do código do build antigo e da análise do executável; a conversão é escrita aqui).
- Medida, com a opção nova `--gpu_watch_word` no endereço do nível de resolução das partículas (cidade parada, save 10, 60 s): com o relógio antigo o nível saiu de zero em 2 de 3.600 quadros; com o novo, em nenhum. O nível geral de qualidade do jogo ficou em zero nos dois casos. O efeito deve ser maior em cenas com muitas partículas; falta medir numa luta.

### 18/11/2026 — Faixas sobre a cena e Delsin "transparente": corrigidos
- Sintoma: em algumas vistas do cais aparecia uma placa clara e semitransparente por cima do Delsin e da caixa azul, com riscos horizontais que atravessavam a tela; o Delsin parecia meio transparente.
- Como foi achado: a sonda por etapa mostrou que a faixa nasce no desenho das partículas (a névoa sobre a água), não na água nem no reflexo. Três defeitos se somavam:
  1. **Atlas de partículas lido só pela primeira camada.** No carregamento o jogo desenha as 189 figuras de 64×64 das partículas (e os níveis menores), cada camada como uma imagem própria, no endereço da camada; depois lê tudo como uma textura só, em camadas. O porte guardava 189 imagens soltas e a leitura enxergava só a primeira: toda partícula saía com a figura errada. Agora imagens do mesmo tamanho e tipo, desenhadas uma depois da outra na memória, são camadas de uma única imagem (que cresce guardando o que já foi desenhado), e a leitura de uma camada pelo endereço dela também funciona.
  2. **Interpolação "em linha reta na tela".** O programa de pixel das partículas pede dois tipos de peso de interpolação: o comum (reto em 3D) e o linear na tela, que ele usa para a posição na tela e a profundidade já divididas no programa de vértice. O tradutor tratava os dois como o comum. Em quadriláteros pequenos não muda nada; numa folha de névoa grande e inclinada, o teste de profundidade da própria névoa lia o ponto errado da tela, e ela aparecia na frente do que devia escondê-la. Agora o tradutor reconhece os pesos lineares (bits 4 a 6 do `SPI_PS_INPUT_ENA`) e declara o atributo sem correção de perspectiva.
  3. **Mistura de duas cores.** O cais usa a mistura em que o programa de pixel entrega uma segunda cor (fatores 15 a 18 do `CB_BLEND0_CONTROL`: o que está atrás é multiplicado por essa cor). O porte contava a segunda cor como zero, e esses desenhos cobriam o fundo em vez de escurecê-lo. Agora a segunda cor sai do programa (o que ele exporta para o alvo 1) e a placa de vídeo faz a mistura.
- Prova: a mesma vista gravada com cada correção desligada e ligada (`--gpu_linear_attributes=0`, `--gpu_layers_by_address=0`, `--gpu_dual_source=0`): a placa some, o Delsin fica opaco e a névoa fica só sobre a água. Conferência do tradutor no save 06: 692 programas de vértice batem com o interpretador, as diferenças de computação são todas da classe de arredondamento, zero mensagens da camada de validação e 1.644 módulos aprovados pelo `spirv-val`. Teste do pisca-pisca: 3 rodadas, `PASS`.
- Os três saves novos da cidade (32, 33 e 34 do F7) abrem no porte e mostram a cena (telhado no entardecer, telhado vermelho, mercado noturno).
- O rastreio de desenhos (`--gpu_trace_pass`) agora mostra também o registro de mistura do alvo 0.

### 18/11/2026 — Pisca-pisca da caixa do cais: corrigido
- Sintoma (relato do dono em 16/11): com a câmera parada, a caixa de papelão da carroça do cais escurecia por dois quadros e voltava, em rajadas.
- Como foi achado, por medida e não por palpite: uma sonda registrou, por 400 quadros seguidos, o valor que cada etapa do quadro deixa num ponto da caixa. Nos quadros ruins a primeira etapa diferente é a que desenha os objetos da cena, e só na imagem da luz ambiente. A caixa recebe essa luz de uma tabela com uma linha por objeto; os dados da caixa e da tabela estavam certos, iguais na memória do jogo e na cópia da placa, em todos os quadros. O que mudava nos quadros ruins era só o número da linha: o jogo renumera os objetos de vez em quando, e a caixa caía ao lado de um objeto com outra luz.
- Causa: o número da linha vai do programa de vértice para o de pixel como um valor em ponto flutuante interpolado no triângulo. O PS4 interpola como P0 + (P1 − P0)·i + (P2 − P0)·j, então um valor igual nos três cantos chega exato. A placa do PC interpola de outro jeito e pode entregar 123,99999 no lugar de 124; cortado para inteiro, vira 123, a linha do objeto vizinho. Quando o vizinho tem luz parecida ninguém vê; quando não tem, a caixa pisca.
- Correção no tradutor de shaders: num programa de pixel, quando um atributo interpolado é convertido direto para inteiro, o valor que está a menos de 1/4096 de um número inteiro vira esse inteiro antes da conversão. Vale só para esse caso (o atributo como chegou, convertido para inteiro).
- Prova: o teste novo `tools\flicker_test.ps1` (câmera parada diante da caixa, 75 s por rodada) deu zero quedas de brilho em três rodadas seguidas; com `--gpu_whole_attributes=0` o defeito volta (208 quedas em 2.720 quadros). Conferência do tradutor no save 06: 669 programas de vértice batem com o interpretador, 201 programas de computação comparados (38 diferem, todos só em valores que dependem de arredondamento), zero mensagens da camada de validação e 1.602 módulos aprovados pelo `spirv-val`.
- Hipóteses descartadas no caminho, cada uma por medida: texturas reenviadas, oclusão, números de ajuste que chegariam atrasados à placa (iguais no jogo e na placa em 600 quadros) e os pontos de espera da fila de comandos.
- Ferramentas novas de diagnóstico: `--gpu_probe_frames`, `--gpu_probe_ps`, `--gpu_probe_card`, `--gpu_probe_table`, `--gpu_probe_index`; `--shader_dump=1` agora guarda também o código de máquina dos programas de vértice e de pixel em `local\captures\gcn\` (para o `tools\gcndis.py`).
- Também lido nesta data: a pesquisa do histórico do build antigo e das imagens do PS4 (feita em 16/11). Três causas concretas para os outros defeitos de imagem ficaram anotadas no README (mistura de duas cores, relógio da placa, faixas do reflexo). No PS4 o Delsin é sempre opaco, o céu não tem faixas e não há pisca-pisca no cais.

### 18/11/2026 — Pisca-pisca: teste que decide e ferramentas de medida
- Teste novo, que roda por comando: `--gpu_watch_x/y/w/h` registra a cada quadro a cor média de um pedaço da imagem final, e `tools\watch_dips.py` conta os quadros em que o brilho sai mais de 2 níveis e volta (o pisca-pisca que o dono viu na caixa de papelão do cais). Provado nos dois sentidos: no estado atual acusa 256 quedas em 2.686 quadros (9,5%), quase sempre de 2 quadros seguidos, de 3 a 10 níveis; numa rodada com toda a memória do jogo olhada antes de cada lote (`--gpu_sync_whole_always=1`) dá zero. Mudanças lentas da cena (nuvem, exposição) não contam.
- Outras ferramentas publicadas, todas desligadas por padrão: `--gpu_watch_textures=1` (texturas reenviadas), a auditoria de `--gpu_sync_whole_always=1` (páginas que as olhadas normais perderiam), a contagem das esperas que o jogo põe na fila de comandos (`WAIT_REG_MEM`: cerca de 15 por quadro no cais, quase todas ainda não atendidas quando o leitor chega nelas) e `--gpu_honor_waits=1` (teste: esperar nelas trava o quadro, porque a marca esperada é escrita pela própria fila, mais tarde).
- Já descartados como causa do pisca-pisca da caixa: texturas (só 4 de ruído são reenviadas) e oclusão (nenhuma consulta no cais).

### 17/11/2026 — F7: som que dá para ouvir
- O F7 continuava guardando os saves (pastas 11 a 23 de hoje), mas o aviso era o bipe antigo do Windows (`Beep`), que não tocava no PC do dono. Sem ouvir nada, ele apertava de novo, e cada aperto virava um save a mais.
- Agora o aviso de sucesso é o som escolhido pelo dono, `local\tools\sounds\f7-salvo.mp3` (tirado da pasta Downloads), tocado pelo caminho normal de som do Windows. Sem o arquivo, toca o som de aviso do Windows; em caso de falha, o som de erro do Windows.
- Conferido: o arquivo toca por esse caminho (1,2 s, sem erro). A cópia usada pelo atalho, em `local\tools\save-capture.exe`, foi atualizada.

### 16/11/2026 — O jogo às vezes não abria: corrigido
- Sintoma: em algumas partidas a janela ficava na tela de espera e o jogo não começava; uma vez levou 34 s, outra ficou parado até ser fechado à mão. O relatório de tela congelada de uma dessas partidas mostrou a thread principal do jogo parada dentro de `sceGnmDingDong`, a função que recebe o primeiro trabalho de cálculo.
- Causa: nesse momento a placa é preparada e a janela passa da tela de espera para a imagem do jogo (`Host::Presenter::TakeOver`). A troca pegava primeiro a trava da fila da placa e só depois avisava a tela de espera. Só que a tela de espera desenhava num laço sem pausa (no modo de apresentação que não espera a tela), soltava a trava e pegava de novo em nanossegundos. As travas do Windows não são justas, então a thread do jogo esperava de milissegundos a dezenas de segundos, ou para sempre.
- Correção: o aviso vem antes da trava (a tela de espera confere o aviso a cada volta e para depois de no máximo mais um desenho); a tela de espera desenha cerca de uma vez por atualização da tela, dormindo fora da trava; a espera pelo último desenho dela tem limite de 5 s e aviso no log.
- Uma linha nova no log mede a troca em toda partida. Em 8 partidas seguidas: 0,0 ms de espera (antes, a mediana era 188 ms), a imagem do jogo em cerca de 0,65 s, nenhuma travada.
- A causa foi achada lendo o código, a partir do relatório da partida travada (o ponto exato da espera no Windows indicava trava, não espera pela placa), sem rodar o jogo de novo.

### 16/11/2026 — Imagem do cais comparada com o build antigo; ferramentas de diagnóstico
- O dono relatou pisca-pisca de texturas e luz (uma caixa de papelão numa carroça no fundo do cais) e uma luz estranha em geral. Comparação feita com o build antigo, primeiro pelo código dele, depois por medida:
  - Build antigo sem DLSS (rodado com o script de teste dele, que guarda e devolve os saves do dono; conferido arquivo por arquivo): continua mais suave e menos contrastado que o porte. Então o DLAA não explica tudo.
  - Mas o build antigo desenha o jogo internamente em 1280×720 e amplia para 1080p, mesmo sem DLSS: a medição de luz do próprio jogo nele tem 10×10 blocos, e no porte 15×15, como no PS4 a 1080p. A referência dele é mais macia por natureza.
  - Luz média da cena medida pelo jogo (a função de exposição `0x171610` soma a luminância de cada bloco; lida na memória dos dois programas enquanto rodam o save 03): 0,026 no build antigo e de 0,028 a 0,031 no porte. A cena chega com a mesma luz, e a exposição recebe o mesmo valor.
  - Iguais ao build antigo, conferidos no código dele e no rastreio de um quadro do cais: os campos dos amostradores (filtros, níveis, viés, anisotropia), a conversão "forçar degama" (o porte já aplica), a polarização de profundidade, o valor de referência do estêncil (os 996 desenhos com estêncil do quadro usam o caso em que os dois fazem o mesmo), nenhuma imagem desenhada lida em outro formato (aviso novo no log, zero casos) e nenhuma imagem em sRGB.
  - Os níveis menores das texturas chegam certos à placa: lidos de volta e comparados com o nível anterior reduzido (BC1, BC3, BC5 e BC6H; as distâncias altas eram de texturas com transparência, conferidas a olho).
  - O pisca-pisca não apareceu em gravações de 12 a 30 quadros seguidos com a câmera parada, inclusive de frente para a carroça (a cor da caixa fica estável). Ainda falta vê-lo com a câmera em movimento.
  - Vistos nas gravações e ainda sem causa: faixas semitransparentes e retângulos flutuando em algumas vistas, o Delsin meio transparente, e o céu em manchas.
- Ferramentas novas:
  - `--gpu_dump_textures=N`: lê de volta da placa as N primeiras texturas novas com três níveis ou mais; grava cada uma com todos os níveis lado a lado em `local\captures\textures\` e registra no log a distância de cada nível ao anterior reduzido.
  - `--pad_turn=S --pad_turn_ms=M`: no segundo S, gira a câmera por M ms e para (para gravar uma vista fixa sem mãos).
  - Aviso no log quando uma textura lê uma imagem desenhada num formato diferente do formato do desenho.

### 16/11/2026 — Barreiras em volta das cópias da memória do jogo para a placa
- A placa desenha a partir de uma cópia da memória do jogo guardada nela. Antes de cada lote, o porte copia para lá as páginas que o jogo escreveu. Essa cópia não tinha barreira nenhuma: nem antes (um lote anterior ainda lendo ou gravando aquelas páginas, ou a cópia de um lote anterior ainda gravando), nem depois (os desenhos e programas do lote, os índices e os argumentos de desenhos indiretos). Pelas regras do Vulkan, a placa podia desenhar com bytes de outro momento, e uma cópia antiga podia cair por cima de uma nova e deixar dados velhos até o jogo reescrever a página. É o tipo de defeito que dá pisca-pisca de posição, luz ou textura. Agora há uma barreira antes e outra depois de cada cópia.
- A conferência de sincronização da camada de validação (save 10, 90 s) ia de 20 avisos para 1, e depois da correção desse último, para zero (cais, 75 s). Esse último também era real: na partida, a imagem cinza-escura de espera era limpa e logo depois limpa de novo, para preto.
- Custo: nenhum medível (cidade parada, 17,1 a 18,0 ms por quadro; a placa nos mesmos 9,0 ms).
- O pisca-pisca não apareceu nas gravações de quadros seguidos, nem com nem sem a correção (cais, 12 quadros). Numa das 3 rodadas sem as barreiras, o chão perto da câmera saiu coberto por uma faixa errada, escondendo as pernas do Delsin nos 12 quadros; nas 3 rodadas com elas, isso não apareceu. É um indício, não uma prova.
- Nova opção `--gpu_save_burst=N`: com `--gpu_save`, grava N quadros seguidos. Um pisca-pisca aparece como diferença entre vizinhos.

### 16/11/2026 — Textura trocada pelo jogo não faz mais a thread do jogo esperar a placa
- Onde ia o tempo da cidade parada (save 10, começo, 18,4 ms por quadro). A opção `gpu_times` mostrou que só 2,6 ms são do próprio jogo; o resto é do porte. Uma medida do tempo de CPU de cada thread confirmou: a thread principal do jogo, que também manda o trabalho para a placa, usa 73% de um núcleo, e as outras ficam abaixo de 10%. O maior item eram as texturas: 4,0 ms por quadro, dos quais 2,5 ms parado esperando a placa.
- A causa: quando o jogo muda os pixels de uma textura que a placa já tem (2 a 3 vezes por quadro nessa cena), o porte mandava os desenhos já gravados e esperava a placa terminá-los antes de enviar os pixels novos. A espera não era necessária: a cópia dos pixels novos vai na mesma fila, depois desses desenhos, com uma barreira que já faz a placa esperar todas as leituras anteriores. Agora o lote vai sem espera, como nos outros pontos onde isso já era seguro. Numa placa sem a lista de texturas por vaga, a espera continua para texturas novas.
- Cidade parada: texturas de 4,0 para 1,3 ms por quadro, nenhuma espera por textura; o quadro médio de 18,4 para 17,6 ms. Parte do ganho virou espera no fim do quadro (de 1,4 para 3,2 ms): agora a CPU chega antes e espera a placa terminar o quadro. Esse é o próximo ganho grande: não esperar a placa no fim de cada quadro.
- Conferido com a camada de validação e a conferência de sincronização dela ligada (save 10, 90 s): nenhum aviso sobre texturas. Ela acusa três avisos antigos (a versão anterior dá os mesmos): cópias da memória do jogo para a placa sem barreira entre lotes, desenhos indiretos lendo dados copiados sem a barreira certa, e uma limpeza de imagem no começo. Eles são o primeiro ponto da investigação do pisca-pisca.

### 16/11/2026 — Revisão independente das mudanças do dia
- Quatro revisores (só leitura), um por área: o trabalho levado às threads auxiliares, o interpretador, a conferência no renderer, e o tradutor com as opções. Os 5 achados mais graves passaram por um verificador encarregado de derrubá-los: 4 confirmados, 1 derrubado. Outros 23, menores e não verificados, ficaram na lista.
- Corrigidos no interpretador:
  - Gravação com formato num lugar dado pela ordem das threads: a palavra inteira guarda o arredondamento do próprio valor e entra na comparação como conjunto (antes ficava de fora). As partes de palavra continuam de fora, porque o par de metades depende da ordem.
  - Um desvio por EXEC (`s_cbranch_execz`) não marca mais o resto da thread como "depende de arredondamento". Antes, um erro exato de tradução depois de um `if` sobre float passaria como arredondamento.
- Save 06: 163 programas comparados, 134 batem, os 29 que diferem só em valores que dependem de arredondamento; os 688 de vértice batem. Teste de unidade: 62 de 62.
- Corrigidos nas texturas pendentes:
  - uma textura enviada depois de esperar muito podia ser despejada logo em seguida, com um desenho já gravado ainda usando a vaga dela; agora ela fica marcada como usada no quadro do envio;
  - uma textura pendente que nunca mais é pedida ficava com a vaga e a cópia dos pixels para sempre; agora as duas são liberadas depois de 300 quadros;
  - as primeiras 32 texturas novas de cada quadro voltam a ser enviadas na hora, e só o pico de uma carga de cena vai para as auxiliares. Uma textura com descritor novo a cada uso (gravada de novo a cada quadro) não seria desenhada nunca.
  - Cais: a carga continua em dois quadros, de 143 e 131 ms, e depois dela nenhum desenho fica de fora.
- Corrigidos na comparação:
  - um valor infinito só bate com o mesmo infinito (a tolerância relativa deixava passar qualquer valor);
  - uma conferência em que todas as palavras ficaram de fora conta como inconclusiva, não como "bate";
  - um conjunto que mistura floats e inteiros é ordenado e comparado pelos bits, dos dois lados;
  - `compute_check_program` lê o número como o log imprime (hexadecimal, com ou sem `0x`); o exemplo do README era recusado.
  - Save 06: 162 comparados, 129 batem, os 33 que diferem só em valores que dependem de arredondamento, 1 inconclusivo (antes contado como "bate").
- Corrigido no tradutor: toda multiplicação de float agora é proibida de se fundir com uma soma. No PS4, um `v_mul` seguido de um `v_add` arredonda duas vezes; o driver da NVIDIA fundia os dois numa conta só (antes só a multiplicação-e-soma de uma instrução estava protegida). Save 06: 132 batem (eram 129), os 28 que diferem só em arredondamento. Conferência do tradutor: 495 de vértice batem, `spirv-val` sem falha em 1.116 módulos, zero mensagens de validação. Tempo de quadro na cidade, alternando rodadas com e sem a mudança: 19,68 e 19,59 ms sem, 19,58 e 19,95 ms com, dentro do ruído.

### 16/11/2026 — Carga de cena: texturas novas desembaralhadas pelas threads auxiliares
- O envio de uma textura nova tinha duas partes na thread do jogo: pôr os pixels em ordem de linhas (desembaralhar o arranjo em blocos do PS4) e entregar à placa. Agora a primeira parte vai para as threads auxiliares. O desenho que usa a textura espera, como espera um pipeline, e a entrega à placa acontece quando os pixels ficam prontos.
- Os programas de computação não pulam nada: quando um deles pede uma textura pendente, a thread do jogo termina o trabalho ali mesmo. O reenvio das texturas que o jogo mudou continua como antes.
- Cais (save 03): a carga de cena virou dois quadros de 144 e 126 ms, contra um de 255 ms antes. Somando com a tradução nas auxiliares, o pior quadro da carga do cais foi de 849 para 144 ms. Túnel (save 06): nenhum quadro passou de 108 ms. As 1.582 texturas foram enviadas como antes, e depois da carga nenhum desenho fica de fora.
- Com a camada de validação ligada, a entrega à placa fica bem mais lenta e a carga piora; a medida que vale é sem ela.
- A opção `gpu_textures_ahead=0` volta ao jeito antigo, para comparar.
- Rodada longa de estabilidade, 8 minutos andando sozinho pela cidade (save 10): 4.538 texturas vistas, sem nenhuma falha. A memória da placa chegou a 6.092 MiB e ficou estável até o fim, como nas rodadas longas anteriores; os quadros, de 16,7 a 17 ms depois da carga.

### 16/11/2026 — Carga de cena: a tradução dos programas gráficos saiu da thread do jogo
- Antes, cada programa de vértice e de pixel novo era traduzido na hora, na thread do jogo. Na carga do cais eram 1.780 programas num quadro só: 481 ms de tradução num quadro de 849 ms.
- Agora as threads auxiliares traduzem, como já faziam os pipelines. Enquanto um programa não fica pronto, os desenhos dele ficam de fora (como enquanto o pipeline é feito), e o jogo não espera.
- Cais (save 03): o pior quadro da carga caiu de **849 ms para 255 ms**; o que sobrou é quase todo envio de texturas (222 ms). A tradução somou 800 ms nas 8 auxiliares. Todos os 980 programas de vértice e 1.005 de pixel foram traduzidos, e depois da carga nenhum desenho fica de fora.
- Túnel (save 06), com a camada de validação: zero mensagens.
- Com `translator_check` ou `shader_dump` a tradução continua na hora (eles precisam do resultado no momento). A opção `gpu_translate_ahead=0` volta ao jeito antigo, para comparar.

### 16/11/2026 — Interpretador: a memória do grupo; nenhum programa de computação fica de fora no save 06
- O interpretador agora lê e grava na memória do grupo (`ds_write_b32`/`b64`, `ds_write2_b32`, `ds_read_b32`/`b64`, `ds_read2_b32`), como o tradutor. As threads de um grupo rodam uma depois da outra sobre a mesma memória, que começa de novo a cada grupo. Uma thread que lê ou sobrescreve o que outra gravou ali conta como conflito, porque as barreiras ainda não são seguidas.
- Os 5 programas que faltavam usam essa memória sem barreira: cada pista guarda ali valores que não cabem nos registradores, no seu próprio lugar.
- Save 06, 70 s: **nenhum programa que passa pelo filtro fica de fora por instrução que falta**. 161 programas comparados, 127 batem, os 34 que diferem só em valores que dependem de arredondamento, nenhum inconclusivo. Dois dos programas novos gravam 850 mil palavras cada e batem. Os 687 programas de vértice batem, e a validação não deu nenhuma mensagem. Teste de unidade: 60 de 60.
- Ainda fora da comparação: os 7 programas que leem texturas, o de passo travado (A16FA93A), e, em outras cenas, os que usam barreiras e os atômicos da memória do grupo.
- Conferido em mais duas cenas, 80 s cada, com o mesmo resultado (nenhum programa sem instrução, toda diferença da classe arredondamento, nenhum inconclusivo): cidade (save 10), 106 comparados, 96 batem; cais (save 03), 77 comparados, 66 batem.

### 16/11/2026 — Interpretador: gravação pelo formato do buffer
- O interpretador agora roda `buffer_store_format_x` a `_xyzw` como o tradutor: cada componente é convertido pelo formato do buffer (inteiro normalizado, com sinal, escalado, float de 16 bits) e as partes de 8 e 16 bits são mescladas na palavra, mantendo os outros bytes.
- Duas threads gravando partes diferentes da mesma palavra (elementos de 16 bits lado a lado) não contam mais como conflito: o resultado não depende da ordem.
- Save 06, 70 s: o programa que usa essa gravação (5B1E2375) bate com o interpretador; 163 programas comparados, 130 batem, os 33 que diferem só em valores que dependem de arredondamento, nenhum inconclusivo. Só faltam os 5 que usam a memória do grupo. Os 717 programas de vértice batem, e a validação não deu nenhuma mensagem. Teste de unidade: 58 de 58.

### 16/11/2026 — Comparação de computação: gravações fora do lugar
- Quando o interpretador roda todos os grupos de um despacho, a conferência agora copia inteiros os buffers que o programa grava (até 8 MiB). Assim aparece qualquer palavra que a placa mudou e o interpretador não gravou: uma gravação que a tradução manda para o lugar errado.
- Quando quais threads gravam depende de arredondamento ou da ordem, a placa pode gravar outros lugares legitimamente; esses casos ficam na classe "arredondamento".
- Save 06, 70 s: 78 programas conferidos com os buffers inteiros, sem nenhuma gravação fora do lugar; só um emissor de partículas da classe arredondamento mudou palavras a mais. 162 programas comparados, 130 batem, os 32 que diferem só em valores que dependem de arredondamento; zero mensagens de validação.
- Teste de mutação: numa compilação temporária, `buffer_store_dword` gravava uma palavra adiante. A conferência acusou o programa que usa essa gravação em todas as 141 palavras, e vários outros com palavras mudadas fora do lugar. Revertido.

### 16/11/2026 — Comparação de computação: `ds_append` e os contadores da memória global
- O interpretador agora roda `ds_append` e `ds_consume` na memória global da placa (onde o jogo guarda os contadores dos buffers em que os programas acrescentam coisas), como o tradutor: o contador no endereço que o M0 indica conta a thread e devolve o valor anterior, que depende da ordem das threads.
- A conferência copia a memória global para o interpretador depois da primeira espera, e depois da segunda compara o valor final de cada contador usado, quando todos os grupos rodaram. Um contador que algumas threads contaram sob uma condição que depende de arredondamento fica na classe "arredondamento".
- Save 06, 70 s: **181 programas comparados**, 134 batem; os 47 que diferem diferem só em valores que dependem de arredondamento (partículas com números aleatórios em float). Só 6 programas ainda param numa instrução que falta: `ds_write_b32` (5, memória do grupo) e `buffer_store_format_x` (1). Os 720 programas de vértice batem, e a camada de validação não deu nenhuma mensagem. Teste de unidade: 55 de 55.

### 16/11/2026 — Interpretador: `v_cmp_class_f32`, `v_mad_u64_u32`, `v_readlane` e `v_writelane`
- Mais quatro instruções no interpretador, do mesmo jeito que o tradutor:
  - `v_cmp_class_f32`: testa o tipo de um float (infinito, zero, número muito pequeno, normal, "não é número") contra uma máscara;
  - `v_mad_u64_u32`: multiplica dois números de 32 bits e soma um de 64, com o "vai um" num registrador escalar;
  - `v_readlane_b32` e `v_writelane_b32`: registradores escalares guardados nas pistas de um registrador vetorial.
- Teste de unidade: 54 de 54.
- Save 06, 70 s: 124 programas comparados. 102 batem, e os 22 que diferem diferem só em valores que dependem de arredondamento. O que ainda falta é da memória do grupo: `ds_append` (28 programas) e `ds_write_b32` (5); e `buffer_store_format_x` (1). Os 707 programas de vértice batem, e a camada de validação não deu nenhuma mensagem.

### 16/11/2026 — Comparação de computação: o que ainda difere é só arredondamento
- Os programas que ainda diferiam eram todos de emissão de partículas. O grupo decide quem emite, e o que emite, com contas de float que passam por geradores de números aleatórios. A precisão de `v_rsq_f32` e de funções parecidas não é a mesma no PS4, na placa e no processador. Uma diferença de um bit, ampliada pelo gerador, muda qual thread emite ou o valor emitido, e isso não tem como bater bit a bit fora do próprio PS4.
- A comparação agora marca a gravação cuja decisão (máscara de pistas ou desvio) depende de arredondamento. Essas diferenças, e as de valores float comparados como conjunto, contam como "de arredondamento".
- Save 06, duas rodadas de 70 s: 112 programas comparados; de 88 a 98 batem, conforme o quadro. Todos os que diferem diferem só em valores que dependem de arredondamento; nenhuma diferença exata.
- AGENTS: a regra para quem muda o tradutor fica assim: na linha `compute check:`, todo programa que difere tem que estar entre os "only in values that depend on rounding".

### 16/11/2026 — Atômicos na comparação, e a multiplicação-e-soma como a do PS4
- O interpretador agora roda os atômicos de buffer do mesmo jeito que o tradutor: `buffer_atomic_add`, `sub`, `umin`, `umax`, `smin`, `smax`, `and`, `or`, `xor` e `swap`. Na placa as threads chegam em qualquer ordem. O valor final do contador (ou da caixa que envolve as partículas) não depende disso, mas o lugar que cada thread recebe depende. Então:
  - o valor final de uma palavra atômica é comparado exato, quando o interpretador rodou todos os grupos;
  - as gravações num lugar que veio da ordem das threads são comparadas como conjunto (os mesmos valores, em qualquer ordem), por instrução e por componente;
  - fica de fora o que não tem uma resposta só: a gravação que só algumas threads fazem conforme a ordem (lugares limitados, por um teste do lugar recebido ou porque o buffer encheu), e o valor calculado a partir do próprio lugar.
- O interpretador também passou a seguir desvios. Depois de um desvio decidido por um valor que depende de arredondamento ou da ordem, tudo o que vem depois herda isso.
- **Achado da comparação:** no PS4, `v_mad_f32` e `v_mac_f32` (e `v_madak`/`v_madmk`) arredondam o produto antes de somar. O tradutor deixava o driver da NVIDIA fundir as duas contas numa só (FMA, um arredondamento só), e o resultado mudava no último bit. Nos geradores de números aleatórios das partículas, que repetem `fract(c × (x + 3)²)`, essa diferença cresce a cada volta, e os valores aleatórios das partículas saíam diferentes dos do PS4.
  - Agora o tradutor proíbe a fusão (`NoContraction`).
  - `v_fma_f32`, que no PS4 é fundida, virou uma FMA de verdade.
  - O interpretador faz as duas contas do mesmo jeito.
- Save 06, 70 s: 112 programas comparados (eram 7), 92 batem. Antes da correção da multiplicação-e-soma eram 68. Os 20 que ainda diferem são todos gravações em lugares dados pela ordem; a análise continua. Nenhuma entrada diferente, nada perdido na cópia de volta.
- Conferência do tradutor: 495 programas de vértice batem (na rodada com `shader_dump`), `spirv-val` sem falha nos 1.107 módulos novos, e a camada de validação não deu nenhuma mensagem. Teste de unidade: 51 de 51.

### 16/11/2026 — Interpretador: `v_readfirstlane_b32` e `v_mbcnt`
- Primeiro passo de crescimento da comparação de computação (`docs/compute-check.md`, seção 15). O interpretador agora roda duas instruções de onda, do mesmo jeito que o tradutor:
  - `v_readfirstlane_b32`: o valor da própria pista vai para um registrador escalar;
  - `v_mbcnt_lo/hi_u32_b32`: com máscara constante, conta as pistas abaixo da thread (o índice dela no grupo, módulo 64); com máscara num registrador, devolve o segundo valor.
- Teste de unidade: 37 de 37.
- Save 06: os 7 programas de antes continuam batendo, e 21 já rodam o grupo 0 no interpretador (eram 14). O bloqueio agora é quase todo de atômicos: `buffer_atomic_add` em 78 programas e `buffer_atomic_umin` em 66. Os 719 programas de vértice continuam batendo.

### 16/11/2026 — Comparação dos programas de computação, passo 9: documentação
- Último passo do plano de `docs/compute-check.md`.
  - README: as opções `--compute_check`, `--compute_check_threads` e `--compute_check_program` na lista, a conferência no resumo do estado, e o "Próximo passo" com as instruções que mais faltam ao interpretador, pela ordem do censo.
  - AGENTS: quem muda o tradutor agora roda também `--compute_check=1`, e quem muda o interpretador roda o teste de unidade.
  - `docs/compute-check.md`: o estado do plano e o que mudou no caminho.
- Conferência final com a rodada completa do AGENTS (`--translator_check=1 --compute_check=1 --shader_dump=1 --vk_validation=1`, save 06, 70 s): 714 programas de vértice e os 7 de computação batem com o interpretador, e a camada de validação não deu nenhuma mensagem.

### 16/11/2026 — Comparação dos programas de computação, passo 8: a comparação
- Oitavo passo do plano de `docs/compute-check.md`. Depois do despacho, a placa copia o que gravou nas palavras que o interpretador gravou (o "depois"). Cada palavra é comparada pelas regras do desenho:
  - palavra exata tem que bater bit a bit;
  - float pode diferir até 0,1% do valor;
  - inteiro vindo de float, se difere, conta como diferença marcada "de arredondamento".
- A conferência também vê se o que a placa gravou chegou à memória do jogo depois da cópia de volta, e avisa se o programa grava fora do que volta para o jogo.
- Quando há diferença: um aviso com as 9 primeiras palavras (buffer, elemento e palavra; valor do interpretador e da placa; thread e grupo; o lugar da instrução de gravação no programa) e um arquivo com todas em `local\captures\compute-check\`, junto do código do programa para o `tools\gcndis.py`.
- Save 06, 70 s: **os 7 candidatos batem com o interpretador**. São 200.102 palavras gravadas por 24.704 threads, nenhuma diferença, maior diferença de float 4,7e-07. Nada se perdeu na volta para a memória do jogo, e a camada de validação não deu nenhuma mensagem. A conferência levou 154 ms na rodada inteira.
- Teste de mutação: numa compilação temporária, o tradutor trocou as duas primeiras palavras de `buffer_store_dwordx3`. A conferência acusou exatamente os 4 programas que usam essa instrução (os outros 3 continuaram batendo), mostrou as palavras trocadas e apontou o lugar certo da instrução nos 4, conferido no código desmontado. Mutação revertida; de volta, os 7 batem.

### 16/11/2026 — Comparação dos programas de computação, passo 7: a placa leu o mesmo que o interpretador
- Sétimo passo do plano de `docs/compute-check.md`. No lote do despacho, logo antes dele, a placa copia para a área da conferência o que a cópia dela da memória tem nas páginas que o interpretador leu e nas palavras que ele gravou (o "antes"). Depois do despacho vem uma segunda espera, e cada palavra lida pelo interpretador é comparada com a da placa.
- Se alguma difere, a placa rodou sobre outros dados e a comparação não provaria nada. O aviso diz onde, e isso já é um achado sobre como a cópia da placa se mantém em dia. A conferência tenta de novo, até 4 vezes.
- Save 06: nos 7 candidatos, a placa leu exatamente o que o interpretador leu (de 65 a 139.703 palavras). Zero mensagens da camada de validação do Vulkan. Sem o espelho da memória (`gpu_mirror=0`), o mesmo resultado.
- Tempo total da conferência: 177 ms em 70 s.

### 16/11/2026 — Comparação dos programas de computação, passo 6: preparar a comparação
- Sexto passo do plano de `docs/compute-check.md`. Quando um programa passa pelo filtro e pela sonda, o despacho agora:
  1. espera a placa terminar tudo o que veio antes, e o que ela gravou voltar para a memória do jogo;
  2. roda no interpretador os grupos escolhidos;
  3. monta as listas do que copiar da placa: as páginas lidas e as palavras gravadas.
- Por enquanto só registra os tamanhos; as cópias e a comparação vêm nos passos 7 e 8.
- Os grupos: todos, quando as threads cabem no teto (`compute_check_threads`, 16.384); senão o grupo 0, o último (onde as threads encontram o fim dos buffers) e os seguintes até o teto. No máximo 50 milhões de passos por conferência.
- Save 06, 70 s: os 7 candidatos ficaram prontos para comparar. Os tamanhos, que o estudo não tinha conseguido confirmar: todos são despachos diretos de grupos de 64 threads; 4F62C46C, CFE61C5C e BDB8B51B com 1 grupo, D7FE6238 com 3, 046E8C53 com 14, 929B8015 e 2BCE4AEE com 183. O maior gravou 105.075 palavras (410 KiB) e levou 83 ms de interpretador, uma vez só por programa. Nenhuma palavra gravada fica fora do que volta para o jogo.
- Com a memória já atualizada pela espera, 6 programas que a sonda tinha rodado seguiram outro caminho e chegaram numa instrução que falta (`buffer_atomic_umin`/`umax`, `v_readfirstlane_b32`, `v_cmp_class_f32`). Ficam marcados e não são tentados de novo.
- Tempo total da conferência na rodada: 150 ms.

### 16/11/2026 — Comparação dos programas de computação, passo 5: o filtro, a sonda e o censo
- Quinto passo do plano de `docs/compute-check.md`. Com `compute_check=1`, cada programa de computação passa por um filtro na primeira vez que aparece: precisa gravar memória em buffers de lugar conhecido, não ler textura e não rodar em passo travado (o A16FA93A). Quem passa vai para a sonda: o grupo 0 roda no interpretador sobre as páginas do jogo como estão, só lendo, sem esperar a placa.
- Save 06, 70 s, 181 programas vistos:
  - 14 rodam inteiros no interpretador, entre eles os 7 candidatos do desenho (4F62C46C, 929B8015, D7FE6238, 046E8C53, CFE61C5C, BDB8B51B, 2BCE4AEE); os outros 7 não gravaram nada no grupo 0;
  - 156 param numa instrução que o interpretador ainda não tem;
  - 11 ficam fora pelo filtro: 8 leem textura, 2 não gravam memória, 1 roda em passo travado.
- O censo do fim da rodada diz o que falta, pela primeira instrução desconhecida de cada programa: `v_readfirstlane_b32` em 69 programas, `buffer_atomic_add` em 65, `buffer_atomic_umin` e `v_mad_u64_u32` em 10 cada, `buffer_atomic_umax` e `buffer_store_format_x` em 1. O estudo esperava `buffer_atomic_add` no topo; ficou em segundo, quase empatado.
- Custo: as sondas somaram 4 ms na rodada inteira. O número de quadros a cada 10 s ficou igual ao da rodada sem a conferência.

### 16/11/2026 — Comparação dos programas de computação, passo 4: as opções
- Quarto passo do plano de `docs/compute-check.md`. Três opções novas:
  - `compute_check`: liga a comparação;
  - `compute_check_threads`: quantas threads, no máximo, o interpretador roda por programa (16.384);
  - `compute_check_program`: só o programa com esse número, como o log mostra (0 = todos).
- Com a opção ligada, o renderer reserva 64 MiB de memória que a CPU lê, para as cópias das palavras da placa, e no fim da rodada escreve a linha de totais. Ainda não compara nada: isso vem nos passos 5 a 8.
- A comparação precisa dos programas de computação na placa (`gpu_compute`); sem eles, só um aviso.
- Conferido no save 06: desligada, o log não tem nenhuma linha nova e nada é reservado; ligada, aparece "compute check on" no começo e os totais (zerados) no fim.

### 16/11/2026 — Comparação dos programas de computação, passo 3: gravações e arredondamento
- Terceiro passo do plano de `docs/compute-check.md`. O interpretador agora grava em buffer (palavras inteiras, de 1 a 4 por instrução) com as regras do tradutor: o mesmo endereço de uma leitura, e nada gravado fora do tamanho do buffer nem por uma pista desligada. As gravações vão para uma área à parte da rodada, nunca para a memória do jogo.
- Cada valor carrega como depende de arredondamento de float:
  - **exato:** tem que bater bit a bit com a placa;
  - **inteiro vindo de float:** uma diferença ainda conta, mas marcada como de arredondamento;
  - **float:** pode diferir nos últimos bits, então é comparado com tolerância.
- O desenho original tinha uma marca só ("derivado"). Com ela, um índice ou uma chave de ordenação calculados a partir de um float passariam sempre na comparação, mesmo errados.
- A rodada percebe quando threads conversam pela memória: uma lê o que outra gravou, grava o que outra leu, ou grava outro valor por cima do de outra. Na placa elas rodam juntas, aqui uma depois da outra, então nesse caso a comparação não vale.
- Duas correções pequenas no interpretador, que valem também para a conferência dos programas de vértice: uma pista desligada não lê mais a memória (a placa não lê), e uma leitura com formato lê só os bytes do elemento, não 16.
- Teste de unidade: 34 de 34 certos. Três defeitos postos de propósito numa cópia do interpretador (ignorar o tamanho do buffer, não marcar float, não registrar o segundo leitor) foram pegos pelos testes certos.
- Programas de vértice: no save 06, 719 comparados com o interpretador, todos iguais.

### 16/11/2026 — Comparação dos programas de computação, passo 2: o interpretador roda uma thread de computação
- Segundo passo do plano de `docs/compute-check.md` (seção 14). O interpretador ganhou `RunComputeThread`: roda uma thread de um programa de computação com os registros que a placa entrega (os dados do usuário, o número do grupo nos eixos pedidos, o lugar da thread no grupo).
- A rodada lê de uma cópia própria da memória do jogo, feita página por página (4 KiB) na primeira leitura, e marca cada palavra lida e a thread que a leu primeiro. Nada do que ela faz chega ao jogo. Ler fora da faixa que a placa enxerga falha; passar de 16 MiB de páginas também (programa grande demais para conferir).
- Uma thread sozinha não sabe esperar as outras (barreira), ler textura nem exportar: nesses casos a rodada para e diz que a instrução não está coberta.
- Primeiro teste de unidade do interpretador, `src/tests/gcn_interp_test.cpp`, com programas montados à mão: 8 de 8 certos.
- Nada muda para os programas de vértice: no save 06, 720 comparados com o interpretador, todos iguais.

### 16/11/2026 — Comparação dos programas de computação, passo 1: um caminho só de leitura
- Primeiro passo do plano de `docs/compute-check.md` (seção 14). Toda leitura de memória do interpretador (cargas escalares, leituras de palavras, de bytes e de elementos com formato) passa agora por uma função só, `ReadData`. É o ponto onde, no passo 2, uma rodada de computação vai ganhar uma memória própria, sem tocar na do jogo. A leitura de elementos com formato recebe os bytes já lidos, não mais um endereço.
- Nenhuma mudança de comportamento: no save 06, 718 programas de vértice comparados com o interpretador, todos iguais.

### 16/11/2026 — Seno e cosseno corrigidos (partículas)
- Na GPU do PS4, `v_sin_f32` e `v_cos_f32` recebem o ângulo em voltas: calculam o seno e o cosseno de 2π vezes o valor. O tradutor e o interpretador calculavam o seno do próprio valor. Como os dois erravam igual, a comparação dos programas de vértice não via. O build antigo faz a conta certa.
- Essas instruções aparecem em 501 programas de computação do censo, quase todos de partículas (direções, giros, espirais). Até agora a fumaça, as faíscas e os efeitos dos poderes se moviam e giravam diferente do jogo original.
- Achado pelo estudo para a comparação automática dos programas de computação (próximo passo).
- Conferência no túnel: 564 programas de vértice batem com o interpretador, `spirv-val` sem falha em 1.330 módulos, zero mensagens da camada de validação.

### 16/11/2026 — Revisão independente das mudanças do dia: três correções
- Quatro revisores (só leitura) examinaram as mudanças desde o relatório de engasgos, cada um numa área: cache e threads auxiliares, registros e varredura antecipada, envio de texturas, tradutor e saves. Cada problema apontado passou por um segundo revisor encarregado de derrubá-lo. Resultado: 3 confirmados, todos de gravidade baixa; 1 descartado.
- Corrigidos:
  - **Textura nova numa placa sem "descriptor indexing".** Pular o envio do lote para textura nova só é válido quando o conjunto de texturas pode mudar enquanto está em uso, o que a RTX 4060 permite. Numa placa sem esse recurso, o lote volta a ir antes de qualquer textura nova, como era.
  - **Textura cujos bytes a placa acabou de escrever.** Sem o envio do lote, a cópia pode ler os bytes antigos, e a "impressão digital" tirada depois pode esconder a diferença para sempre. Agora a impressão é tirada antes da leitura: no pior caso, a textura fica um quadro velha e é reenviada sozinha.
  - **Programa de computação que lê o próprio endereço, rodando em dois endereços.** O cache guardava um registro só por programa e ele trocava de endereço a cada rodada, o que podia dobrar a espera. Agora esse tipo de programa tem um registro por endereço. Era latente: nenhum dos 841 programas capturados lê o próprio endereço.
- Conferência no túnel com a validação ligada: os 428 registros antigos continuam valendo e zero mensagens da camada de validação.

### 16/11/2026 — Rodada longa na cidade; fotos de teste sem travar o jogo
- Rodada de 10 minutos no save 10 (cidade, andando sozinho) com todas as mudanças do dia: memória de vídeo com pico de 6,08 GB e estável até o fim (igual à de antes), quadros quase sempre entre 16,7 e 18 ms.
- As travadas reais foram a carga inicial (764 ms) e três de 120 a 190 ms perto dos 100 s, de programas de computação que nunca tinham aparecido (na próxima vez já vêm do cache).
- A rodada mostrou uma travada de ~615 ms a cada 60 s. Era a própria ferramenta de teste: a foto de cada minuto (`--gpu_save_every`) era lida de uma memória sem cache do processador, pixel por pixel, o que leva meio segundo para uma imagem cheia.
  - Agora os buffers que o processador lê de volta (fotos, sondas, cópia de profundidade, checagem do tradutor, marcas de escrita) pedem memória com cache.
  - O PNG é gravado numa thread à parte.
  - As fotos não travam mais nenhum quadro. Zero mensagens da camada de validação.

### 16/11/2026 — Um buffer temporário só para as texturas
- Medindo as partes do envio de texturas no túnel (60 s): de 1.518 ms, 478 iam só em criar o buffer temporário de cada textura (pedir memória ao sistema e mapeá-la), mais que desembaralhar (312 ms) e copiar os pixels (87 ms).
- Agora há um buffer temporário único de 256 MB, mapeado uma vez, usado em anel: cada cópia pega o próximo pedaço, e só espera se o anel der a volta num pedaço que a placa ainda está lendo. Texturas acima de 64 MB (nenhuma até agora) ainda criam o seu.
- Resultado, mesmo save e duração, sem validação:
  - envio de texturas: 1.518 → 731 ms (criar buffers: 478 → 1 ms; e criar as imagens também ficou mais rápido);
  - o quadro da carga da cena do túnel: 882 → 577 ms (era 1.870 ms no começo do dia).
- O relatório do fim da execução agora divide o tempo das texturas: desembaralhar, criar imagens e buffers, copiar.
- Zero mensagens da camada de validação; uma cena de perto (Delsin) aparece com todas as texturas certas.

### 16/11/2026 — Texturas desembaralhadas duas vezes mais rápido
- A maior parte das texturas do jogo fica na memória em blocos de 8×8 elementos, numa ordem embaralhada; o porte as põe em ordem de linhas antes de enviar. Isso era feito elemento por elemento, com uma cópia pequena e o cálculo da posição a cada vez.
- Agora cada bloco é percorrido na ordem em que está na memória, com uma tabela das 64 posições e cópias de tamanho fixo (1, 2, 4, 8 ou 16 bytes), que o compilador faz numa instrução só. Um teste comparou as duas versões em 150 casos (todos os tamanhos de elemento e medidas que não são múltiplos de 8): resultado idêntico.
- Medição no save 06 (túnel), 2 minutos, com o cache quente:
  - o quadro da carga da cena caiu de 1.578 para 882 ms (texturas: 1.028 → 468 ms);
  - quadros acima de 50 ms: de 17 para 6, somando 3,3 s → 2,1 s.
- As texturas aparecem certas na foto do túnel.

### 16/11/2026 — Texturas enviadas sem esperar a placa
- Cada textura nova fazia o porte mandar à placa o lote de desenhos em gravação, enviar a cópia da textura e esperar a placa terminar tudo antes de seguir. Numa carga de cena com mil texturas, eram mil esperas completas.
- Agora a cópia vai na fila da placa e ninguém espera: a ordem da fila e as barreiras da cópia já a põem entre os desenhos de antes e os de depois. O buffer temporário de cada cópia é liberado quando a placa avisa que acabou (até 32 cópias e 256 MB em voo).
- Textura nova ganha imagem própria, então não precisa mais mandar o lote antes. Isso continua só para textura já enviada que o jogo alterou (os desenhos de antes têm de ver os pixels antigos).
- Medição no save 06 (túnel), 2 minutos, com o cache quente:
  - quadros acima de 50 ms somando 4,4 s → 3,3 s;
  - espera pela placa nesses quadros: 144 → 57 ms;
  - pior quadro (a carga da cena): 1,87 → 1,58 s.
  - O que sobra é trabalho do processador: desembaralhar cerca de mil texturas (cerca de 1 s nesse quadro).
- Zero mensagens da camada de validação.
- Efeito da mudança das texturas UBNORM: o jogo reescreve 6 delas a cada quadro, e agora elas são reenviadas (cerca de 50 por segundo). São pequenas (16 KB).

### 16/11/2026 — Cópia de segurança dos saves
- Antes de o jogo alterar um save (quando o monta para escrever, ou quando o apaga), o porte copia o save como ele está para `local\user\savedata-backup\CUSA00004\<save>\<data e hora>`.
  - No máximo uma cópia a cada 5 minutos por save; ficam as 10 mais novas de cada um (`--save_backups=N` muda a quantidade; 0 desliga).
  - O jogo nunca vê essas cópias. Se o porte estragar um save, dá para pôr a cópia de volta à mão.
- Conferido numa rodada no cais: o jogo montou os dois saves automáticos para escrita, cada um foi copiado antes, e a cópia é idêntica ao save original (mesmos arquivos, mesmo conteúdo).

### 16/11/2026 — Programas de computação novos: vistos antes, feitos em paralelo
- Quando o jogo entrega um lote de comandos, o porte agora o percorre uma vez antes de executá-lo. Ali acha os disparos de programas de computação que ninguém fez ainda e manda todos para as threads auxiliares de uma vez. Antes eles eram feitos um depois do outro, na thread do jogo, quando a execução chegava a cada um. Agora a espera passa a ser mais ou menos a do programa mais lento, não a soma de todos.
  - Vale para os programas sem texturas (os de partículas, a maioria), cuja tradução só depende dos registradores. Os outros continuam sendo feitos na hora.
  - As auxiliares pegam esses programas antes de tudo, porque a thread do jogo vai parar por eles; os pipelines de desenho vêm depois (um desenho só fica de fora alguns quadros).
- Medição no save 06 (túnel), 2 minutos, com o cache vazio e o driver obrigado a compilar tudo do zero (o pior caso, como numa instalação nova):
  - antes: 37,5 s de espera por pipelines de computação; piores quadros de 5,9, 5,5, 4,5 e 4,3 s;
  - agora: 17,3 s; piores quadros de 2,8, 2,0, 1,2 e 1,1 s.
  - Com o cache já cheio, a espera continua perto de zero.
- Custo: percorrer os lotes antes leva 0,2 ms por quadro no cais. Zero mensagens da camada de validação.
- O fim da execução diz quantos programas foram vistos antes e quanto tempo isso levou.

### 16/11/2026 — Texturas "UBNORM" e a lista das texturas lidas como zero
- O log agora diz, uma vez por textura, qual não pode ser lida (lida como zero) e qual programa de pixel a lê. No cais eram 10:
  - 6 texturas de ruído de 64×64 com dois canais de 16 bits no formato "UBNORM", lidas por dois programas de material. O jogo as reescreve a cada quadro;
  - 4 no arranjo de memória "2D em blocos" (ou no arranjo 0), que o porte ainda não lê: duas pilhas de imagens (uma de 2048×2048 com float de 32 bits, outra de 1920×1080 com 8 bits) e duas imagens desenhadas pelo jogo lidas antes de existirem (no primeiro quadro).
- UBNORM é um número sem sinal lido como -1 a 1 (o dobro da leitura de 0 a 1, menos um; o build antigo converte do mesmo jeito). A placa do PC não tem esse formato. Agora o porte converte os valores ao enviar a textura e a guarda no formato com sinal (SNORM) equivalente, para 8 e 16 bits por canal. As 6 texturas de ruído passaram a ser lidas, e sobram 4 não utilizáveis. Zero mensagens da camada de validação; o cais aparece igual.
- Ferramenta: com `--gpu_save_all=1`, as imagens de float de 16 bits também são gravadas cruas (`.bin`, 8 bytes por pixel), porque o PNG corta tudo acima de 1. Foi assim que se viu que a imagem de luz chega lisa ao ajuste final de tons: no céu, 80 valores diferentes em 90 linhas.

### 16/11/2026 — Programas de computação 26% mais rápidos de compilar (leitura alinhada)
- Cada programa agora registra no log quanto tempo o driver levou para criar o pipeline. Numa rodada com tudo novo para o driver, o tempo cresce mais rápido que o tamanho do programa: 10 mil palavras de SPIR-V levam uns 50 a 80 ms; 30 mil, 330 ms; 60 mil, 880 ms; 84 mil, 1,3 s.
- O que mais pesava: toda leitura de palavra inteira pelos buffers (`buffer_load_dword`) usava uma rotina que aceita endereço desalinhado (duas leituras, deslocamentos e uma escolha), e o driver copia essa rotina em cada lugar que a chama, até umas 460 vezes num programa grande.
- Segundo os manuais da AMD para essa geração de GPU, numa leitura de palavra inteira os dois bits mais baixos do endereço são ignorados: a leitura é sempre alinhada. O build antigo lê assim, e o nosso interpretador já fazia isso nas leituras escalares. Agora as leituras de palavras pelos buffers são uma leitura só, alinhada, no tradutor e no interpretador. Bytes e meias-palavras continuam lidos em qualquer endereço.
- Resultado (as mesmas 254 tarefas preparadas do zero pelo driver, save 06): média de 247 para 183 ms por programa, e de 1.332 para 829 ms no maior. Tempo total das auxiliares: 76,6 s para 53,5 s.
- Conferência:
  - 502 programas de vértice batem com o interpretador;
  - `spirv-val` sem falha em 1.048 módulos novos;
  - zero mensagens da camada de validação;
  - o cais aparece igual a antes.
- Achado nas fotos, que já existia antes desta mudança: comparada com a foto do build antigo, a imagem do porte tem faixas de cor fortes (céu e superfícies "posterizados").
  - Numa coluna do céu do cais, o porte tem 10 tons de vermelho (218 a 227), e o build antigo, 32 (196 a 227): o degradê do porte é 3 vezes mais achatado.
  - A imagem de luz (16 bits) chega lisa à etapa do ajuste final de tons (a 113 no cais), e as faixas nascem nela.
  - Conferido e certo nessa etapa: a tabela de cor 3D de 4×4×4 (lida com interpolação), o ruído de 64×64 que disfarça faixas (±0,5/255) e a escrita da cor em meia precisão.
  - Suspeita principal, ainda não confirmada: exposição alta demais (9,85 no cais), vinda da medição automática de brilho. Isso jogaria o céu na parte achatada da curva de tons. Quem mede é o programa de computação `0x10edad7200`, que pesa o centro da tela com contas de 64 bits e soma o grupo pela memória compartilhada; a leitura do código não mostrou erro de tradução.

### 16/11/2026 — Cache dos programas de computação (shaders antes de jogar)
- O porte guarda cada programa de computação que o jogo usa em `local\cache\compute\` (fora do git, porque é código do jogo). Cada arquivo tem uma cópia do código e do estado de que a tradução depende, e o nome vem de um resumo (hash) disso tudo.
- Na abertura seguinte, assim que a placa recebe a memória do jogo, as threads auxiliares traduzem essas cópias e criam os pipelines enquanto o jogo carrega. São as mesmas threads dos pipelines de desenho, e os de desenho continuam tendo a vez primeiro.
- Quando o jogo pede um desses programas, o pipeline já está pronto. Se nenhuma auxiliar começou ainda, a thread do jogo faz na hora; se uma está fazendo, espera por ela. Nunca demora mais que antes.
- Um disparo de computação nunca é pulado enquanto o pipeline não fica pronto, ao contrário dos desenhos. O que ele grava pode ser necessário para sempre (por exemplo, uma lista de partículas montada uma vez só). O build antigo e os outros emuladores também esperam.
- O nome de cada programa traduzido levava o endereço onde o jogo o carregou. Só que o jogo carrega o mesmo programa em vários lugares (um programa de partícula apareceu em 6 endereços numa rodada), e cada cópia virava um programa novo para o driver, compilado do zero.
  - Agora o nome é o identificador do próprio programa (por exemplo "cs_5B1E2375").
  - Uma cópia em outro lugar usa o mesmo pipeline já feito, sem chamar o driver: 49 cópias numa rodada de 2 minutos.
  - Só os programas que leem o próprio endereço (`s_getpc`) continuam valendo só para aquele lugar.
- Medição no save 06 (túnel), 2 minutos cada. Nas duas primeiras rodadas o driver foi obrigado a compilar tudo do zero (opção de teste `gpu_spirv_salt`), como depois de uma mudança no tradutor:
  - sem o cache: 37,5 s do jogo parado esperando pipelines de computação, e a carga da cena travou de 2 a 5 s várias vezes;
  - com o cache: 12,8 s, todos de 41 programas que nunca tinham aparecido. A carga da cena ficou sem espera de pipeline nenhuma (246 programas prontos do cache, nenhuma espera por uma auxiliar);
  - com o cache e o driver já conhecendo tudo (o uso normal): 0,6 s, de 7 programas novos.
- Conferência:
  - 457 programas de vértice batem com o interpretador;
  - `spirv-val` sem falha em 957 módulos novos;
  - zero mensagens da camada de validação, também na rodada com o cache.
- Opções:
  - `--gpu_shader_cache=0` desliga o cache;
  - `--gpu_spirv_salt=N` (testes) faz o driver compilar tudo de novo;
  - com `--shader_dump=1` o cache não prepara nada, para que todo programa seja traduzido (e gravado) onde o jogo pede.
- Ainda falta:
  - os programas que aparecem pela primeira vez ainda travam, de 150 ms a 1 s cada;
  - os pipelines de desenho, que já são feitos fora da thread do jogo, não entram no cache. Na primeira vez, os desenhos ficam de fora alguns quadros.

### 16/11/2026 — Relatório de engasgos: a causa é a criação de pipelines de computação
- Todo quadro acima de 50 ms agora aparece no log com o que o tomou: tradução de programas novos, criação de pipelines de computação (feita na hora, na thread do jogo), envio de texturas e espera pela placa.
- Rodada de 4,5 minutos no save 06 (túnel, andando sozinho): quase todo o tempo dos engasgos é a criação de pipelines de computação. Exemplos: 5.097 ms de 5.136 ms (14 programas novos), 4.916 de 4.955, 3.381 de 3.412, e dezenas de 150 a 1.100 ms. Tradução (1 a 36 ms), texturas e espera pela placa somam pouco.
- O driver da NVIDIA guarda em disco o que já compilou (depois disso, ~1 ms por pipeline), mas a mudança do tamanho do arranjo de texturas deixou tudo novo para ele. Numa instalação nova, é isso que acontece na primeira vez de cada efeito. Próximo passo: criar os pipelines de computação fora da thread do jogo, e criar antes de jogar os que já foram vistos (a decisão "shaders antes de jogar" do `docs/PROJETO.md`).

### 16/11/2026 — Conferência do som (sem mudança no código)
- Nas rodadas longas (10 saves, 10 minutos cada), o som tocou o tempo todo, sem nenhum quadro de áudio perdido. O volume mais alto a cada 10 s acompanha a cena:
  - picos de 0,78 e 0,93 na cena do carro com o Reggie (sirene e falas);
  - até 0,73 no túnel;
  - de 0,05 a 0,3 nas cenas calmas.
- A biblioteca de decodificação de áudio do PS4 (Ajm), que no porte ainda não decodifica nada, não faz falta nessas cenas: em todas as rodadas o jogo só a inicia e registra o módulo, sem nunca pedir uma decodificação. Ele decodifica o próprio áudio.
- Não verificado: a qualidade (só ouvindo) e se alguma cena mais adiante pede decodificação ao Ajm. Se pedir, o log mostra a chamada.

### 16/11/2026 — Textos dos saves guardados (param.sfo)
- O jogo grava, a cada save, os textos que a lista de saves mostra: título ("inFAMOUS™ Second Son"), subtítulo (por exemplo "(Autosave) Aftermath (Protector) - 4%"), detalhe e um número seu. O porte aceitava e jogava fora.
- Agora eles vão para o `sce_sys\param.sfo` de cada save, no formato do PS4 (PSF), o mesmo arquivo que o build antigo grava. Os outros campos que já existem no arquivo (conta, tamanho, título do jogo) são mantidos. E a busca de saves do jogo (`sceSaveDataDirNameSearch`) devolve esses textos, que é de onde o menu "Carregar" lê. Os saves do F7, que vêm do build antigo, já trazem os seus.
- Conferido: os saves automáticos de uma rodada ganharam `param.sfo` com título, subtítulo, detalhe e pasta; o save manual antigo ficou com o arquivo do build antigo, intacto.
- Janela de saves do sistema (`sceSaveDataDialog*`): o jogo importa cinco funções (Initialize, Open, UpdateStatus, GetResult, Terminate), e o porte não tinha nenhuma (o carregamento do build antigo parava no "salvar antes?"). Agora existem. Como ainda não há janela na tela, abrir termina na hora com a resposta mais comum (OK, ou SIM para uma pergunta), e o log registra o texto que o jogo perguntou. Assim, quando ela aparecer no menu de carregar, dá para ver o que foi perguntado. Ainda não exercitada: as rodadas de teste não passam por esse menu.
- Ainda falta: o tamanho dos saves na busca e a cópia de segurança.

### 16/11/2026 — Relatório de tela congelada
- Um vigia confere a cada segundo quantos quadros o jogo já mandou para a tela. Se o número fica 10 s parado, inclusive antes do primeiro quadro, o log ganha "no picture to the screen for 10 s" e onde cada thread do jogo está naquele momento (o mesmo retrato do fim por tempo-limite), uma vez por parada. Quando os quadros voltam, o log diz depois de quanto tempo.
- Serve para achar a demora de 34 s que às vezes acontece antes do primeiro quadro: na próxima vez, o log mostra onde o jogo estava esperando.
- Conferido: numa rodada normal ele fica quieto; com o limite baixado para 1 s (só no teste), disparou aos 1,37 s com as 18 threads e avisou a volta 1 s depois.

### 16/11/2026 — Desenhos indiretos de "quads" (quadrados de partícula)
- Os ~24 desenhos indiretos por quadro que ainda ficavam de fora na cidade eram todos de "quads" (4 vértices por quadrado, o formato típico de partícula), com e sem lista de índices. A placa do PC não tem "quads", e só a placa sabe quantos são.
- Agora, logo antes de um desenho desses, um programinha de computação do próprio porte roda na placa e reescreve os argumentos como um desenho de triângulos (6 índices por quadrado):
  - sem lista de índices, o desenho usa uma lista fixa (0,1,2, 0,2,3, 4,5,6...);
  - com lista, o programinha também expande os índices do jogo em triângulos, num buffer de rascunho de 32 MB.
- Resultado: na cidade, 150 desenhos e disparos indiretos por quadro e nenhum de fora; no save 05, 284. Zero mensagens da camada de validação (cidade, 120 s).

### 16/11/2026 — Programas de pixel que guardam valores na memória do grupo
- Os dois programas de pixel recusados nas rodadas longas (saves 04, 05, 06) fazem o mesmo que os programas de partículas da cidade. Guardam valores que não cabem nos registradores na memória do grupo, cada thread na sua vaga, escolhida pelo número da thread (`v_mbcnt` com máscara -1, endereços 0, 0x100, 0x200 e 0x300 a mais), e leem de volta depois.
- Num programa de vértice ou de pixel, o porte modela uma thread por invocação. Então essa vaga vira memória privada da própria invocação (1.024 palavras). A memória do grupo dos programas de computação continua sendo a do grupo. Operações atômicas e o armazenamento global (GDS) fora dos programas de computação continuam recusados: ainda não apareceram.
- Conferência no save 06: o programa é traduzido, o módulo passa no `spirv-val` (1.224 no total), zero mensagens da camada de validação, 507 programas de vértice batem com o interpretador.

### 16/11/2026 — Desenhos e disparos indiretos; lugares de textura; rodadas longas
- **Rodadas longas (passo 5 do plano).** Os saves 01 a 10 rodaram 10 minutos cada, com o personagem andando sozinho a partir dos 40 s (`pad_walk`), uma foto por minuto e a memória de vídeo medida a cada 10 s (`out\long_run.ps1`, resultados em `out\long\`). Em todos:
  - 16,7 ms por quadro na maior parte do tempo (o teto de 60 do jogo), com picos quando aparece algo novo (até 151 ms no túnel e 274 ms na cidade, compilação de programas);
  - memória de vídeo de 5,6 a 6,0 GB no total (o porte usa uns 4,8 a 5,2), sem crescer depois do começo;
  - pipelines até uns 2.200 na cidade, sem a explosão de variantes que o iss_pc teve.
- **O que as rodadas acharam:**
  - Os lugares de textura (2.047) acabavam: aos 52 s no cais andando, aos 55 s e 41 s na cidade. No fim, até 3.764 texturas apareciam brancas ou pretas (caixas de jornal com quadrados pretos, por exemplo).
  - O jogo faz **de 120 a 310 desenhos e disparos indiretos por quadro** (save 05 e cidade), e o porte não fazia nenhum. Ele só desenhava DRAW_INDEX_2 e DRAW_INDEX_AUTO. Os desenhos indiretos (a quantidade vem da memória, escrita por um programa de computação), o DRAW_INDEX_OFFSET_2 e os disparos indiretos eram contados e jogados fora. É o jeito típico de desenhar partículas e efeitos gerados na placa. Achado pela revisão independente do código.
  - Dois programas de pixel são recusados porque usam a memória do grupo (`ds_write`, saves 04, 05, 06).
  - A enfermaria e quase todas as cenas usam as perguntas de oclusão (82 mil em 10 minutos na enfermaria). Corrige o registro anterior, que dizia que só o save 05 usava: as rodadas curtas de antes não chegavam lá.
- **Desenhos e disparos indiretos**, do jeito do shadPS4: a placa lê os números direto da cópia da memória do jogo que ela já mantém, sem esperar nada, e desenha com `vkCmdDrawIndirect`/`vkCmdDrawIndexedIndirect` e dispara com `vkCmdDispatchIndirect`. A tabela de argumentos vem do pacote SET_BASE; o buffer de índices vem de INDEX_BASE, INDEX_BUFFER_SIZE ou do último DRAW_INDEX_2. Valem as formas simples e as "multi" (várias numa chamada), o DRAW_INDEX_OFFSET_2 e o disparo indireto das duas filas (gráfica, por deslocamento; de computação, por endereço). Ainda ficam de fora, contados no log ("not drawn"): o desenho indireto com a própria quantidade de desenhos na memória (DRAW_INDEX_INDIRECT_COUNT_MULTI) e os indiretos de "quads"; são uns 24 por quadro na cidade.
- **Lugares de textura:**
  - o arranjo de texturas dos programas passou de 2.048 para 8.192 lugares. Na cidade ficam uns 4.500 em uso e só 11 texturas recusadas (ilegíveis), contra 3.764 antes;
  - o porte agora guarda a memória e a vista de cada imagem. Quando os lugares acabam, ou quando as texturas passam de 2 GB na placa, ele devolve primeiro as que nenhum desenho pediu nos últimos 5 s: apaga a imagem e dá o lugar para outra. As recusadas são tentadas de novo a cada 5 s;
  - com 2.048 lugares a cidade ficava trocando sem parar (640 trocas em 3 minutos). Com 8.192 não houve troca nenhuma;
  - como o tamanho do arranjo entra nos programas traduzidos, o driver recompila tudo uma vez (primeiros ~100 s pesados na primeira rodada).
- **Correções confirmadas pela revisão independente** (23 agentes, só leitura, cada achado conferido por dois céticos):
  - oclusão: as contagens agora chegam ao jogo na ordem em que foram feitas. Antes, uma contagem velha podia passar por cima de uma nova, por causa da ordem em que os lotes de comandos voltam a ser usados. Os resultados são lidos assim que o lote termina, e cada pergunta guarda o número da rodada que deu a sua contagem;
  - oclusão: uma pergunta cujas vagas já tinham sido lidas antes do despejo de fechamento perdia a contagem;
  - os índices dos "quads" eram dados como livres numa janela em que o lote que ainda os lia não tinha sido enviado.
- Aviso único no log quando um programa de computação escreve num buffer "por thread" (bits ADD_TID/SWIZZLE do descritor, o jeito do PS4 de guardar memória de rascunho), que o porte não posiciona assim. Não apareceu nas rodadas.
- Linha periódica do log: lugares devolvidos, desenhos e disparos indiretos por quadro, e os que ficaram de fora.
- Conferência: zero mensagens da camada de validação (save 05, 110 s; save 10, 120 s), 574 programas de vértice batem com o interpretador, 1.335 módulos passam no `spirv-val`.

### 16/11/2026 — Ordenação das partículas sem atropelo entre as metades do grupo
- O programa A16FA93A (roda em todos os saves testados, a partir dos ~13 s) ordena as partículas de cada grupo de 64. É um "merge sort": cada passada lê os itens que todas as 64 threads gravaram na passada anterior, alternando entre dois buffers, sem nenhuma barreira. No PS4 as 64 threads de um grupo andam num passo só, e isso funciona. Numa placa NVIDIA o grupo anda em duas metades de 32, e uma metade pode ler antes de a outra gravar: a ordem sai errada e as partículas piscam. É o mesmo programa do PR #5310 do shadPS4 ("partículas piscando em placas que não são AMD").
- Correção, só para esse programa (reconhecido pelo nome, com grupo de 64):
  - uma barreira depois de cada escrita em buffer;
  - para todas as threads chegarem juntas a essas barreiras, cada desvio do programa passa a ser decidido pelo grupo inteiro, como a "onda" de 64 do PS4 decide, e não por metade. Cada thread põe sua resposta numa palavra da memória do grupo, todas esperam e todas leem; são três palavras em rodízio, uma barreira por decisão.
- Conferência: o módulo passa no `spirv-val` (17 decisões do grupo, 3 barreiras de escrita, 1 de início), a camada de validação não dá nenhuma mensagem, 971 programas de vértice batem com o interpretador, e o jogo segue sem travar. Velocidade no cais: 17,1 ms por quadro com e sem a correção.

### 16/11/2026 — Conferência: o que a CPU do jogo lê de volta da placa
- Exposição (função 0x171610 do executável): a cada quadro ela soma a luminância medida pela placa, bloco a bloco da tela (625 blocos, num buffer descrito por um descritor da placa), do quadro anterior e sem esperar, e calcula a exposição. Medido no porte, no cais: o buffer chega com 225 valores diferentes de zero, que mudam de um quadro para o outro. A escrita dos programas de computação volta certa para a memória do jogo.
- Blocos de controle das partículas (0x3f3ed0) e "encaixe" de malhas das colisões (0x3fed00): leem a área de partículas, escrita pelos programas de computação, pelo mesmo caminho.
- Par produtor → consumidor sem pacote de espera (achado do Castlesea): o porte só punha barreira entre dois programas de computação quando o jogo pedia.
  - Medida com o PC livre, no cais, em rodadas alternadas: barreira depois de todo programa que escreve memória custa uns 5 ms por quadro (17–20 → 22,6–24,5 ms; 600 barreiras por quadro).
  - Tentei uma regra mais fina: barreira só quando o programa seguinte lê ou escreve uma faixa que os anteriores escreveram. Não adiantou (536 barreiras). Os programas de partículas escrevem todos o mesmo buffer grande, cada um na sua parte, e pela faixa do descritor não dá para separar. Foi por isso que o Castlesea precisou de uma lista conferida à mão.
  - Decisão: a barreira entra antes do consumidor conhecido, o programa 03E4B72E (que lê o que o E902349D escreveu), com custo praticamente zero. Os programas agora são reconhecidos pelo nome que têm nos arquivos de shader do jogo (o primeiro hash da descrição "OrbShdr" depois do código), o mesmo nome que os outros portes usam, e esse nome aparece no log de cada programa de computação.
- Resumo periódico do porte (a cada 10 s): uma linha nova com os lugares de textura em uso (planas e de volume), texturas vistas, MiB enviados, texturas sem lugar, pipelines feitos, imagens de desenho e programas de computação. Serve para as rodadas longas do passo seguinte.

### 16/11/2026 — Oclusão: o brilho das luzes conforme o que está à vista
- Como o jogo pergunta (fatos do build antigo, conferidos no porte): ele zera um bloco de memória e manda o pacote EVENT_WRITE "despejar contadores" (tipo 57, índice ZPASS_DONE) no começo do bloco. Depois desenha uma forma pequena no lugar de uma luz, sem escrever cor nem profundidade, e manda outro despejo 8 bytes adiante. A placa do PS4 escreve 8 contadores de 64 bits, 16 bytes um do outro, com o bit 63 marcando "escrito". Mais tarde a CPU lê `fim − início`.
- No save 05 (barreira da D.U.P. à noite) são 8 blocos por quadro, em pares. O bloco par mede a parte da forma que a profundidade deixa ver (0 a 8 amostras); o ímpar, com o teste de profundidade desligado, mede a forma inteira. O brilho de cada luz sai da conta visível ÷ total. Nas outras cenas testadas (enfermaria, cais, cidade de dia, ponte, carro do Reggie), o jogo não pergunta nada.
- Antes, o porte ignorava o pacote: os blocos nunca ficavam "escritos". Além disso, ele descartava os desenhos de teste, porque eles não escrevem nada.
- Agora:
  - cada despejo é respondido com os contadores marcados como escritos;
  - os desenhos entre os dois despejos são desenhados de verdade, cada um dentro de uma pergunta de oclusão do Vulkan (contando amostras, `occlusionQueryPrecise`);
  - o resultado não é esperado: no despejo de fechamento vai o último valor que a placa já deu para a mesma pergunta (um quadro antes), como no build antigo;
  - uma pergunta é identificada pelo bloco e pelo primeiro desenho dela, porque o build antigo achou que misturar perguntas do mesmo bloco faz os faróis piscarem.
- As vagas de pergunta são 32 por lote de comandos, zeradas no começo do lote e lidas quando o lote volta a ser usado (já terminou na placa).
- Resultado no save 05: as lâmpadas à vista ganham halo, e a luz vermelha da torre também. Ao fim da rodada o log mostra quantas perguntas, desenhos contados e resultados visíveis houve. Com a validação ligada: 5.998 perguntas e zero mensagens.

### 16/11/2026 — Número da thread nos programas de computação (partículas da cidade)
- Levantamento dos 763 programas de computação que o jogo usou nos saves 01, 01b, 03 e 05 a 10 (45 s cada). Com `--shader_dump=1`, o código de cada programa traduzido agora fica em `local\captures\gcn\`, com o tamanho do grupo e da memória do grupo no nome.
- No PS4, 64 threads andam juntas, num passo só. Numa placa NVIDIA elas andam em dois grupos de 32. A preocupação era o jogo trocar dados entre threads contando com esse passo único (o pisca-pisca de partículas do shadPS4, PR #5310). O que os programas fazem de fato:
  - os 625 `readlane` leem valores guardados antes com `writelane` numa vaga fixa, e o porte já acertava esse caso;
  - dos 8 programas que usam a memória do grupo, 2 têm as barreiras do próprio jogo. Os outros 6 (partículas da cidade, ruído simplex) guardam ali valores que não cabem nos registradores, cada thread na sua vaga, escolhida pelo número da thread (`v_mbcnt` com máscara -1).
- O porte respondia 0 como número de toda thread. As 64 threads de um grupo gravavam na mesma vaga e apagavam os valores umas das outras. Agora, quando a máscara é uma constante, o `v_mbcnt` dá o número real da thread (0 a 63, pela posição dela no grupo), como no PS4 e no shadPS4. Com a máscara de um registrador (o caso do contador de partículas, DS_APPEND), continua igual.
- Esses programas aparecem nos saves 06 a 10 (cidade). Conferência no save 10: 608 programas de vértice batem com o interpretador, 1.286 módulos passam no `spirv-val`, zero mensagens da camada de validação.
- Ainda não verificado: escritas em buffer que outra thread do mesmo grupo lê logo depois (o caso do PR #5310). Um filtro simples marca 137 programas, a maioria por engano (o mesmo registrador guarda descritores diferentes ao longo do programa). Fica para a comparação com o build antigo (passo 4), se aparecer partícula piscando.

### 16/11/2026 — Escritas pelo formato do buffer; programas recusados guardados
- A lista de "programas sem tradução" da conferência de 16/11 estava velha. DS_APPEND, V_WRITELANE e a operação 374 já eram traduzidos desde 15/11 01:36. As instruções "estranhas" (0xff800000, 0xdc833c89 e outras) só apareceram nas rodadas com a memória corrompida, que já foi corrigida. Nos testes de agora sobrava uma só: `buffer_store_format_xyz` (0xe0182000).
- Ela fica num programa de computação da enfermaria (o save manual de outubro): lê a cor de cada item de uma lista, multiplica pela cor de uma textura e grava de volta em três floats. Agora é traduzida.
- A escrita pelo formato do buffer (`buffer_store_format_x/xy/xyz/xyzw`) agora converte para o formato que o buffer declara: 32 bits copiados direto; 8 e 16 bits convertidos (normalizado, escalado, inteiro, float de 16 bits) e gravados só na parte da palavra que é deles. Antes, a forma `_x` gravava sempre uma palavra de 32 bits. Dois programas da enfermaria gravam números de 16 bits assim: metade dos itens caía no lugar errado e apagava o vizinho. Conferido: agora cada palavra sai com os dois números (`023e023e`).
- Escritas de 8 e 16 bits (`buffer_store_byte/short` e as convertidas) agora usam duas operações atômicas: duas threads que escrevem partes da mesma palavra ao mesmo tempo não se apagam mais.
- Os formatos compactados (10-11-11, 10-10-10-2...) não são convertidos: se um programa escrever num buffer assim, o log avisa.
- Com `--shader_dump=1`, o código de todo programa que o tradutor recusar (ou que escreva num formato não convertido) fica em `local\captures\refused\`, pronto pro `tools\gcndis.py`.
- `gpu_trace_dispatch` também mostra as palavras escritas em hexadecimal.
- Save de teste novo: `01b-enfermaria-outubro` (só o save manual de outubro, onde esse programa aparece).
- Conferência: 187 programas de vértice batem com o interpretador, 419 módulos passam no `spirv-val`, zero mensagens da camada de validação.

### 16/11/2026 — Correção: "Continuar" abria um save velho
- O jogo pede a lista de saves do mais novo para o mais velho e continua do primeiro. O porte datava cada save pela pasta, mas o Windows só muda a data da pasta quando um arquivo é criado ou apagado, não quando o jogo regrava o save; e uma pasta copiada fica com a hora da cópia. Assim o porte podia mandar o jogo continuar de um save antigo.
- Agora a data de um save é a do arquivo mais recente dentro dele (o save em si muda a cada gravação; uma cópia mantém as datas dos arquivos).
- Achado com o save de teste novo `04-carro-com-reggie` (o save do dono no build antigo, antes da cena do carro com o Reggie): o porte abria o save manual de outubro, na enfermaria; com a correção, abre o save automático mais recente, como o build antigo.
- A cópia do jogo e o build antigo mudaram para `D:\Games\inFAMOUS-Dev-legado` (feito por outra sessão); o `local\ssn.cfg` já aponta pra lá.

### 15/11/2026 — Tecla F7 no build antigo: foto + save para os testes do porte
- Novo programinha `save-capture` (`tools\save-capture\`): abre o build antigo pelo atalho de sempre e, com o jogo na frente, a tecla **F7** grava uma foto da tela e uma cópia das três vagas de save em `local\test-saves\NN-f7-<data>_<hora>\`, com um `LEIA.txt`. Dois bipes agudos = deu certo; um grave = falhou (motivo em `local\test-saves\save-capture.log`).
- A foto vem da duplicação de tela do Windows (o que o monitor mostra), recortada na área do jogo; se não der, da cópia de tela comum. Se o jogo estiver gravando um save na hora, a cópia é refeita até sair igual.
- F7 foi escolhida porque está livre nos dois builds (o build antigo usa F1–F5 e F8–F12).
- Atalho novo na área de trabalho: "inFAMOUS Dev (F7 guarda save)". O build antigo não foi alterado.
- Teste: com uma janela falsa no lugar do jogo, a foto, a cópia do save e o LEIA saíram certos. O caminho da tecla em si (F7 com o jogo na frente) ainda não foi testado com o jogo de verdade.

### 15/11/2026 — Correção de corrupção de memória; olhada na memória numa thread auxiliar (cais 17–19 ms, enfermaria no limite de 60)
- **Corrupção de memória (importante).** Numa caminhada de teste a imagem ficou toda estragada, a placa passou a levar 400 ms por quadro e o jogo começou a desenhar com programas "lixo": a memória do jogo tinha sido estragada. Causa provável: quando um programa de computação escreve na memória, a placa devolvia ao jogo o pedaço inteiro de 16 KB em volta, inclusive bytes que ela não escreveu, apagando o que o jogo tinha escrito ali nesse meio tempo. Com a mudança anterior (o fim da chamada não espera mais a placa) isso ficou bem mais provável. **A versão publicada antes (`11b7278`) tem esse risco.**
- **Correção:** cada escrita de um programa de computação marca também a linha de 64 bytes que tocou (um byte por linha, numa área própria), e a placa devolve só as linhas marcadas. Duas tentativas no caminho, descartadas: marcar com bits e operação atômica deixou o compute do começo do quadro 6 vezes mais lento; a primeira versão com bytes deixou a tela preta (a área nova faltava na descrição das ligações, e a validação do Vulkan acusou). Na versão final a cópia é feita em trechos contínuos, e o custo voltou ao de antes.
- **Olhada na memória toda numa thread auxiliar.** A procura pelas páginas que o jogo escreveu na memória inteira (2,2 ms) agora é pedida assim que o quadro vai pra janela, enquanto o jogo prepara o próximo; o primeiro lote do quadro seguinte espera ela acabar (assim nenhum lote perde uma página que ela achou). Opção `--gpu_early_whole_look` (ligada).
- **O último lote do quadro não espera mais a placa:** os índices dos quadriláteros da interface só são reaproveitados quando nada mais em voo os lê.
- **Conferência:** tradutor 959/959 programas iguais ao interpretador; validação do Vulkan 0 mensagens; spirv-val em 2017 programas, todos válidos; seis caminhadas de 95 s sem corrupção.
- **Medidas:** cais (save 03) 17–19 ms por quadro conforme o compute do momento; enfermaria (save 01) 16,7 ms, o limite de 60 do próprio jogo.
- **Travadas achadas nos testes (o dono não usou o PC):** (1) ~1,6 s no primeiro quadro depois de carregar; (2) ~0,4–0,5 s quando um efeito novo aparece: o porte monta o programa de computação na hora, na thread do jogo; (3) as fotos PNG das ferramentas de teste (0,6 s, só nos testes). A (2) é a próxima a resolver.
- **Testes separados das partidas do dono:** os testes agora usam a pasta `local\user-test` e gravam registro em `local\logs\tests`, e não rodam se o porte ou o build antigo estiverem abertos.

### 15/11/2026 — Velocidade: o fim de cada chamada do jogo não espera mais a placa (cais 22,8 → 19 ms)
- **Onde ia o tempo.** O jogo espera a placa terminar tudo antes de mostrar cada quadro. Os primeiros ~8 ms do quadro eram as chamadas de computação do jogo, e no fim de cada uma o porte parava até a placa acabar. A parte gráfica só começava aos 8,3 ms e, dali em diante, a placa é quem limita. Por isso cortar trabalho do porte na parte gráfica não mudava o quadro.
- **O que mudou.** No fim de uma chamada, o porte devolve o controle ao jogo na hora. Uma linha auxiliar espera a placa e só então faz as escritas que dizem ao jogo "a placa chegou aqui", na ordem, como a placa do PS4 faz sozinha. Só quem precisa do resultado espera. Opção `--gpu_deliver_late` (ligada por padrão). Um teste sem nenhuma entrega fez o jogo travar no carregamento: o jogo espera mesmo esses resultados.
- **Barreiras de memória do compute.** O que um programa de computação escreve só vale pro comando seguinte depois de uma barreira. Antes, a espera no fim de cada chamada escondia a falta dela. Agora o porte põe a barreira onde o PS4 põe: entre programas de computação quando o jogo pede (pacotes de espera e de limpeza de cache) e sempre antes de um desenho. São 12 ou 13 por quadro.
- **Procura de páginas escritas mais barata.** O Windows prepara a lista de resposta inteira a cada pergunta; o porte agora oferece só o tamanho que a faixa perguntada pode ter (5,1 → 3,9 ms por quadro).
- **Medidas:** cais (save 03) 22,8 → 18–19,5 ms em quatro rodadas, uns 53 quadros por segundo; enfermaria (save 01) 18,2 → 17,8 ms. Imagens iguais; validação do Vulkan com 0 mensagens.
- **Achado:** numa rodada o jogo levou 34 s até o primeiro quadro, sem nada no registro (pode ser o "às vezes não abre"). Causa ainda não achada.

### 15/11/2026 — Conferência andando pelo cais
- Nova opção de teste `--pad_walk=N`: a partir do segundo N o porte empurra o analógico esquerdo pra frente e gira a câmera devagar, pra ver o mundo de vários ângulos sem mãos.
- Andando 100 s pelo cais (save 03): galpões, redes, barris, o guindaste, a água com os postes e o farol aparecem sem defeito óbvio, com "Press ✗ to jump" e "GO TO LONGHOUSE" na tela. Faltam fotos de referência desses ângulos pra uma comparação ponto a ponto.

### 15/11/2026 — Conferência: a cena de introdução em vídeo toca inteira
- Jogo novo sem save, apertando X sozinho a cada 10 s (`--pad_cross_every=10`): a introdução em vídeo (1920x1080) toca do começo ao fim, com 1.690 imagens decodificadas e nenhuma preta: floresta, "A Sucker Punch Production", paisagens, o caminhão do exército. Depois o jogo começa no cartaz com o Delsin.
- **Achado:** logo em seguida o jogo pede "Hold Wireless Controller Sideways", o tutorial do grafite, que usa o sensor de movimento do controle. O porte manda o controle sempre parado, então um jogo novo para ali. Fica anotado com o controle (parado por enquanto).
- **Falso alarme, corrigido depois:** os quadros de 0,6 s a cada 15 s eram da própria ferramenta de teste (`--gpu_save_every=15` grava uma foto PNG da tela, o que leva 0,6 s). Sem ela não há esses engasgos.

### 15/11/2026 — Marco 5: vibração no DualSense
- Quando o jogo pede vibração, o porte liga os dois motores do DualSense (o forte, à esquerda, e o leve, à direita), por cabo ou Bluetooth, no formato público do controle (por Bluetooth com a soma de conferência que o controle exige).
- O comando dos motores usa uma ligação própria com o controle, pra não esperar a leitura dos botões.
- **Ainda não testado com o controle ligado.**

### 15/11/2026 — Correções do primeiro teste à mão (Alt fechava o jogo, mouse lento)
- **Teste do Gabriel:** analógicos e mouse funcionam. O Alt fechava o jogo (três vezes), o mouse estava pouco sensível e às vezes o jogo não abria pelo comando.
- **Alt.** A rotina que atende a janela, ao tratar o Alt (e o clique e a perda de foco), terminava sem devolver resposta ao Windows e caía num ponto de parada: o porte fechava. Agora toda mensagem não tratada vai pro tratamento padrão do Windows, e o Alt sozinho não abre o menu da janela.
- **Mouse.** Quase 3 vezes mais sensível, e ajustável: `--mouse_sensitivity=N` (padrão 16).
- **"Não abre às vezes".** Causa ainda não achada; o registro de cada execução era apagado pela seguinte. Agora o porte guarda os registros das 5 últimas (`local\logs\ssn.log`, `ssn.1.log` ... `ssn.5.log`), pra achar a causa na próxima vez.

### 15/11/2026 — Marco 5: DualSense lido direto
- O porte procura um DualSense (ou DualSense Edge) ligado por cabo ou Bluetooth e lê os botões, analógicos e gatilhos direto do controle (como dispositivo HID do Windows, sem programa intermediário). Ele é procurado a cada poucos segundos, então pode ser ligado com o jogo aberto. Os botões de um controle de Xbox, do teclado e do mouse continuam valendo junto.
- O formato dos dados do DualSense é público (o mesmo que o Linux usa); por Bluetooth, o porte pede uma vez o relatório de calibração, que faz o controle mandar os dados completos.
- **Ainda não testado com o controle ligado** (nas rodadas de hoje o DualSense estava desligado). Vibração, luz, giroscópio e touchpad (só o clique) ainda não.

### 15/11/2026 — Marco 5: mouse pra olhar ao redor
- Um clique dentro da janela do jogo prende o mouse (ele some e fica dentro da janela); o Alt, ou trocar de janela, solta. Com o mouse preso, mexer o mouse inclina o analógico direito (a câmera gira), o botão esquerdo é R2 (atirar) e o direito é L2 (mirar). O movimento é lido direto do mouse (entrada "raw" do Windows), sem a aceleração do cursor.
- **Ainda não testado com as mãos** (as rodadas de teste não mexem no mouse); a sensibilidade é um valor fixo por enquanto.

### 15/11/2026 — Marco 5: o som do jogo sai nas caixas do PC
- **Antes.** O porte mantinha o ritmo do som do jogo (o que faz o jogo andar na velocidade certa), mas jogava fora as amostras.
- **Mudança.** O jogo mistura tudo num canal principal de 8 canais a 48 kHz. O porte junta os 8 canais em estéreo (frente, centro e os surround somados com peso; o grave separado fica de fora), aplica o volume que o jogo pediu e manda pro dispositivo de som padrão do Windows (WASAPI, que já vem no Windows; o Windows converte pro formato do dispositivo). O ritmo continua sendo o do relógio do porte; o que não couber no buffer do dispositivo é descartado em vez de segurar o jogo. O alto-falante do controle (um segundo canal, mono) ainda não toca.
- **Resultado.** A música da abertura toca: 481.280 amostras em 10 s (48 kHz), nenhuma descartada.
- `--sound=0` deixa o porte mudo (pra rodadas de teste); o log diz a cada 10 s quanto tocou e o volume mais alto.

### 15/11/2026 — Marco 5 começa: controle (Xbox e teclado); o jogo novo funciona
- **O "jogo novo" não estava quebrado.** Sem save, o jogo mostra a tela de título com "✗ Continue" e espera alguém apertar X. O porte entregava um controle parado (nenhum botão, nunca), então ele esperava pra sempre.
- **Mudança.** O controle do PS4 que o jogo enxerga agora recebe o que o jogador faz com um controle de Xbox (o padrão do Windows, XInput, que já vem no Windows) e com o teclado, enquanto a janela do jogo está em primeiro plano. Os dois valem ao mesmo tempo. Teclado: W A S D = analógico esquerdo, setas = analógico direito, Enter ou Espaço = X, Backspace = bolinha, R = quadrado, F = triângulo, Q / E = L1 / R1, Z / C = L2 / R2, Shift = L3, Ctrl = R3, I J K L = direcional, Esc = Options, Tab = touchpad. Movimento e toque continuam parados.
- **Resultado.** Sem save, apertando X: tela de título, texto de abertura ("Seven years ago..."), e a introdução começa (o caminhão na floresta).
- Pra testes sem mãos: `--pad_cross_every=N` aperta X por um quarto de segundo a cada N segundos.
- **Ainda não:** controle de PlayStation (DualShock 4 / DualSense) direto, vibração, luz, movimento e toque.

### 15/11/2026 — Marco 4: os vídeos do jogo aparecem (decodificação H.264 de verdade)
- **Antes, pra entender.** Uma leitura em três partes: o tocador de vídeo do jogo (na desmontagem), o build antigo e o decodificador de H.264 que o Windows já tem. Os vídeos do jogo são H.264 puro (`movies/<pasta>/<nome>.bsf`). O jogo entrega um pedaço por vez e lê de volta só três campos: se veio imagem, a largura e a altura. Ele monta duas texturas com cada imagem (brilho e cor), espera as imagens na ordem de exibição, sem faltar nenhuma, e no fim pede as que ficaram presas no decodificador. Ele mesmo marca o tempo (29,97 imagens por segundo). Tipos de vídeo: abertura e cenas em 1920x1080, TVs do mundo em 256x144 e 640x360, interface em 544x304.
- **Mudança.** O porte passa cada pedaço ao decodificador de H.264 do Windows (Media Foundation, em software, sem baixar nada) e copia a imagem pronta pro formato que o jogo espera. Se o Windows não tiver o decodificador (edições "N" sem os recursos de mídia), o porte volta às imagens pretas de antes, com o vídeo mantendo a duração, e avisa uma vez no log.
- **Um detalhe que custou um teste:** o decodificador do Windows recusa uma amostra de saída que já usou uma vez; cada imagem ganha uma nova.
- **Resultado.** O vídeo de abertura aparece (as 308 imagens decodificadas, nenhuma preta): "Sony Computer Entertainment presents", o logo da Sucker Punch. A TV da enfermaria mostra o noticiário. O tempo do quadro não muda (o vídeo é decodificado na thread de vídeo do próprio jogo).
- Teste fora do jogo: `src\tests\h264_selftest.cpp` lê um vídeo do jogo e conta as imagens (a abertura: 309 imagens).

### 15/11/2026 — Marco 4: a cena da enfermaria (e outras internas) não sai mais branca
- **Sintoma.** Nas cenas de teste 01 e 02 (a enfermaria de Akomish, à noite) a imagem saía toda branca, só com o logo e as legendas. Antes isso parecia um vídeo de noticiário; não era.
- **Como foi achado.** A cena 3D era desenhada por inteiro (o porte mostrava a imagem certa sem a etapa final). Quem deixava tudo branco era a etapa que ajusta o brilho e as cores no fim do quadro. Comparando as constantes dessa etapa no cais e na enfermaria, a diferença era uma segunda tabela de cor (uma textura 3D de 32x32x32) que o jogo só usa em cenas internas. O porte tinha só 16 lugares pra texturas 3D, o jogo usa 22, e a que sobrava era trocada pela textura reserva, que é branca. A tabela de cor branca deixava a imagem inteira branca.
- **Mudança.** 256 lugares pra texturas 3D, e um aviso no log se algum tipo de lugar acabar.
- **Resultado.** A enfermaria aparece como na foto de referência (iluminação de lâmpadas, cortinas, a cama). Na cena 01 o quadro leva uns 17 ms (58 quadros por segundo).
- **Conferido:** 971 de 971 programas de vértice batem com o interpretador; 2.089 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan.
- **Ferramentas novas:** `--gpu_trace_dispatch=0x<endereço>` lista as texturas que um programa de computação lê e o começo do que ele escreve; o rastreio de desenho mostra os primeiros bytes de cada textura e os números das tabelas de constantes.

### 15/11/2026 — Marco 4: velocidade, 13ª rodada (programas com laços traduzidos como laços de verdade)
- **Antes, pra entender.** Uma leitura em três partes: o nosso tradutor, um levantamento dos 568 programas do jogo já capturados e como o build antigo e outros tradutores organizam o fluxo. Dos 568, 91 têm laços (172 laços ao todo), e todos têm a forma simples: uma entrada, uma volta, no máximo dois níveis um dentro do outro, nenhum fluxo irregular. Até agora o porte traduzia qualquer programa com laço como uma escolha de bloco repetida (um "switch" dentro de um laço), em que qualquer bloco pode vir depois de qualquer outro. Assim a placa precisa manter vivos todos os valores do programa o tempo todo, e não sabe onde os grupos de pixels voltam a andar juntos.
- **Mudança.** Cada laço do jogo vira um laço de verdade no programa da placa, e o que fica dentro e fora dele segue a ordem do próprio programa, cada trecho guardado por uma marca de "alcançado", do jeito que os programas sem laço já eram feitos. A ideia de usar marcas no lugar de saltos vem da técnica de eliminação de saltos de Erosa e Hendren, usada em tradutores parecidos. Cada pixel passa pelos mesmos trechos na mesma ordem que antes, então o resultado é o mesmo. O limite de segurança contra laço infinito passou a contar voltas de laço (65.536 no programa), não trechos (o antigo podia cortar a iluminação com muitas luzes). `--gpu_structured_flow=0` volta à forma antiga.
- **Resultado.** A iluminação caiu de 3,6 pra 1,85 ms e o trabalho da placa por quadro de 15,4 pra 12,3 ms. O quadro no cais caiu de 25 pra 22 ms (45 quadros por segundo); na cena 01, de 19,8 pra 17,1 ms.
- **Conferido:** 971 de 971 programas de vértice batem com o interpretador; 2.087 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan; nenhum programa caiu na forma antiga; imagem do cais igual à da forma antiga.

### 15/11/2026 — Marco 4: velocidade, 12ª rodada (a placa devolve sozinha o que a computação escreve)
- **Medido.** No começo de cada quadro o jogo faz 8 ou 9 chamadas seguidas de computação (as partículas), e cada uma espera a resposta antes da próxima: o jogo lê o resultado logo depois. Em cada chamada o porte ia duas vezes à placa: uma pro lote e outra pra copiar de volta pra memória do jogo os pedaços que os programas escreveram (1,1 ms por quadro só nessas segundas idas).
- **Mudança.** Um programa pequeno do próprio porte, no fim do mesmo lote, copia de volta os pedaços marcados e limpa as marcas. Sobra uma ida à placa por chamada. `--gpu_copy_back_on_card=0` volta ao jeito anterior.
- **Resultado.** O quadro no cais caiu de 27 pra 25,3 ms (39,5 quadros por segundo).
- **Conferido:** imagem do cais igual; zero mensagens da camada de validação do Vulkan no cais e na cena 02. O aviso de "jogo e computação escreveram o mesmo pedaço" deixa de ser contado nesse modo (a cópia acontece na placa); o caso continua tratado como antes (o porte olha esses pedaços antes de cada lote).
- **Testado e descartado:** perguntar ao Windows pelas páginas escritas em 4 partes ao mesmo tempo (o Windows responde uma de cada vez: nenhum ganho) e ler o primeiro pixel ativo do grupo na iluminação (nenhum ganho).

### 15/11/2026 — Marco 4: velocidade, 11ª rodada (decalques leem o quadro sem cópia)
- **Medido.** Por quadro, 44 cópias inteiras de imagens de 1920x1080 e 344 trocas de modo de imagem na placa. As etapas de decalques (17 etapas pequenas, de 1 a 11 desenhos cada) leem as imagens de material em que elas mesmas desenham (cor e normal); o porte copiava essas imagens no começo de cada etapa, o que custava uns 0,2 ms por etapa mesmo com um desenho só.
- **Como o build antigo faz.** O shadPS4 usa o modo da placa feito pra isso (VK_EXT_attachment_feedback_loop_layout, com o estado dinâmico): a imagem fica no lugar e é lida e escrita ao mesmo tempo. A RTX 4060 tem os dois.
- **Mudança.** O porte faz o mesmo quando a placa oferece: nada de cópia, a imagem entra nesse modo antes da etapa. `--gpu_feedback_loop=0` volta às cópias.
- **Resultado.** Trabalho da placa por quadro de 17,6 pra 14,9 ms; trocas de modo de 344 pra 177; cópias de 44 pra 1. O quadro no cais caiu de 29,1 pra 26,6 ms (de 34 pra 37,5 quadros por segundo).
- **Correção junto.** Com a pergunta por chamada da rodada anterior, apareceu uma vez, no carregamento, o aviso de que o jogo e um programa de computação escreveram o mesmo pedaço de memória entre duas perguntas. Agora, antes de cada lote, o porte olha também os pedaços que lotes adiantados ainda vão devolver e os buffers que o lote vai escrever; o aviso sumiu (custa 0,5 ms por quadro).
- **Conferido:** imagem do cais igual (o chão, onde ficam os decalques, com diferença média de 0,24 em 255); zero mensagens da camada de validação do Vulkan no cais e na cena 01.

### 15/11/2026 — Marco 4: velocidade, décima rodada (uma pergunta por chamada do jogo sobre as páginas escritas)
- **Por quê.** O porte perguntava ao Windows pelas páginas que o jogo escreveu antes de cada lote mandado à placa, umas 30 vezes por quadro. Os dados que uma chamada do jogo entrega já estavam escritos antes da chamada; o que muda no meio dela são só as escritas do próprio fluxo de comandos (marcadores, dados e cópias), que o porte mesmo faz.
- **Mudança.** O porte pergunta pelas partes que o jogo escreve todo quadro uma vez por chamada do jogo, e anota ele mesmo cada escrita do fluxo de comandos, que vai pra cópia da placa no lote seguinte.
- **Resultado.** O tempo gasto descobrindo páginas escritas caiu de 7,7 pra 4,6 ms por quadro. O quadro no cais caiu de 29,9 pra 29 ms; o resto virou espera pela placa no fim do quadro.
- **Conferido:** imagem do cais igual; zero mensagens da camada de validação do Vulkan na cena 02; nenhuma página escrita ao mesmo tempo pelo jogo e pela placa.

### 15/11/2026 — Marco 4: velocidade, nona rodada (a iluminação caiu de 9 pra 3,4 ms)
- **Antes, pra entender.** Uma leitura em quatro partes (o programa de iluminação do jogo, a nossa tradução dele e os projetos de referência, com uma revisão cruzada). O programa do jogo divide a tela em blocos de 16x16 pixels: cada bloco monta a lista das luzes que o tocam e depois cada pixel soma essas luzes. Ele não tem nada de errado, e um projeto de referência (kam0n4ik) roda esse mesmo programa em 1,6 a 1,8 ms numa placa mais fraca, sem mudar nada nele. A diferença estava na nossa tradução: no PS4, quem decide pular um trecho é o grupo de 64 pixels que roda junto; na nossa tradução cada pixel decidia sozinho. Dentro dos laços de luz, os pixels iluminados e os apagados seguiam caminhos diferentes, saíam de compasso, e a placa acabava rodando o laço várias vezes pro mesmo grupo. A correção do Dee0n não se aplica aqui (é sobre outro tipo de programa).
- **Mudança.** Nos programas de computação, os desvios passam a ser decididos em grupo, pelos pixels que a placa roda juntos (32 na NVIDIA), como o PS4 decide pelo grupo de 64. Um pixel de fora continua passando pelo trecho sem gravar nada, então o resultado é o mesmo.
- **Resultado.** A iluminação caiu de 9,1 pra 3,4 ms na placa, e as outras tarefas de computação do começo do quadro de 2,5 pra 1,9 ms. O quadro no cais caiu de 36,4 pra 29,9 ms (de 27 pra 33 quadros por segundo). `--gpu_wave_votes=0` volta ao jeito antigo.
- **Conferido:** 971 de 971 programas de vértice batem com o interpretador; 2.089 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan; imagem do cais igual (as únicas diferenças são as folhas das árvores, que balançam com o vento, e a pose do Delsin).
- **Achado na leitura, ainda não corrigido:** algumas leituras de textura do programa de iluminação não são reconhecidas pela tradução e voltam zero (uma delas é a máscara de sombra de cada luz). Fica anotado pra conferência.

### 15/11/2026 — Marco 4: velocidade, oitava rodada (escolher o programa de pixel de cada desenho ficou mais barato)
- **Medido.** Escolher o programa de pixel e as texturas de cada desenho custava 7 ms por quadro ao porte: 3,3 ms procurando as texturas na tabela das já enviadas (duas buscas por textura), 2 ms lendo os descritores (o porte reservava memória nova a cada desenho), 0,9 ms montando o resto e 0,5 ms nos amostradores.
- **Mudança.** Uma pequena tabela de lembrança na frente da tabela de texturas e da de amostradores (os mesmos poucos centos aparecem desenho após desenho), uma busca só por textura, e a leitura dos descritores reaproveita a mesma memória de um desenho pro outro.
- **Resultado.** De 7 ms pra 3,2 ms por quadro. O quadro no cais foi de 38,7 pra 37,2 ms: a placa recebe o trabalho mais cedo, e o resto do ganho virou espera pela iluminação, que continua sendo o gargalo.
- Com `--gpu_times=1` o log mostra as partes dessa escolha.
- **Conferido:** imagem do cais igual à anterior (diferenças só de animação); nenhum aviso novo.

### 15/11/2026 — Marco 4: velocidade, sétima rodada (desenhos mandados pra placa em pedaços)
- **Antes, pra entender.** Uma leitura em quatro partes (o código do porte, a desmontagem do jogo e o código do build antigo, com uma revisão cruzada) mostrou como o jogo fecha um quadro. Ele mantém um quadro na placa de cada vez: antes de entregar o quadro seguinte, espera um marcador que o fim do quadro anterior escreve. Ele não espera o sinal vertical da tela, e lê de volta no mesmo quadro só os dados das partículas (com espera) e a exposição da câmera (sem espera). Como o porte prepara os comandos dentro da própria entrega, a placa só pode adiantar trabalho dentro do mesmo quadro.
- **O que a medição mostrou.** Com um cronômetro novo por motivo de espera: dos 16 ms de espera por quadro, 13 ms ficavam no último lote do quadro. A placa recebia a maior etapa (2.076 desenhos) só aos 21 ms do quadro, e a etapa da iluminação aos 25 ms: até lá ela ficava parada enquanto o porte gravava.
- **Mudança, como o FixBuild faz (envio dos desenhos em pedaços).** Um lote que chega a 256 desenhos ou tarefas de computação vai pra placa na hora, sem esperar o próximo marcador. Dentro de uma mesma chamada do jogo, esses pedaços não perguntam de novo ao Windows pelas páginas que o jogo escreve todo quadro (os dados que a chamada usa foram escritos antes dela); qualquer escrita do próprio fluxo de comandos faz o próximo lote perguntar de novo.
- **Resultado.** Cais: de 40,5 pra 38 ms por quadro. Cena 02: de 34,7 pra 33,2 ms. Cena 01: de 35,3 pra 34,1 ms. A espera no fim do quadro caiu de 13 pra 9 ms. Agora a placa recebe a iluminação aos 21,5 ms e ela sozinha leva 9,3 ms: é o próximo alvo.
- `--gpu_piece_draws=N` muda o tamanho do pedaço (0 desliga; 128 e 1024 foram piores). Com `--gpu_times=1` o log mostra a espera por motivo e, em cada lote, o momento em que ele saiu.
- **Conferido:** imagem do cais igual à anterior; zero mensagens da camada de validação do Vulkan; nenhum aviso novo. **Achado nas cenas 01 e 02:** aos 75 s as duas mostram um noticiário de TV com a imagem toda branca e só a legenda, com e sem a mudança; deve ser um vídeo que o porte ainda não decodifica (fica pro passo do vídeo).

### 15/11/2026 — Marco 4: velocidade, sexta rodada (o porte não repete estado igual a cada desenho)
- **O que foi medido.** Cronômetros por parte do trabalho de cada desenho. Dos 15 ms que o porte gastava nos desenhos de um quadro: 6,8 ms escolhendo o programa de pixel e as texturas, 5 ms gravando os comandos, 1,3 ms pedindo memória atualizada e o resto em partes pequenas.
- **Mudança.** Cada desenho mandava pra placa umas 25 configurações (testes de profundidade e de estêncil, recorte, área de desenho, pipeline), mesmo quando eram iguais às do desenho anterior. Agora o porte guarda o que já mandou no lote e só manda o que mudou.
- **Resultado.** A gravação caiu de 5 ms pra 2 ms por quadro. O quadro inteiro caiu pouco (de 40 ms pra 39 ms), porque agora quem segura o quadro é a placa: ela trabalha 22 ms, e a iluminação por computação (9 ms) só começa quando o porte chega nela. O tempo que o porte economiza antes vira espera depois.
- **Também medido: descobrir as páginas escritas (8 ms por quadro).** Uma pergunta ao Windows sobre a memória inteira leva 2,2 ms. As perguntas feitas a cada lote somam mais: 2,9 ms sobre as partes que o jogo escreve todo quadro e 2,7 ms sobre as partes que os programas do lote apontam. Juntando numa pergunta só as partes separadas por até 4 MiB, o total caiu de 8,1 ms pra 7,0 ms. Ainda é caro: o próximo passo aqui é perguntar menos vezes (uma vez por entrega de comandos do jogo, não por lote).
- Com `--gpu_times=1` o log mostra o tempo do porte por parte do desenho e por parte da busca de páginas escritas.
- **Conferido:** imagem do cais igual à anterior; zero mensagens da camada de validação do Vulkan (ela acusaria um estado que faltasse); nenhum aviso novo no log.

### 15/11/2026 — Marco 4: velocidade, quinta rodada (lotes que escrevem na memória do jogo também vão sem espera)
- **O que foi medido primeiro.** Um cronômetro novo separa, dentro do quadro, o tempo do jogo do tempo do porte. No cais, de 48 ms por quadro, só 2 ms são do jogo. Os outros 46 ms são gastos dentro das entregas de comandos: 20 esperando a placa, 8 descobrindo páginas escritas e uns 18 preparando comandos.
- **O que os projetos de referência fazem.** No shadPS4 (conferido no código do build antigo) a leitura dos comandos roda numa thread separada, atrás do jogo, e o jogo só recebe o aviso de "a placa chegou até aqui" quando ela chega. A thread separada não daria ganho aqui, pela medição acima: o jogo não tem o que fazer enquanto espera. A segunda metade da ideia é a que serve.
- **Mudança.** Um lote com programas de computação que escrevem na memória do jogo ia pra placa e o porte esperava ali mesmo, pra devolver às páginas do jogo o que foi escrito. Eram 19 esperas por quadro. Agora esse lote também vai sem espera, e o que ele escreveu volta de uma vez na próxima espera. Enquanto não volta, os avisos que o jogo recebe (marcadores e interrupções) ficam numa fila, na ordem, e só são entregues depois que a memória voltou. Tudo é entregue antes de retornar a chamada do jogo que mandou os comandos.
- **Proteções.** Um pacote que copia memória pelo próprio leitor de comandos, ou que escreve mais do que um marcador, continua esperando tudo antes. Se o jogo escrever numa página que fica dentro de um buffer que um lote adiantado também escreve, o porte espera e devolve antes de copiar a página (não aconteceu nas duas cenas testadas).
- **Resultado.** No cais o quadro caiu de 48 ms pra 40 ms (de uns 21 pra 25 quadros por segundo) e as esperas, de 20 ms pra 12 ms. Na cena 02 (perto das cenas) o quadro leva 36,5 ms.
- `--gpu_late_writes=0` volta ao comportamento anterior. Com `--gpu_times=1` a linha de ritmo mostra o tempo do jogo e o do porte, e o log conta os lotes adiantados e as esperas completas.
- **Conferido:** imagem do cais igual à anterior; zero mensagens da camada de validação do Vulkan; nenhum aviso novo no log, nas duas cenas. O tradutor de shaders não mudou, então a conferência dele não foi repetida. Na cena 02 há um aviso que já existia: um programa de computação com uma instrução ainda sem tradução (0xe0182000).

### 15/11/2026 — Marco 4: velocidade, quarta rodada (programas de vértice traduzidos pro formato dos seus dados)
- **Mudança.** O tradutor agora descobre de onde vem o descritor de cada buffer que um programa de vértice lê. Na hora do desenho o porte lê o passo e o formato desses descritores e pede uma tradução com esses valores fixos; a placa então faz só a conversão que aquele formato precisa, em vez de testar todos os formatos a cada vértice. Uma tradução vale pra uma sub-rotina de busca e um conjunto de formatos; se outro desenho usar o mesmo programa com formatos diferentes, ganha a sua.
- **Resultado.** A etapa de materiais caiu de 9,3 ms pra 3,3 ms na placa, e a dos personagens de 1,35 ms pra 0,4 ms. O trabalho da placa por quadro caiu de 29 ms pra cerca de 23 ms. O quadro inteiro caiu pouco (de 55 ms pra uns 54 ms), porque agora quem limita é o que acontece fora da placa: o jogo, a preparação dos comandos e as esperas obrigatórias. Sobra na placa a iluminação por computação (uns 10 ms numa tarefa só).
- `--gpu_vertex_formats=0` volta à tradução genérica.
- **Conferido:** 972 de 972 traduções de shaders de vértice batem com o interpretador, já com os formatos fixos (5 programas sem comparação); 2.095 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan; imagem do cais igual à da referência.

### 15/11/2026 — Marco 4: velocidade, investigação da etapa de materiais (sem ganho ainda)
- **O que foi medido.** A etapa de materiais gasta cerca de 9 ms na placa. Testes, um de cada vez: com um programa de pixel trivial ela cai pra 1 ms; lendo zeros no lugar das constantes, não muda; com texturas três níveis mais grossas, não muda; com os desenhos limitados a 1 pixel, não muda. Conclusão: o custo não é por pixel. É por desenho, uns 7 microssegundos, e só aparece com os programas de pixel de verdade.
- **Causa confirmada.** Com o programa de pixel trivial, o driver descarta do programa de vértice tudo que não é posição; com o de verdade, o programa de vértice roda inteiro. Teste: um programa de pixel trivial que lê os dados que o vértice entrega fez a etapa voltar a custar 7,9 ms. O peso está nos programas de vértice (buscar e converter cada atributo de forma genérica, a cada vértice). A correção, traduzir cada programa de vértice já sabendo o formato dos seus atributos, fica pro próximo passo.
- **Duas mudanças que ficam (corretas, sem efeito medido na velocidade).** Quando o jogo declara que o programa de pixel de um desenho não descarta pixels nem altera profundidade, o teste de profundidade passa a ser feito antes do programa, como no PS4. E as tabelas de texturas passam a ser ligadas como posições consultadas na hora em que o programa roda.
- Com `--gpu_times=1` o log mostra também quantas vezes cada etapa recomeçou o desenho nos seus alvos.
- **Conferido:** 958 de 958 shaders de vértice batem com o interpretador (5 sem comparação); 2.081 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan.

### 15/11/2026 — Marco 4: velocidade, terceira rodada (a placa trabalha enquanto o jogo prepara o lote seguinte)
- **Mudança.** Quando o jogo chega num ponto em que enxergaria o resultado (uma escrita de marcador), e o lote gravado não deixa nada pra o jogo nem pra o porte ler de volta, o lote vai pra placa sem espera, e o porte continua gravando o seguinte. Até 47 lotes podem ficar adiantados; qualquer leitura de volta espera todos.
- **Por que é seguro.** Os shaders leem a cópia da memória que fica na placa. As páginas que o jogo escreveu são fotografadas na hora, num buffer intermediário, e a placa copia desse buffer na ordem dos lotes. O que o jogo escrever depois só chega à cópia depois do lote que já foi.
- **O que continua esperando.** Lotes com simulações ou outros programas de computação que gravam na memória do jogo (o começo do quadro, a iluminação, a medição de exposição), lotes com os quadriláteros da interface, a troca de textura e o fim do quadro. No cais, 12 dos 32 lotes do quadro vão sem espera.
- **Resultado.** O quadro no cais caiu de 61 ms pra cerca de 55 ms (de 16 pra 18 quadros por segundo). O ganho é pequeno porque os dois blocos mais pesados da placa (materiais e iluminação) ficam logo antes de lotes que precisam esperar.
- **Arrumação.** O arquivo `src\gpu\renderer.cpp` tinha ido pro repositório com fins de linha do Windows no commit `917c4fe` (por isso o diff enorme daquele commit); voltou ao padrão do projeto.
- `--gpu_async=0` volta a esperar cada lote. Com `--gpu_times=1` o log lista os lotes de um quadro e por que cada um esperou.
- **Conferido:** 958 de 958 shaders de vértice batem com o interpretador (5 sem comparação); 2.077 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan; imagem do cais igual à da referência.

### 15/11/2026 — Marco 4: velocidade, segunda rodada (escritas das simulações)
- **Causa.** As simulações do começo do quadro são centenas de tarefas de computação pequenas (600 a 860 por quadro, quase todas de um grupo só). Cada palavra que elas gravavam ia também, uma a uma, pras páginas do jogo, pelo barramento. Num teste sem essas escritas o bloco caiu de 26 ms pra 1 ms.
- **Mudança.** Os programas de computação agora gravam só na cópia da memória que fica na placa e marcam, numa tabela também na placa, cada pedaço de 16 KiB em que escreveram. No fim do lote o porte lê as marcas dos buffers que esses programas gravam (o tradutor descobre quais são seguindo de onde vêm os descritores) e copia de volta pras páginas do jogo só os pedaços marcados, de uma vez. Um programa que grava por um descritor que o tradutor não consegue seguir continua gravando palavra por palavra nos dois lugares (6 de 115 programas no cais).
- **Limite conhecido.** Se o jogo e um programa de computação escreverem no mesmo pedaço de 16 KiB entre duas conferências, a cópia de volta apaga o que o jogo escreveu ali. O porte detecta e avisa no log; no cais não aconteceu nenhuma vez.
- **Resultado.** O quadro no cais caiu de 84 ms pra cerca de 61 ms (de 12 pra 16 quadros por segundo). O trabalho da placa caiu de 53 ms pra 29 ms: simulações de 26 ms pra 2,3 ms; a cópia de volta ficou em uns 8 MB por quadro. Sobram a iluminação por computação (8,7 ms numa tarefa só) e os materiais (8,5 ms); fora da placa, 7,5 ms descobrindo páginas escritas e uns 20 ms do jogo e da preparação dos comandos.
- **Conferido:** 958 de 958 shaders de vértice batem com o interpretador (5 sem comparação); 2.075 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan; a imagem do cais continua igual à da referência, com as gaivotas (que são simuladas) voando.

### 15/11/2026 — Marco 4: velocidade, primeira rodada (a placa lê uma cópia da memória do jogo)
- **Medição.** `--gpu_times=1` lê o relógio da placa de vídeo no começo e no fim de cada lote de comandos e a cada troca de etapa, e registra no log quanto a placa trabalhou em cada etapa, mais uma linha de ritmo a cada 50 quadros. Resultado no cais: dos 76 ms de espera, 63 ms eram trabalho real da placa.
- **Causa principal.** A placa lia a memória do jogo direto das páginas do PC, pelo barramento. Cada vértice e cada constante lida por um shader fazia esse caminho. Num teste, com os mesmos dados dentro da memória da própria placa, as etapas que só desenham geometria ficaram de 5 a 12 vezes mais rápidas.
- **Mudança.** Os shaders passam a ler uma cópia da memória do jogo guardada dentro da placa (3.647 MiB). O Windows anota quais páginas o jogo escreve (recurso "write watch" do próprio gerenciador de memória, sem exceção nas threads do jogo), e antes de cada lote o porte copia só essas páginas pra placa. O que os shaders de computação gravam vai pros dois lugares, pra o jogo continuar enxergando.
- **Custo de descobrir as páginas.** Perguntar ao Windows sobre a memória inteira leva de 2 a 3 ms, e o jogo faz dezenas de lotes por quadro. Por isso a memória inteira é conferida uma vez por quadro; entre uma e outra, só as regiões escritas nos últimos quadros e as regiões apontadas pelos desenhos do lote (buffers de vértices, de índices, tabelas e constantes alcançáveis a partir dos registradores). Limite conhecido: um dado alcançado só por um endereço guardado dentro de outro buffer, escrito e usado no mesmo quadro, chega com um quadro de atraso.
- **Menos lotes.** O porte mandava um lote pra placa ao fim de cada envio de comandos do jogo (uns 107 por quadro). Agora só manda quando o jogo vai enxergar o resultado (uma escrita de marcador ou uma cópia de memória) e no fim do quadro: uns 34 por quadro. `--gpu_flush_submits=1` volta ao comportamento antigo; `--gpu_mirror=0` volta a ler direto as páginas do jogo.
- **Resultado.** O quadro no cais caiu de 95 ms pra cerca de 84 ms (de 10 pra 12 quadros por segundo). O trabalho da placa caiu de 63 ms pra 53 ms: a maior faixa de sombra foi de 5,9 ms pra 0,5 ms e a etapa de materiais de 17,8 ms pra 8,5 ms. O ganho total ainda é pequeno porque sobram três blocos: as simulações do começo do quadro (26 ms em 600 a 860 tarefas de computação pequenas), a iluminação por computação (9 ms numa tarefa só) e os materiais (8,5 ms).
- **Conferido:** 958 de 958 shaders de vértice batem com o interpretador lendo a cópia (5 sem comparação); 2.077 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan. A imagem do cais continua igual à da referência.

### 15/11/2026 — Marco 4: Delsin corrigido, texturas que mudam e texturas de uma dimensão em camadas
- **Delsin manchado.** Os vetores de relevo dos personagens chegam compactados em 10+10+10+2 bits. O PS4 tem dois formatos assim, e o nome de cada um lista os campos dos bits altos pros baixos; o porte lia os dois com os campos invertidos. Conferido com um dado real do jogo: na ordem certa o vetor tem comprimento 1,0003; na ordem antiga, 0,87. Corrigido no tradutor e no interpretador. O colete, o gorro e a pele do Delsin agora batem com a imagem de referência.
- **Texturas de uma dimensão em camadas.** O jogo usa esse tipo (faixas de 512x1 em 32 camadas) como rampas de cor dos tecidos. O porte não lia e punha um branco provisório no lugar; agora lê.
- **Texturas que mudam.** O porte guarda uma impressão digital de cada textura (amostras dos bytes na memória do jogo) e compara uma vez por quadro, na primeira vez que a textura é pedida. Se mudou, manda os pixels de novo pra mesma imagem na placa. Na cena do cais uma textura foi reenviada. Ainda não foi testado com vídeo, porque o vídeo ainda é tela preta. Uma mudança que não toque nenhuma amostra passa despercebida.
- **Ferramentas.** `--gpu_trace_buffers=1` (com `--gpu_trace_pass`) mostra os buffers entregues ao programa de vértice, o descritor de cada textura do programa de pixel e o que o programa de vértice entrega ao de pixel, calculado pelo interpretador (que antes só devolvia a posição).
- **Correção de registro.** A entrada anterior citava degraus de cor no céu. Não existem: no tamanho real o céu sai liso, igual ao da referência; o efeito era da miniatura usada pra olhar a imagem.
- **Conferido:** 958 de 958 shaders de vértice batem com o interpretador (5 ficaram sem comparação: usam uma instrução que o interpretador ainda não tem); 2.081 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan. A comparação continua olhando só a posição: os outros dados que o shader de vértice entrega ainda não são comparados, e foi neles que este defeito ficou escondido.

### 15/11/2026 — Marco 4: cor da luz corrigida (as sombras do sol estavam certas)
- **Correção de rumo.** A entrada anterior dizia que faltava a luz direta do sol perto da câmera por causa de uma malha simulada estragada. Estava errado. Comparando ponto a ponto com a imagem do build antigo, o cais fica mesmo na sombra (o sol é baixo). Os 96 triângulos desenhados antes dos objetos em cada faixa de sombra são 7 volumes fechados que o próprio jogo manda (caixas, algumas cortadas), e tapam a luz de propósito.
- **O defeito real.** As superfícies pintadas (tanques, guindaste) saíam roxas em vez de laranja e amarelas. A imagem da cena iluminada é gravada por um programa de computação. No PS4 essa gravação respeita a ordem das cores do descritor da textura: o que se grava volta igual quando é lido pelo mesmo descritor. O porte gravava numa ordem e lia em outra, então o vermelho e o azul chegavam trocados em toda leitura dessa imagem (os reflexos e a composição final da cena).
- **Correção.** A imagem criada por um programa de computação passa a guardar a ordem de cores do descritor por onde foi gravada. Se um programa gravar por uma ordem diferente da que a imagem já tem, o log avisa (esse caso ainda não é tratado).
- **Ferramentas novas.** `--gpu_trace_pass=N` (junto com `--gpu_trace`) lista cada desenho da etapa N: os registradores que decidem o que ele faz, pra onde vão os vértices e, nos desenhos de tela cheia, os dados entregues ao programa de pixel. Com `--gpu_probe_x` e `--gpu_probe_y`, registra o ponto depois de cada desenho que o mudou e também nas imagens que o desenho lê. `--gpu_trace_pass_to=M` e `--gpu_skip_pass_to=M` estendem as duas opções pra uma faixa de etapas.
- **Resultado.** As cores do cais batem com a imagem de referência. Diferenças que sobram: o céu sai com degraus de cor e o Delsin sai com o rosto e o gorro escuros.
- **Conferido:** zero mensagens da camada de validação do Vulkan, com as ferramentas novas ligadas; nenhuma mudança no tradutor.

### 15/11/2026 — Marco 4: primeira medição de velocidade no jogo
- O log passou a dizer, a cada 10 segundos, quanto tempo o quadro levou, quantos lotes de comandos foram enviados à placa de vídeo e quanto tempo se gastou enviando e esperando por ela.
- Medido no cais (6.200 desenhos por quadro): o quadro leva cerca de 95 ms (10 quadros por segundo). Desses, 76 ms são a placa trabalhando, em 110 lotes; os outros 19 ms são o jogo e a preparação dos comandos. Desligando os programas de computação o tempo da placa cai só 3 ms, então o peso está nos desenhos.
- Nada foi otimizado ainda. O próximo passo de velocidade é medir o tempo de cada etapa dentro da placa pra achar onde ele vai.

### 15/11/2026 — Marco 4: textos da interface
- O jogo manda os textos e outros elementos da interface como listas de quadriláteros, um tipo de desenho que a placa de vídeo do PC não tem. O porte agora transforma cada quadrilátero em dois triângulos, com uma lista de índices própria (vale com ou sem lista de índices do jogo).
- Resultado: o texto de orientação do jogo aparece na tela ("Move along the beach to the Longhouse") e não sobra nenhum desenho de fora do quadro.
- Conferido: zero mensagens da camada de validação do Vulkan; nenhuma mudança no tradutor.

### 15/11/2026 — Marco 4: ferramentas de sonda e a causa das sombras próximas
- **Ferramentas novas.** `--gpu_probe_x=X --gpu_probe_y=Y` (junto com `--gpu_trace`) registra no log o valor que cada etapa deixou naquele ponto de cada imagem em que desenhou, inclusive a de profundidade. `--gpu_show_pass=N` numa etapa que só desenha profundidade grava a imagem de profundidade dela (`gpu-depth-N.png`, branco = maior valor). A lista de etapas mostra também o programa de vértice do último desenho de cada etapa.
- **Sombras do sol perto da câmera.** Com as ferramentas deu pra seguir o problema até a origem. As contas do programa que aplica a sombra estão certas (trocando a leitura do mapa por valores fixos, o resultado sai certo). O que está errado é o conteúdo do mapa de sombras das duas faixas próximas: uma malha de 190 triângulos, que vem do mesmo pacote das simulações da fila de computação, sai com a geometria estragada e cobre quase o mapa inteiro com o valor "mais perto da luz possível". Tudo embaixo dela fica marcado como sombra. A faixa distante não é atingida.
- **Ainda não corrigido.** Falta achar qual simulação alimenta essa malha e o que nela sai errado. As suspeitas são as instruções acrescentadas hoje no tradutor (os contadores globais da placa e a multiplicação de 64 bits), que não têm conferência automática, porque o interpretador só roda programas de vértice.
- Conferido: as ferramentas rodam com zero mensagens da camada de validação do Vulkan; nenhuma mudança no tradutor nesta entrada.

### 15/11/2026 — Marco 4: contornos brancos e imagem clara demais resolvidos
- **Causa.** No PS4, o filtro de uma textura pode pedir que a placa converta a cor de sRGB pra luz linear na hora da leitura. O jogo usa isso em dois lugares do fim do quadro: o suavizador de bordas lê a imagem assim e converte de volta por conta própria, e a cópia final pra tela faz o mesmo. O porte ignorava o pedido, então a conversão de volta era aplicada sobre uma cor que nunca tinha sido convertida: nas bordas saíam contornos brancos, e na cópia final a imagem inteira clareava.
- **Correção.** O tradutor agora atende esse pedido nos shaders de pixel (a conversão é feita sobre a cor já filtrada). As texturas de material que usam o mesmo pedido também passam a ser lidas do jeito certo.
- **Sombras.** O tradutor passou a fazer a leitura de sombra que compara quatro pontos de uma vez (não era usada nesta cena, mas faltava).
- **Ferramenta:** a lista de etapas (`--gpu_trace`) mostra a faixa do teste de limites de profundidade quando ele está ligado.
- **Resultado.** A imagem do cais sai nítida, sem contornos e com contraste. Ainda sai escura demais: as duas faixas de sombra do sol mais próximas da câmera marcam quase tudo como sombra, então falta a luz direta do sol no chão e nos tanques. A faixa distante funciona.
- **Conferido:** 952 de 952 shaders de vértice batem com o interpretador (5 programas usam uma instrução que o interpretador ainda não tem e ficaram sem comparação); 2.067 shaders traduzidos passam no verificador oficial; zero mensagens da camada de validação do Vulkan.

### 15/11/2026 — Marco 4 começa: o porte chega ao jogo e mostra o cais
- **Vídeo (primeira versão).** `src\libs\videodec.cpp` implementa o decodificador de vídeo do PS4 (`libSceVideodec`, 6 funções). Ainda não decodifica: cada pedaço do vídeo recebe um quadro preto. O jogo marca o tempo do vídeo por conta própria, então o vídeo de abertura dura os 10 s dele (tela preta) e o jogo segue. Antes o jogo ficava parado esperando o vídeo.
- **Fila de computação.** No jogo, parte das tarefas de computação chega por uma fila separada da fila de desenho (simulações de partículas e de tecido, com programas de mais de mil instruções). A placa agora executa essas tarefas também. Com elas, um quadro do jogo tem cerca de 630 tarefas de computação.
- **Contadores globais da placa.** O PS4 tem uma memória pequena da própria placa, onde o jogo guarda os contadores das listas em que os programas acrescentam itens. O porte agora tem essa memória; as instruções que acrescentam e retiram itens funcionam, e os pacotes do jogo que a zeram e copiam dela também.
- **Instruções novas no tradutor:** contagem de vizinhos ativos, multiplicação com soma em 64 bits, e guardar/ler um valor numa posição fixa de um registrador (o compilador do jogo usa isso pra estacionar valores). Todos os programas de computação vistos no jogo agora são traduzidos (113).
- **Leitura além do fim de uma lista.** No PS4 a placa confere cada leitura e escrita de um programa contra o tamanho da lista: fora dela, a leitura devolve zero e a escrita não acontece. O porte lia o que estivesse na memória depois da lista. Era a causa dos triângulos pretos enormes que saíam do Delsin: o esqueleto dele mistura ossos com peso zero que apontam pra fora da lista, e o lixo lido ali estragava a conta. A regra vale no tradutor e no interpretador.
- **Ordem.** A placa agora termina os desenhos pendentes antes de qualquer pacote que muda a memória (marcas de "cheguei até aqui", cópias). O jogo usa essas marcas pra saber quando pode reaproveitar memória.
- **Ferramenta nova:** `--gpu_frame_at=N` faz `--gpu_save` e `--gpu_trace` olharem o primeiro quadro inteiro depois do segundo N, em vez de um número de quadro.
- **Resultado.** Com um save do começo do jogo em `local\user\savedata\CUSA00004`, o porte passa o vídeo de abertura, carrega o mundo e mostra o cais de Salmon Bay com o Delsin, sozinho, em uns 25 s. Roda a cerca de 8 quadros por segundo (6.200 desenhos por quadro), sem otimização.
- **O que ainda está errado na imagem:** tudo sai claro demais e com contornos brancos nas bordas; os textos da interface não aparecem; enquanto o mundo carrega, pedaços aparecem aos poucos. Com jogo novo (sem save), o jogo prepara o vídeo da introdução e não chega a tocá-lo.
- **Conferido:** 819 de 819 shaders de vértice batem com o interpretador; 2.061 shaders traduzidos (956 de vértice, 996 de pixel, 109 de computação) passam no verificador oficial; zero mensagens da camada de validação do Vulkan.

### 15/11/2026 — Marco 3: a imagem desbotada era a tela de espera do jogo
- **O que foi medido.** A etapa do ajuste final multiplica a imagem pela exposição, tira cor, aplica contraste, escurece as bordas, passa a curva de tons e mistura duas tabelas de cores (uma neutra de 4x4x4 e uma de 32x32x32). Os números que o jogo entrega a essa etapa foram impressos ao longo da execução. Antes de a cena carregar: tirar cor 0% e só a tabela neutra. Com a cena atrás do logo: tirar 65% da cor e usar só a tabela de 32x32x32, que clareia os pretos e puxa pro rosa. As duas tabelas chegam certas na placa (a neutra é uma rampa exata; a outra varia suave nos três eixos). O medidor de exposição devolve valores coerentes (luz média 0,011; exposição perto de 9,5).
- **Conclusão.** A imagem desbotada não era erro de desenho. É o visual que o próprio jogo pede pra cena enquanto a tela do logo está na frente. O que estava errado era o porte nunca sair dessa tela.
- **Por que não saía.** (1) O vídeo de abertura (`splash_europe.bsf`, H.264 puro, 308 quadros) nunca terminava: o decodificador de vídeo do PS4 ainda não existe no porte, e o jogo só começa a sequência inicial quando o vídeo acaba. (2) Os saves que o porte usava eram de um jogo novo, parado antes do vídeo da introdução (`v_vor_opening_no_text.bsf`), que o jogo prepara e não chega a tocar.
- **Teste que confirmou** (código de teste, fora do repositório): com um decodificador que devolve quadros pretos e com o save de teste do começo do jogo (`local\test-saves\03-comeco-do-jogo`), o vídeo de abertura passa em 10 s, a sequência inicial do jogo percorre as 28 etapas e, aos 25 s, o porte mostra o jogo: o cais de Salmon Bay com cores vivas, o mesmo lugar da foto de referência do build antigo. Aos 60 s o céu e o tom das cores batem com a referência.
- **Defeitos vistos no jogo**, pros próximos passos: o corpo do Delsin sai preto e depois vira triângulos pretos enormes que cobrem a tela; há contornos brancos nas bordas dos objetos; o céu demora a aparecer; os textos da interface não aparecem.
- **Ferramenta nova:** `--gpu_save_every=N` grava uma imagem a cada N segundos (`gpu-t<segundo>.png`). O jogo anda pelo relógio, então execuções se comparam pelo segundo e não pelo número do quadro.

### 14/11/2026 — Marco 3: leitura da arrumação 14 desfeita; pista pras cores
- **Correção de um erro.** Uma entrada anterior desta data (commit `a751a1c`) dizia que o logo da abertura apareceu porque o código passou a ler a arrumação de memória 14. Não era verdade: o logo é uma textura comum (512x256, arrumação 13) e já aparecia antes. Foi conferido rodando o código antigo. O "retângulo branco" visto na etapa anterior não se repetiu, e a causa dele não foi encontrada (suspeita, não conferida: a textura foi enviada à placa antes de o jogo terminar de carregá-la; ainda não há detecção de mudança de textura).
- **O passo foi desfeito.** `src\gpu\textures.cpp` voltou a ser idêntico ao do commit `6fdf72f`. Neste jogo, toda textura com arrumação 14 é uma imagem que o próprio jogo desenha. A memória do jogo não tem o conteúdo delas, porque a placa ainda não grava as imagens de volta. Ler dali dava zeros, e a cena atrás do logo ficava preta (conferido no quadro 450, na mesma hora em que o código antigo mostra a cena). O commit `a751a1c` saiu com esse defeito; este o corrige.
- **Pista pro problema das cores.** Três imagens são lidas como textura antes de o jogo desenhar nelas pela primeira vez: `0x10fb600000`, `0x10fbe00000` e `0x11080a0000` (esta é o histórico de uma etapa em um quarto da resolução, que mistura o quadro atual com o anterior). Nessa hora o código entrega branco. Com zeros no lugar, a cena inteira ainda está preta 13 segundos depois. Ou seja: o que é lido nesse primeiro quadro parece ficar preso na cadeia que passa dados de um quadro pro outro (etapas 45 a 48 e a imagem iluminada do quadro anterior). É o primeiro lugar pra procurar a causa das cores desbotadas.
- Também conferido: as contas "à moda antiga" da GPU que o tradutor trata como contas comuns (multiplicação, inverso e raiz com regras próprias pro zero) não aparecem em nenhum shader do jogo, então não são a causa.
- **Onde a cor some.** Olhando as etapas uma a uma no mesmo instante: a cor do material sai certa e bem colorida (parede vermelha, janela azul) antes da etapa 14. A etapa 14 aplica a chuva nas superfícies e converte essa cor pra codificação sRGB, o que a deixa clara e pastel; isso é o esperado, e o shader de iluminação desfaz a conversão por conta própria. A imagem iluminada (depois da etapa 52) é escura mas tem cor: o céu sai alaranjado. A imagem final sai cinza-rosada. Então a cor se perde depois da iluminação. A imagem do brilho também foi olhada e está certa (preta, com o clarão quente da lâmpada). Sobra a etapa do ajuste final (a 115 nesse trecho): o valor da exposição, a curva de tons ou a leitura da tabela de cores.
- Descartado: a tabela de cores (32x32x32) e as outras cinco texturas de volume não mudam na memória do jogo depois de enviadas à placa (conferido em 18 s), então não é tabela desatualizada.
- Conferido depois de desfazer: o quadro 450 mostra o logo; com `--gpu_skip_pass=118` mostra a cena iluminada como antes; zero mensagens da camada de validação.
- Cuidado pra próximas comparações: a abertura é uma cena com cortes de câmera que anda pelo relógio, não pelo número do quadro. O mesmo quadro 450 cai em segundos diferentes conforme a velocidade (15 s sem a camada de validação, 22 s com ela) e mostra coisas diferentes. Comparar imagens tiradas no mesmo segundo.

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
