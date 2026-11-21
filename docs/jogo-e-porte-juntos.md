# O jogo e o porte trabalhando ao mesmo tempo

Plano do passo 1 da meta de 144 quadros por segundo (README, "Próximo passo"). Escrito em 21/11/2026.

## Onde o tempo está (mercado à noite, save 34, 21/11)

- Um quadro: 15,4 ms.
- A thread que lê os comandos do jogo (o "leitor"): 12,2 ms dentro das chamadas do jogo.
- O trabalho próprio do jogo: 3,2 ms. Hoje ele roda **depois** do leitor, na mesma thread: o jogo chama o envio, o leitor processa tudo, e só então a chamada volta.
- A placa: 10,4 ms, ao mesmo tempo que os dois (não espera ninguém).
- A olhada na memória inteira (uma vez por quadro, para achar as páginas que o jogo escreveu): **2,15 ms**, num ajudante, enquanto o jogo faz o trabalho dele. Hoje ela fica escondida atrás desses 3,2 ms.

## O que o jogo faz a cada quadro (lido em 19/11)

1. Manda o trabalho de computação.
2. Espera a placa terminar tudo.
3. Manda o quadro de desenho e a troca de tela.
4. Prepara o próximo quadro (o trabalho próprio dele).

Com o leitor numa thread própria, a chamada do passo 3 voltaria na hora, e o passo 4 correria ao mesmo tempo que o leitor processa os desenhos. O passo 2 continua esperando o leitor e a placa. O que dá para sobrepor é só o passo 4: uns 3,2 ms no mercado.

## O que segura

A olhada na memória inteira tem que acontecer **depois** de o jogo escrever o próximo quadro (passo 4) e **antes** do primeiro lote desse quadro. Com o leitor numa thread própria, o próximo envio já está na fila quando o leitor termina os desenhos: ele passa a esperar a olhada (2,15 ms). Foi isso que fez a tentativa de 19/11 não ganhar nada (na época, o trabalho do jogo era de 1,5 ms e a olhada de 2,1 a 2,8 ms).

- Só o leitor numa thread própria: ganho esperado de uns 3,2 − 2,15 ≈ **1 ms** por quadro.
- Com a olhada fora do caminho: até uns **3 ms** (de 15,4 para uns 12,4 ms no mercado).

## Para tirar a olhada do caminho

Para que serve a olhada inteira hoje:

1. Achar escritas em partes da memória que nenhum lote pediu. Desde 21/11, cada programa pede exatamente o que lê (tabelas, buffers, índices: `gpu_touch_analysed`). O que sobra fora disso são **as texturas**: o cache de texturas decide se uma textura mudou pela marca "nada escreveu aqui desde o quadro N" (`chunk_written`), que vem das olhadas.
2. Manter as marcas de "quente" e "quieta" de cada parte (`chunk_heat`, `chunk_written`).

Ideia A (nova, mais barata): **as texturas também pedem as suas partes a cada lote**, como os buffers. Aí a olhada inteira deixa de ser obrigatória antes do primeiro lote. Ela vira uma varredura de segurança, num ajudante e fora do caminho, que pode até ser dividida (um pedaço da memória por quadro) e só serve para escritas em partes que nenhum programa nem textura lê.

Ideia B: o "alarme nas gavetas" (proteger as páginas contra escrita; `docs/rastreio-por-protecao.md`). Acaba com a olhada inteira, mas exige mudar uma regra do AGENTS.md (exceções de hardware em threads do jogo) e reescrever instruções do jogo ao carregar. Engavetada em 20/11 porque sozinha valia uns 0,3 a 0,45 ms. Junto com o leitor numa thread própria, ela valeria os 2,15 ms da olhada.

## Resultado da auditoria (21/11, `--gpu_look_audit=1`)

As páginas que a olhada inteira acha em cada quadro, separadas pelo que leu as suas partes no quadro seguinte:

| Lugar | Páginas por quadro | Em partes que os programas pediram (o lote acha sozinho) | Só em texturas | Nada leu |
|---|---|---|---|---|
| Mercado à noite | 9 a 14 | todas | 0 | 0 |
| Túnel com combate | 19 a 24 | todas menos 0 a 1 | 0 | 0 a 1 |
| Cidade parada | 13 a 16 | todas | 0 | 0 |
| Cidade virando a câmera | 15 a 17 | todas | 0 | 0 |

