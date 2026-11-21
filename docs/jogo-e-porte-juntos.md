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

## Ordem de trabalho

1. **Medir o que só a olhada inteira acha.** Com uma auditoria, contar a cada lote as páginas escritas que a olhada inteira acha e que os pedidos do lote não achariam, e de que tipo são: textura, buffer ou nada lido. Se for quase só textura, a ideia A resolve.
2. **Ideia A, atrás de uma chave:** as texturas pedem as suas partes; a olhada inteira sai do caminho. Conferir com a validação, fotos, o túnel com combate e `--gpu_sync_gap=2`, e a auditoria de páginas perdidas (`--gpu_sync_whole_always=1`).
3. **O leitor numa thread própria, atrás de uma chave.** Medir desligado e ligado no mercado, na mesma sessão.
4. Se a ideia A não bastar, voltar à ideia B.
