# DLSS no porte (plano)

Passo 3 da ordem combinada com o dono para chegar a 144 quadros por segundo (6,9 ms por quadro). Aqui ficam os fatos que já se sabem e a ordem dos passos. Regra do `AGENTS.md`: de outros projetos, só fatos e o jeito de fazer, nunca código.

## Por que e quando

- O DLSS desenha a cena com menos pixels e completa a imagem final. Ele corta o trabalho da **placa de vídeo** (no mercado à noite, uns 10,2 ms por quadro em 21/11).
- No mercado (o lugar mais pesado) o quadro é segurado pelo **leitor** dos comandos (uns 9,8 ms) mais o trabalho próprio do jogo (uns 3 ms), um depois do outro, enquanto a placa trabalha ao mesmo tempo. Ali o DLSS dá pouco por enquanto (a 720p, uns 0,45 ms).
- Mas nos lugares mais leves a placa já segura o quadro: no túnel com combate, a 720p, de 86 para 122 quadros por segundo (21/11). Ali o jogo espera a placa terminar a computação que acabou de mandar (`docs/jogo-e-porte-juntos.md`, "O jogo esperando a placa").
- Para os 144: o leitor e o jogo juntos abaixo de 6,9 ms, e a placa também. O DLSS é a parte da placa.

## Fatos do build antigo (trabalho anterior deste projeto)

- O anti-serrilhado do jogo é o **SMAA T2x**. O desenho final dele (o "resolve", programa de pixel `a6d23116`) lê exatamente o que o DLSS pede: a cor depois do ajuste de tons (RGBA8), a profundidade da cena e os vetores de movimento (RG16F). A interface é desenhada por cima do resultado dele.
- O jogo mexe a câmera entre duas posições de 1/4 de pixel, quadro sim, quadro não (o "jitter" do T2x). O índice da posição fica na constante do desenho de pesos do SMAA, dois desenhos antes do resolve.
- O tamanho em que o jogo desenha vem de oito valores 1920 e 1080 escritos no próprio código, na função que monta os tamanhos do renderizador. O build antigo trocava esses valores na carga (720p, 480p, ou acima de 1080p) e tudo o que o jogo cria segue o tamanho novo: as imagens, a interface e a câmera.
- Nas cenas de vídeo do motor o jogo desliga o SMAA e desenha a 720p; o build antigo passava esses quadros pelo DLSS também.
- O DLSS do build antigo entrava pelo Streamline da NVIDIA, com as DLLs do próprio jogador numa pasta ao lado do programa. O dono achou o resultado fraco.

## Fatos da comunidade (pesquisa na nuvem de 21/11, US$ 4,05)

Relatório completo em `C:\Claude folder\cloud-research\relatorios\2026-11-21_0428-dlss-no-bloodborne-emulado\relatorio.md`.

- **Bloodborne, fork do shadPS4 de eFMann** (o mais completo, DLSS em versão lançada):
  - baixa a resolução trocando bytes do executável na carga ("Resolution" e "Decoupled UI" da comunidade); no modo "Decoupled" só a cena 3D encolhe, o pós-processamento e a interface ficam no tamanho da tela;
  - o DLSS entra no primeiro desenho da interface (achado pelo código do programa) ou no lugar da passada que aumenta a cena;
  - desligam o anti-serrilhado, a aberração cromática e a profundidade de campo do jogo; o desfoque de movimento vira cópia simples (ele deixava rastros);
  - o jitter é deles (sequência de Halton, 8 posições ou mais), só nos desenhos da cena: telas cheias, desenhos de até 6 índices, interface e máscaras de stencil ficam sem;
  - texturas: viés de nível de detalhe de log2(render/saída) − 1, senão ficam borradas;
  - o DLSS é chamado pela NGX da NVIDIA, por uma DLL ponte pequena carregada na hora; `nvngx_dlss.dll` vai ao lado do programa.