A olhada inteira custa 2,15 ms por quadro para achar umas 15 páginas que os pedidos de cada lote já achariam. Nestes lugares nenhuma textura foi reescrita pelo jogo no mesmo lugar. Texturas novas já pedem a sua memória antes de ir para a placa (`AskRange` na cópia). Uma textura reescrita no lugar, como um vídeo numa TV, só é achada hoje pela olhada inteira (a marca de "quieta" do cache de texturas vem das olhadas). Por isso, na ideia A, cada textura usada pede as suas partes uma vez por quadro.

## Ordem de trabalho

1. ~~**Medir o que só a olhada inteira acha.**~~ Feito (acima): nada que os pedidos de cada lote não achem. Com uma auditoria, contar a cada lote as páginas escritas que a olhada inteira acha e que os pedidos do lote não achariam, e de que tipo são: textura, buffer ou nada lido. Se for quase só textura, a ideia A resolve.
2. **Ideia A, atrás de uma chave.** Cuidado: perguntar ao Windows quais páginas foram escritas também **apaga** a marca de escrita delas. Uma olhada inteira rodando ao mesmo tempo que os pedidos de um lote poderia apagar a marca de uma página que o lote precisa antes de ela ir para a placa (é por isso que hoje o primeiro lote espera a olhada). Então a olhada inteira passa a **só ler** as marcas, sem apagar, e serve só para as anotações de "quente" e "quieta" (`chunk_heat`, `chunk_written`) e para as texturas reescritas no lugar. Quem leva as páginas para a placa passa a ser só os pedidos de cada lote: dos programas, das cópias de textura e das partes quentes. Com isso o primeiro lote não espera mais a olhada, e o resultado dela é usado quando chegar. Conferir com a validação, fotos, o túnel com combate e `--gpu_sync_gap=2`, e a auditoria de páginas perdidas (`--gpu_sync_whole_always=1`).
   Feito em 21/11 (`gpu_look_read_only`, desligada): com uma thread só ela custa 0,3 a 0,6 ms no mercado (as partes quentes pegam o que a olhada inteira pegava); só ligar junto com o passo 3.
3. **O leitor numa thread própria, atrás de uma chave.** Com `gpu_look_read_only` ligada junto. O código da tentativa de 19/11 não foi guardado no repositório: escrever de novo. Medir desligado e ligado no mercado, na mesma sessão.
4. Se a ideia A não bastar, voltar à ideia B.

## Desenho do leitor numa thread própria (anotações de 21/11)

- **As entradas do jogo** (`src/libs/gnm_gpu.cpp`): `CallStarts(compute)`, `SubmitGraphics(draw, constants)`, `SubmitCompute(pipe, trecho do anel)` e `SubmitsDone()`. Hoje todas rodam na thread do jogo, sob a trava do estado do `gnm_gpu`. O fim da chamada já não espera a placa (`gpu_deliver_late`: um ajudante, o "gpu deliverer", faz as escritas que esperam a placa).
- **Com a thread própria** (chave `gpu_reader_thread`, a criar): cada entrada vira um bilhete numa fila em ordem (tipo, ponteiros, tamanhos), e uma thread "command reader" roda as mesmas funções, na mesma ordem. A chamada do jogo volta logo depois de deixar os bilhetes.
- **O que o jogo observa** (escritas de marca, interrupções, a troca de tela por `VideoOut::FlipReady`) acontece quando o leitor chega lá, como numa placa de verdade. O jogo já espera por essas marcas. `IsWaitedWord` só serve para o log.
- **As listas de comandos de desenho** ficam na memória do jogo até as marcas dizerem que a placa terminou (o jogo do PS4 não as reaproveita antes). Por isso não precisam ser copiadas.
- **O anel de computação** (`sceGnmDingDong`, `src/libs/gnm.cpp`): logo depois do envio, o porte escreve no ponteiro de leitura do anel (`*queue.read_pointer = next_offset`) que tudo até ali já rodou, e o jogo pode reaproveitar esse espaço. Com o leitor numa thread própria, essa escrita vira mais um bilhete da fila, feito pelo leitor depois do trecho (como numa placa de verdade). Assim não é preciso copiar as palavras do anel.
- **A medida do tempo** (`OnSubmitTime`, "o trabalho próprio do jogo") muda de sentido: o tempo dentro da chamada vira só o de deixar bilhetes.
- **Ligar junto `gpu_look_read_only`**, para o leitor não esperar a olhada na memória inteira.
- **Riscos:** trava se o leitor esperar algo que só a thread do jogo faz enquanto o jogo espera uma marca de um bilhete ainda na fila; leitura de dados que o jogo já reescreveu. Conferir com a validação, fotos, o túnel com combate e `--gpu_sync_gap=2`, e rodadas longas na cidade.