- **bbport** (porte nativo do Bloodborne, dono das próprias imagens, como nós): tentou imagens menores "por baixo" com o jogo achando que desenhava em 1080p; ficou caro (cópias a cada quadro) e voltou a trocar o tamanho do jogo na carga.
- **Porte de Second Son de kam0n4ik** (o mesmo jogo, a mesma atualização 1.07):
  - o motor guarda dois tamanhos, o da tela e o de desenho (caminho do PS4 Pro), ambos escritos no código; eles gravam um tamanho de desenho menor antes de começar, e o motor deriva sozinho os buffers de metade, um quarto e a grade de luz. O desenho final do próprio jogo escala a cena para a imagem da tela;
  - a passada `CFxVelocityBuffer` grava vetores de movimento RG16F no tamanho de desenho (câmera e objetos); a profundidade é D32F **invertida**; o ajuste de tons mais o SMAA T2x gravam RGBA8 no tamanho de desenho;
  - a interface sobrescreve a profundidade da cena: copiam a profundidade e os vetores quando a passada de velocidade termina;
  - o DLSS entra no primeiro desenho na imagem da tela que lê a cena RGBA8 do tamanho de desenho; a saída do DLSS toma o lugar dessa textura e o jogo desenha a interface em 1080p por cima. Vídeos e menus não passam no teste e ficam como estão;
  - jitter próprio (Halton) nos desenhos da cena antes da passada de velocidade, e **o jitter do SMAA T2x desligado** (com os dois juntos a imagem borrava);
  - armadilha da NVIDIA: a extensão `VK_NVX_binary_import` liga o CUDA, que quer uns 48 GiB de endereços abaixo de 1 TiB. A memória do jogo já tinha ocupado essa área e a criação do dispositivo falhava; a saída foi ligar o CUDA antes de reservar a memória do jogo;
  - custo do DLSS numa RTX 2060: 2,6 ms (Qualidade), 4,2 ms (Desempenho).

## Como encaixa neste porte