## Primeira medida (21/11, `gpu_reader_thread`)

Mercado, ligada junto com `gpu_look_read_only`, contra o padrão: 15,2 e 14,8 ms contra 16,1 e 15,4 ms. O jogo passa a correr junto (o trabalho dele no caminho cai de 3,0 para 1,8 ms), mas o leitor fica uns 2 ms mais lento. As partes quentes vão de 0,4 para 2,0 ms, porque a olhada só de leitura deixa mais partes quentes. Os desenhos vão de 6,3 para 7,7 ms, porque o jogo e o leitor disputam o processador. Próximos: medir sem `gpu_look_read_only`; deixar as partes quentes mais baratas (olhar só as que os lotes não pedem); pôr o leitor e a thread do jogo em núcleos físicos diferentes.

## Conclusão (21/11)

Sozinha, a thread própria também perde: 14,7 e 14,8 ms contra 15,5 e 15,5 ms no mercado, com a espera pela olhada inteira subindo para 1,6 ms. Mais importante: o trabalho do jogo no caminho só cai de 3,0 para 1,8 ms. Depois de esperar a placa terminar a computação, o jogo faz mais um trecho que depende desse resultado e não pode correr junto. O teto deste passo é de uns 1,2 ms, não 3 ms. Ele sai da frente do plano: as opções `gpu_reader_thread` e `gpu_look_read_only` ficam prontas e desligadas, para quando o resto ficar barato o bastante para esse 1 ms fazer diferença.

## O jogo esperando a placa (21/11, fim da noite)

- Um perfil do processador no mercado (`--cpu_samples`) mostrou que, dos uns 2 ms do jogo na thread que também lê os comandos, **0,86 ms por quadro** ficam numa só instrução do jogo: um laço que lê o relógio do processador até passar um tempo (50 microssegundos por volta). Quem chama é uma função do jogo que espera um contador na memória chegar a um valor, e repete o laço enquanto não chega. Ela fica no mesmo trecho do quadro em que o jogo manda a computação (`sceGnmDingDong`) e depois espera o resultado, antes de mandar os desenhos e trocar a tela.
- Esse contador é uma das escritas que o porte segura até a placa terminar (ela escreve memória que o jogo lê). Quem a faz é o ajudante "gpu deliverer", depois que a placa roda o lote.
- Medido (nova linha de ritmo "the gpu deliverer's waits"): o ajudante espera a placa uns **4,4 ms por quadro**, em 2 a 3 esperas, e a placa ainda tinha uns **7 lotes** para rodar quando cada espera começava. Ou seja: no começo de cada quadro a placa ainda está terminando os últimos lotes do quadro anterior (luz, pós-processamento), e a computação do jogo fica na fila atrás deles. O jogo só sente parte disso (os 0,86 ms), porque o resto acontece enquanto o porte lê os comandos.
- No PS4 essa computação corre numa fila própria, ao mesmo tempo que os desenhos. Aqui tudo vai numa fila só da placa. Uma segunda fila não é simples: as cópias da memória do jogo para a placa contam com a ordem de uma fila só (`SyncMemory`: o que o jogo escreve depois de um lote chega à cópia da placa só depois desse lote).
- O que diminui essa espera: deixar a placa mais rápida, sobretudo nas etapas do fim do quadro, que dependem do tamanho da imagem (o DLSS, ou desenhar com menos pixels; `docs/dlss.md`). Então a placa já pesa um pouco no quadro hoje, por esse caminho, mesmo com o leitor ainda mais lento que ela.