- **Imagens menores sem truque:** o porte cria cada imagem com o tamanho que os registradores do desenho dão (`ColourTarget`, `DepthTarget`, `CreateTargetImage`). Se o jogo desenhar num tamanho menor, as imagens do porte encolhem sozinhas.
- **Presos em 1920x1080 hoje:** `IsScenePass` e `kWidth`/`kHeight` em `src/gpu/renderer.cpp`, e `geometry_view.cpp`. Precisam seguir o tamanho de desenho.
- **Modo base:** `sceKernelIsNeoMode` responde 0 (PS4 comum). Falta conferir se o caminho de dois tamanhos funciona nesse modo.
- **Endereços abaixo de 1 TiB:** a memória do jogo também fica abaixo de 1 TiB (`src/core/addrspace.h`), mas o porte só reserva o que usa e deixa livre de `0x50'0000'0000` até 1 TiB. **Conferido em 21/11:** com a memória do jogo já reservada, o dispositivo é criado com as extensões da NVIDIA (que ligam o CUDA) e a NGX inicia; a armadilha do outro porte não aparece aqui.
- **Código da NVIDIA (decidido em 21/11):** entra por uma DLL ponte à parte, `dlss-bridge\ssn_dlss.dll`, com licença MIT, a única parte que fala com a NGX. O porte (GPL-3) a carrega na hora e roda como antes sem ela. O kit da NVIDIA (cabeçalhos, biblioteca de importação e licença, 4,5 MB) fica em `third_party\DLSS`, baixado por `tools\fetch-deps.ps1 -Dlss`; `nvngx_dlss.dll` fica em `local\dlss\` (`dlss_dir`) ou ao lado do programa. Nada da NVIDIA entra no repositório.

## A ponte (21/11)

- `--dlss=quality` (ou `dlaa`, `balanced`, `performance`, `ultra_performance`; `off` é o padrão) carrega `ssn_dlss.dll`, pede à NGX as extensões do Vulkan que o DLSS quer, cria o dispositivo com elas e inicia a NGX. `--dlss_dir=` diz onde está `nvngx_dlss.dll`; `--dlss_verbose=1` põe as linhas da NGX no log (ela sempre escreve as dela em `local\logs\ngx\`).
- Na RTX 4060 (21/11): instância `VK_KHR_get_physical_device_properties2`; dispositivo `VK_NVX_binary_import`, `VK_NVX_image_view_handle`, `VK_KHR_buffer_device_address`, `VK_KHR_push_descriptor`, e o recurso `bufferDeviceAddress` ligado.
- Tamanhos que o DLSS pede para 1920x1080, lidos dele: DLAA 1920x1080, Qualidade 1280x720, Equilíbrio 1114x626, Desempenho 960x540, Ultra desempenho 640x360.
- O identificador: um GUID próprio do projeto com o tipo de motor "custom" (sem um número dado pela NVIDIA, é o caminho que o guia manda).
- Ainda não muda a imagem.

## O DLSS no jogo (21/11)

- **Como entra:** quando termina o passo dos vetores de movimento (uma imagem RG16F do tamanho da cena, desenhada com a profundidade da cena), o porte guarda uma cópia dessa profundidade numa imagem própria: o jogo a apaga antes do último passo. No último passo, o DLSS recebe a cena (a imagem que o último passo leria, já com o anti-serrilhado do jogo e os desenhos que vêm depois dele), a profundidade guardada e os vetores, e escreve uma imagem própria do tamanho da imagem final (1920x1080). O último passo do jogo roda normal, mas lendo a imagem do DLSS no lugar da cena (o jeito do porte de kam0n4ik: o que mais esse passo fizer continua). A interface vem por cima, em 1080p.
- **Valores:** vetores com escala (−largura, −altura) da cena (o jogo grava "atual − anterior" em fração da imagem, y para baixo; o DLSS quer pixels apontando para o quadro anterior); profundidade invertida; `MVLowRes`; cor depois do ajuste de tons (`IsHDR` desligado); o jitter próprio (abaixo). O histórico recomeça quando um quadro fica sem DLSS. `--dlss_motion_flip=1` troca o sinal dos vetores, para testar.
- **Tamanho da cena:** com `--dlss=<modo>` e sem `render_scene_height`, a cena segue o modo, em múltiplos de 8 como o carregador pede: Qualidade 1280x720, Equilíbrio 1112x624 (o DLSS sugere 1114x626), Desempenho 952x536 (sugere 960x540), Ultra desempenho 640x360. Só quando `ssn_dlss.dll` e `nvngx_dlss.dll` estão lá; sem eles o jogo fica no tamanho e no balanço dele. O DLAA (cena inteira) ainda não existe aqui: `dlss=dlaa` deixa o DLSS desligado. Se o DLSS falhar já com o jogo rodando (uma placa sem DLSS, por exemplo), a cena continua menor e com FXAA, sem o DLSS.
- **Conferido (túnel com combate, Qualidade):** a validação do Vulkan sem nenhuma mensagem; a imagem certa (cena, personagem, carro, luzes, legenda). Custo na placa: 6,49 ms por quadro com o aumento do próprio jogo a 720 linhas, 7,98 ms com o DLSS (uns 1,5 ms do DLSS, modelo K, o transformer). O quadro inteiro ficou em 10,00 ms nos dois: desde a manhã de 21/11 o ritmo fica em 100 quadros por segundo no monitor 2 (a cidade a 720 linhas também dá 10,00 ms, contra 8,77 de manhã): o monitor 2 passou a estar ligado na placa integrada do processador (AMD, 100 Hz), e cada imagem é copiada da RTX para ela. Por ora só os tempos da placa e do trabalho do porte servem para comparar.
- **Jitter (21/11, feito):** com o DLSS ligado, o carregador troca uma instrução de `CameraJitter` (em + `0x472905`, `and al, dl` vira `xor al, al`): o byte do SMAA T2x fica sempre 0, a câmera do jogo não balança mais e o passo do anti-serrilhado roda o FXAA. O porte desloca o viewport dos desenhos da cena (Halton 2,3 menos meio, 18 posições em Qualidade) e passa o mesmo valor ao DLSS. Deslocados: os desenhos na profundidade da cena, com teste de profundidade, antes do passo dos vetores deste quadro, e com mais de 6 índices, ou indiretos, ou com mais de uma instância. Conferido no túnel: o passo dos vetores continua rodando sem o T2x; uns 4.170 desenhos deslocados por quadro; validação sem mensagens; foto certa; a placa igual (7,93 ms).
- **Viés das texturas (21/11, feito):** os desenhos deslocados leem as texturas log2(desenho/saída) − 1 níveis mais nítidas (o guia da NVIDIA; −1,58 em Qualidade), com samplers próprios (de 36 para 57 no túnel, o limite é 128). Validação sem mensagens.
- **Os modos (21/11, túnel com combate, tempo da placa por quadro):** Qualidade 7,93 ms, Equilíbrio 7,22 ms, Desempenho 6,97 ms (normal, a 1080 linhas: uns 10,2 ms). Com o DLSS a placa já fica abaixo do leitor dos comandos (uns 8,2 ms, número inflado pela trava de 100 quadros por segundo): daqui em diante o que segura o quadro é o porte, e o passo "o jogo e o porte ao mesmo tempo" volta a valer.
- **Histórico (21/11):** recomeça quando um quadro fica sem DLSS ou quando passa mais de um quarto de segundo sem ele (menu, carga).
- **Revisão na nuvem (21/11, US$ 2,51), corrigido:** o DLAA desligava o balanço do jogo sem rodar o DLSS; sem os arquivos do DLSS a cena ficava menor; faltava uma barreira para o caso de a cena ou os vetores terem sido escritos por computação; o DLSS podia rodar duas vezes no mesmo quadro; a troca de textura usava uma só visão da imagem. Ficou de pé, de propósito: o passo dos vetores testa a profundidade (controle `0x62`: teste ligado, função "maior ou igual") contra a profundidade deslocada, sem ser deslocado. Isso pode deixar falhas mínimas nos vetores em superfícies inclinadas, mas o porte de kam0n4ik deixa esse passo sem deslocamento de propósito (os vetores saem certos assim): é o primeiro suspeito se houver defeito em movimento. A ponte ainda não solta os recursos trocados (só no fim do programa).
- **Cutscenes (21/11):** nas desenhadas pelo jogo (save 17) o DLSS roda; nas de vídeo pré-gravado (save 04) não há passo de movimento e ele não roda, voltando sozinho depois. Com o DLSS o passo de movimento roda em todo quadro (`PatchMotionPass`, executável + `0x193d58`, `jne` vira `jmp`: sem o T2x o jogo só o rodava com desfoque de movimento). O DLSS não se desliga de vez numa falha (só depois de 30 seguidas).
- **Vídeos (21/11, corrigido no mesmo dia; antes):** o jogo desenha o vídeo pré-gravado (1920x1080) dentro da imagem da cena (15 desenhos, programa de pixel `0x10ecfc4700`, o mesmo do passo que desenha por cima da cena depois do anti-serrilhado) e o último passo o estica. Com a cena menor o vídeo passa por 1280x720: mais mole que no tamanho normal.
- **Desenhos por cima da cena em tamanho cheio (21/11):** com o DLSS, o que o jogo desenha na imagem da cena depois do anti-serrilhado vai direto para a imagem do DLSS, em 1920x1080 (viewport e recorte aumentados, uma profundidade própria apagada a cada quadro); o DLSS roda antes do primeiro desses desenhos. Num quadro sem cena 3D (sem passo de movimento nele nem no anterior, e sem profundidade gravada antes: um filme, um menu), todos os desenhos na imagem da cena vão para lá, e o filme e as legendas ficam em 1920x1080 como no jogo normal (conferido no recorte 1:1 da legenda, save 04). O último passo lê essa imagem. Se o passo de movimento aparecer no meio de um quadro tido como sem cena (o primeiro depois de um filme), a decisão é desfeita.
- **Falta:** o DLAA; a imagem final no tamanho da tela (os dois monitores do dono são 1920x1080).

## Fatos do porte de kam0n4ik (pesquisa na nuvem de 21/11, US$ 2,36)

Relatório completo em `C:\Claude folder\cloud-research\relatorios\2026-11-21_1209-dlss-kam0n4ik-second-son\relatorio.md` (o mesmo jogo, a mesma atualização 1.07).

- **O jitter do jogo:** a função `CameraJitter` (executável + `0x472810`) escolhe a cada quadro entre o SMAA T2x (um byte em + `0xda07f9`), enquanto a placa fica abaixo de um quadro de 30 por segundo, e o FXAA; com o T2x ela desloca a janela da câmera em ±0,5/largura e ∓0,5/altura (`SetFrustumWindow`, + `0x581a50`). Eles chamam a função original e depois zeram o byte e voltam a janela ao normal (`ResetFrustumWindow`, + `0x581a10`). Sem o byte, o passo do anti-serrilhado roda o FXAA (+ `0x1a71f0`) no lugar do resolve do T2x (+ `0x472010`). Com o T2x ligado junto com o jitter deles, o jitter efetivo caía para um quarto e a imagem borrava.
- **O jitter deles:** Halton(2,3) menos 0,5, `max(8, 8·(saída/desenho)²)` posições (18 em Qualidade), avança a cada troca de tela; um deslocamento do viewport em pixels do desenho; só nos desenhos com teste de profundidade na profundidade da cena, antes da cópia dos vetores, e com mais de 6 índices, ou indiretos, ou com mais de uma instância; o passo dos vetores fica sem. Ao DLSS vai o mesmo valor com sinal (+, +).
- **Viés das texturas:** log2(desenho/saída), sem o −1 do guia, só nos desenhos com jitter.
- **Histórico zerado:** no começo, quando o tamanho ou o modo mudam, quando passam mais de 250 ms sem DLSS (pausa, carga, menu) e num quadro sem o passo dos vetores.
- **Saída:** uma imagem própria (RGBA8, uso de armazenamento) que o último passo do jogo lê; o passo do jogo não é pulado.

## Fatos do guia da NVIDIA (pesquisa na nuvem de 21/11, US$ 3,72)

Relatório completo em `C:\Claude folder\cloud-research\relatorios\2026-11-21_1156-dlss-vulkan-fatos\relatorio.md` (guia `DLSS_Programming_Guide_Release.pdf` e cabeçalhos do kit 310.9.16).

- **Criar:** o tamanho de entrada tem que ser exatamente o que a consulta deu; a saída, pelo menos 64x32; trocar o tamanho de saída pede criar de novo. A criação grava num lote de comandos aberto (o Streamline cria e usa no mesmo quadro, sem esperar).
- **Modelos (presets):** K (transformer) é o padrão de DLAA, Qualidade e Equilíbrio; M o de Desempenho; L o de Ultra desempenho. Cada recurso guarda o seu modelo. A nitidez extra não existe mais.
- **Imagens:** as entradas com uso SAMPLED (o Streamline as deixa em `SHADER_READ_ONLY_OPTIMAL`); a saída com uso STORAGE, em `GENERAL`. Vetores RG16F ou RG32F; profundidade em qualquer formato de um canal.
- **Jitter:** em pixels do tamanho de desenho, entre −0,5 e 0,5, sequência de Halton; posições = 8·(saída/desenho)²: Qualidade 18, Equilíbrio 24, Desempenho 32, Ultra 72, DLAA 8 (o guia recomenda pelo menos 16). Somado à projeção de todos os desenhos que alimentam o DLSS e passado a ele em cada quadro. O sinal segue o dos vetores (sem fórmula explícita; a DLL de desenvolvimento troca o sinal com Ctrl+Alt+F9/F10, para testar).
- **Vetores:** em pixels do tamanho de desenho, do quadro atual para o anterior (uma escala própria é permitida). Marcar `MVLowRes`; `MVJittered` só se incluírem o jitter.
- **Profundidade:** a do hardware; invertida, marcar `DepthInverted` (a do jogo é D32F invertida, pelo outro porte de Second Son).
- **Cor:** o guia prefere antes do ajuste de tons (HDR, com exposição); depois do ajuste (RGBA8 entre 0 e 1, como o jogo entrega ao SMAA) também serve, com `IsHDR` desligado.
- **Reset:** no primeiro quadro depois de um corte de câmera.
- **Viés das texturas:** log2(desenho/saída) − 1: Qualidade −1,58, Equilíbrio −1,79, Desempenho −2, DLAA −1. Não em texturas de alta frequência (telas de LED).
- **Depois da chamada:** o porte tem que religar pipeline, conjuntos de descritores, constantes e estado dinâmico (o guia não lista o que a NGX muda).
- **Desligar:** esperar a placa, soltar o recurso, os parâmetros, e `Shutdown1` antes de destruir o dispositivo. A NGX não pode ser chamada de duas threads ao mesmo tempo.
- **Se o porte for distribuído:** as marcas da NVIDIA na abertura, no "sobre" e nos créditos; só para placas NVIDIA; mostrar só os modos disponíveis, com o DLAA como opção à parte.

## O fim do quadro, visto no porte (21/11, túnel com combate, `--render_scene_height=720`)

Rastreio de um quadro (`--gpu_trace`, `--gpu_trace_pass`). Endereços e números de etapa variam de cena para cena; os papéis não.

| Etapa | O que faz | Lê | Grava |
|---|---|---|---|
| 8 | os materiais (G-buffer) | | 5 imagens de cor + profundidade `106b200000` (1280x720) |
| 61 | os **vetores de movimento** | | `1101e90000`, RG16F, 1280x720 |
| 97 | o ajuste de tons | a cena com luz (`10fa9b0000`, RGBA16F) e o brilho (480x270) | `10f9330000`, RGBA8 |
| 99 | preparo do SMAA T2x | a cor, os vetores, `1102288000` | `10fb130000` (RGBA8) e `1103890000` (R16F) |
| 100 | o **resolve do SMAA T2x** (anti-serrilhado temporal) | os vetores, a cor, as duas imagens do quadro anterior | `106b6c8000`, RGBA8, 1280x720 |
| 101, 102 | guarda o histórico para o quadro seguinte | | `1102648000`, `1102a08000` |
| 107 | 25 desenhos por cima da cena, no tamanho de desenho | texturas pequenas | `106b6c8000` |
| 108 | o **último passo**: aumenta a cena para a imagem final | `106b6c8000` | `106c280000`, 1920x1080 |

Para o DLSS: a cor antes do anti-serrilhado (a saída do ajuste de tons, RGBA8, sem exposição), os vetores de movimento da etapa 61 e a profundidade do G-buffer. Ele toma o lugar das etapas 100 e 108 (o resolve e o aumento); os desenhos da etapa 107 precisam ir para a imagem final, no tamanho dela. Bate com o que o build antigo já sabia (o resolve do T2x lê exatamente o que o DLSS pede).

Desde 21/11 o porte reconhece o último passo sozinho (um triângulo numa imagem de 1920x1080 que lê uma só imagem menor, de proporção 16:9) e escreve no log uma vez: "the game's last pass (pixel program ...) scales the scene at ... up to the picture at ...: where DLSS goes". Achado igual na cidade, no telhado, no mercado e no túnel (programa `0x10ecfcc000`). É onde o DLSS vai entrar.

## Ordem dos passos

1. ~~**Ler, sem mudar nada:**~~ feito em 21/11: os oito valores do tamanho, o caminho de dois tamanhos e o fim do quadro (tabela acima). Falta conferir se a profundidade é invertida.
2. **Tamanho de desenho menor, sem DLSS:** trocar os valores na carga (por exemplo 1280x720) e deixar o desenho final do jogo escalar. Medir quanto a placa ganha: é o teto do que o DLSS pode dar. Conferir fotos (interface, partículas, chuva, reflexos).
   - **Medido em 21/11** com o teste `--render_height=720` (o jogo inteiro a 1280x720, interface incluída, do jeito do build antigo; os oito valores conferidos antes da troca). Mercado, duas vezes cada: a placa cai de 10,16 para 6,72 ms por quadro (34% a menos); o trabalho do jogo no caminho, de 3,13 para 2,79 ms (ele espera menos a computação na placa); o quadro, de 13,81 e 13,65 para 13,21 e 13,34 ms, porque o leitor (uns 10,5 ms) ainda segura o quadro. A foto do mercado sai certa, só menor.
   - **No túnel com combate (21/11)** a conta é outra: a 720p o quadro cai de 11,62 para 8,22 ms (de 86 para 122 quadros por segundo); a placa de 10,15 para 6,73 ms e o trabalho do jogo de 4,74 para 2,51 ms (ele esperava a placa). Nos lugares mais leves que o mercado, a placa já segura o quadro: o DLSS dá quadros a mais já agora.
   - **Feito em 21/11: só a cena menor** (`--render_scene_height=N`, desligada por padrão). A imagem final e a interface ficam em 1920x1080 e o último passo do jogo aumenta a cena. No modo do PS4 comum, a função de troca de modo copia o mesmo par 1920/1080 para os dois tamanhos com duas instruções `cmove`; elas viram instruções vazias, e o tamanho de desenho do modo Pro (3200x1800) passa a ser o da cena. Túnel com combate a 720p: 8,23 ms (uns 122 quadros por segundo), com a interface nítida; mercado de 13,35 para 12,42 ms. Validação sem mensagens.
   - Outros tamanhos (21/11, quadros por segundo; túnel com combate / mercado): 1080 (normal) 86 / 77; 960 linhas 97 / 82; 864 linhas 107 / 82; 720 linhas 122 / 81. No mercado, abaixo de 960 não ganha mais (o leitor segura o quadro ali).
   - Era a pendência: o tamanho de desenho menor só para a cena, com a interface e a imagem final em 1080p (o caminho do outro porte de Second Son). No modo do PS4 comum o mesmo par de valores serve aos dois tamanhos na função de troca de modo, então ali é preciso trocar duas instruções, não só valores.
3. **DLSS** no desenho que escala a cena (ou no resolve do T2x), com a profundidade e os vetores copiados antes da interface; a interface em 1080p por cima.
   - Feito em 21/11: a ponte, o teste da memória e os tamanhos (seção "A ponte").
   - Feito em 21/11: o DLSS no lugar do aumento do último passo (seção "O DLSS no jogo").
4. **Jitter próprio** só nos desenhos da cena, jitter do T2x desligado, viés de nível de detalhe das texturas; histórico zerado em menus, cargas e cortes de câmera; cenas de vídeo do motor.
5. Medir o custo do DLSS na RTX 4060 e o quadro inteiro; fotos lado a lado com o build antigo e com a foto do PS5 do dono.
