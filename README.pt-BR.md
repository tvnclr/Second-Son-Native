<h1 align="center">Second Son Native</h1>

<p align="center">
  <a href="README.md">English</a> · <strong>Português</strong>
</p>

<p align="center">
  <strong>inFAMOUS Second Son no PC, como um port nativo escrito do zero.</strong><br/>
  A sua cópia do jogo de PS4, um launcher, e Jogar.
</p>

<p align="center">
  <img alt="Plataforma: Windows 10 e 11" src="https://img.shields.io/badge/plataforma-Windows%2010%20%7C%2011-0078D4"/>
  <img alt="Gráficos: Vulkan 1.3" src="https://img.shields.io/badge/gr%C3%A1ficos-Vulkan%201.3-AC162C"/>
  <img alt="Estado: 100% completo" src="https://img.shields.io/badge/estado-100%25%20completo-2E8B57"/>
  <img alt="Idiomas: English e Português" src="https://img.shields.io/badge/idiomas-English%20%7C%20Portugu%C3%AAs-4C9A2A"/>
  <a href="LICENSE"><img alt="Licença: GPL 3.0" src="https://img.shields.io/badge/licen%C3%A7a-GPL--3.0-blue"/></a>
</p>

<h3 align="center"><a href="https://github.com/tvnclr/Second-Son-Native/releases/latest">Baixar a versão mais nova</a></h3>

<p align="center">
  Uns 110 MB · nada para instalar · <strong>o jogo não vem junto: você precisa da sua própria cópia</strong>
</p>

<p align="center">
  <a href="#o-que-ele-tem">O que ele tem</a> ·
  <a href="#o-que-você-precisa">O que você precisa</a> ·
  <a href="#como-instalar">Como instalar</a> ·
  <a href="#controles">Controles</a> ·
  <a href="#problemas-conhecidos">Problemas conhecidos</a> ·
  <a href="#achou-um-problema">Achou um problema?</a>
</p>

<p align="center">
  <img src="docs/images/game-market.jpg" width="100%" alt="O mercado noturno de Seattle, rodando no port"/>
  <sub>O port rodando em 1080p com DLSS Qualidade numa RTX 4060 com um Ryzen 7 9800X3D.</sub>
</p>

---

O Second Son Native roda o código original do **inFAMOUS Second Son** (PS4, atualização 1.07) direto num PC com Windows. Não é um emulador que você precisa configurar: é um programa feito só para este jogo. Ele entrega ao jogo o que o console entregava (sistema, gráficos pelo Vulkan, som, controles, saves) e acrescenta o que um jogador de PC espera.

> [!IMPORTANT]
> O jogo não vem junto e nunca é baixado. Você precisa da sua própria cópia do inFAMOUS Second Son, extraída do seu próprio PS4. Este é um projeto não oficial, sem ligação com a Sony Interactive Entertainment nem com a Sucker Punch Productions.

| | |
|---|---|
| ![Delsin numa cena](docs/images/game-delsin.jpg) | ![Um telhado ao pôr do sol](docs/images/game-rooftop.jpg) |
| *As cenas passam como no PS4* | *Seattle ao pôr do sol* |
| ![A cidade na chuva](docs/images/game-city.jpg) | ![O túnel do começo do jogo](docs/images/game-tunnel.jpg) |
| *A cidade, com o HUD do próprio jogo* | *Teclado e mouse, ou um controle* |

## O que ele tem

- **Um launcher que deixa tudo pronto.** Na primeira vez ele pergunta, um passo por vez, onde está o jogo, onde guardar os seus saves, o idioma, a placa de vídeo e o básico da imagem. Ele confere a sua cópia e diz em palavras simples o que está faltando.
- **Acima de 60 quadros por segundo.** No PS4 o jogo é limitado a 30 ou 60. Aqui ele roda sem limite, ou com o limite que você escolher. No PC testado (abaixo): uns 109 na cidade e 99 no mercado noturno, em 1080p com DLSS Equilibrado e sem geração de quadros.
- **DLSS e FSR.** NVIDIA DLSS (o kit atual, 310.9) nas placas RTX (o launcher baixa os arquivos da NVIDIA direto da NVIDIA com um clique), AMD FSR em todas as outras (FSR 4 nas Radeon que rodam ele, FSR 3.1 em todo o resto, ou o que você escolher), e geração de quadros dos dois.
- **Teclado e mouse feitos para o jogo.** Câmera de mouse de verdade, os avisos de botão repintados no estilo de pichação do próprio jogo, e todas as teclas podem ser trocadas dentro do jogo com F1.
- **Controles.** Os de estilo Xbox, o DualSense e o DualShock 4 (com touchpad, sensor de movimento, luz e vibração).
- **As duas cópias do jogo.** A europeia (CUSA00004) e a americana (CUSA00223, com dublagem e texto em português do Brasil), cada uma com os seus idiomas, vozes, extras e saves.
- **Saves sob o seu controle.** Uma cópia de segurança antes de cada partida, várias jogatinas guardadas lado a lado, e a pasta que você escolher.
- **Português do Brasil e inglês** no launcher.

<p align="center">
  <img src="docs/images/setup-pt.png" width="49%" alt="Primeira vez: o launcher pergunta a pasta dos saves e o idioma"/>
  <img src="docs/images/settings-pt.png" width="49%" alt="Os ajustes de tela e imagem do launcher"/>
</p>

## O que você precisa

| | |
|---|---|
| **Jogo** | A sua própria cópia do inFAMOUS Second Son com a atualização 1.07 (veja abaixo) |
| **Sistema** | Windows 10 ou 11, 64 bits |
| **Processador** | 64 bits com AVX (qualquer processador para jogos dos últimos dez anos) |
| **Placa de vídeo** | Vulkan 1.3 com drivers atualizados; testado com 8 GB de memória de vídeo (o jogo usa uns 6,5 GB em 1080p) |
| **Memória** | 16 GB |

**O único PC em que foi testado:** NVIDIA RTX 4060 (8 GB), Ryzen 7 9800X3D, 32 GB, Windows 11. Máquinas mais fracas ainda não foram medidas. **Placas AMD e Intel não foram testadas:** devem funcionar com o FSR, e relatos são bem-vindos.

### Os arquivos do seu jogo

O launcher pede duas pastas e confere as duas para você:

- **A pasta do jogo**: a que tem o `eboot.bin` e a `sce_sys`. Pode ser a cópia europeia (CUSA00004) ou a americana (CUSA00223).
- **A pasta da atualização 1.07**: ele acha sozinho quando ela está ao lado da pasta do jogo.
- Os extras são opcionais: uma pasta com os arquivos `.pkg` da sua cópia.

## Como instalar

1. Baixe o zip mais novo em [Releases](https://github.com/tvnclr/Second-Son-Native/releases/latest).
2. Descompacte em qualquer lugar, por exemplo `C:\Jogos\Second Son`. Não abra direto de dentro do zip.
3. Abra o `SecondSon.exe` e siga os primeiros passos. O Windows pode mostrar "O Windows protegeu o computador", porque o programa não é assinado: clique em **Mais informações** e depois em **Executar assim mesmo**.
4. Aperte **Jogar**. A primeira vez prepara o jogo para a sua placa de vídeo (menos de um minuto no PC testado); as próximas são rápidas.

Com placa NVIDIA, o launcher oferece baixar os arquivos do DLSS direto do GitHub oficial da NVIDIA (63 MB; eles não vêm no zip por causa da licença da NVIDIA). Sem eles o jogo usa o FSR.

Nada é instalado no Windows. Tudo que o port grava fica na pasta `local` ao lado do `SecondSon.exe`; a sua cópia do jogo nunca é alterada.

**Para atualizar:** a partir da versão 0.2.0, o launcher oferece cada versão nova sozinho (a partir da 0.5.0, Configurações > Launcher > **Verificar atualizações** também procura na hora). As versões 0.1.1 e 0.1.2 não procuram atualização: baixe o zip mais novo à mão e descompacte por cima da pasta antiga. Os seus saves e ajustes (a pasta `local`) ficam.

### Qual arquivo baixar?

| Arquivo | Para quem |
|---|---|
| `SecondSon-<versão>-win64.zip` | Jogadores. Só joga. |
| `SecondSon-<versão>-win64-testers.zip` | Testadores. O mesmo jogo, mais as ferramentas para relatar um problema (abaixo). |

## Controles

Os controles funcionam direto. No teclado e mouse, os avisos na tela mostram as suas teclas, e o **F1** dentro do jogo troca qualquer uma delas e as velocidades do mouse.

| Controle do PS4 | Teclado e mouse |
|---|---|
| Analógico esquerdo (andar) | W A S D |
| Analógico direito (câmera) | Mouse |
| X / Círculo / Quadrado / Triângulo | Espaço / Shift esquerdo / C / F |
| L1 / R1 | Q / E |
| L2 (mirar) / R2 (atirar) | Botão direito do mouse / Botão esquerdo do mouse |
| L3 / R3 | U / O |
| Direcional | Setas |
| Options | Enter ou Esc |
| Touchpad: apertar / esquerda / direita | Tab / R / G |
| Touchpad: um dedo deslizando | Segure T e mova o mouse |
| Lata de spray: virar de lado / sacudir | Segure Z / segure X, o mouse mira |

Num controle de estilo Xbox o touchpad é o botão View (segure e mova o analógico direito para deslizar um dedo; um toque rápido aperta), e apertar os dois analógicos juntos liga o sensor de movimento para a lata de spray.

| Tecla | O que faz |
|---|---|
| **F1** | Controles e velocidades do mouse |
| **Alt+F4** | Fecha o jogo |
| **F8** | Edição de testadores: marca o momento para um relato |

## Problemas conhecidos

- De noite, as luzes (letreiros de neon, postes, os poderes de neon, cápsulas de bala) podem deixar um rastro de brilho ou cópias paradas sobre o cenário escuro, principalmente num morro ao fundo, por cerca de um quinto de segundo. Menor desde a 0.2.1; os rastros vermelhos atrás das brasas do incêndio sumiram desde a 0.5.2; desde a 0.5.3 (com DLSS ou FSR em Qualidade ou Equilibrado) as explosões e os redemoinhos dos tiros de neon deixam bem menos cópias no cenário ao fundo, mas cópias deixadas num morro ao fundo por coisas rápidas passando (as fitas da corrida de neon) ainda podem aparecer. Desde a 0.5.3 uma luz distante que acende pode piscar uma vez antes de firmar. Se você vir um rastro, aperte F8 nesse momento.
- Ainda não há troféus. O jogo pede e o port só responde que sim: nada aparece quando você ganha um, e nada fica guardado. Eles estão nos planos, mas no fim da lista: nenhuma outra parte do port depende deles.
- O FSR 4 já entrou, mas não pôde ser testado: não há placa AMD no PC de desenvolvimento. Se ele der problema na sua, escolha FSR 3.1 no launcher (Ajustes → Tela e imagem → Versão do FSR) e nos avise.
- A geração de quadros da NVIDIA só gera enquanto a janela do jogo está com o foco do teclado.
- Acima de 60 quadros por segundo, os tecidos (jaquetas, bandeiras) podem se mexer um pouco diferente do PS4.

## Achou um problema?

Conte em [Issues](https://github.com/tvnclr/Second-Son-Native/issues): o que você estava fazendo, a sua placa de vídeo, e o registro da sessão (no launcher: **Ajustes → Sessões e relatos → Abrir última sessão**).

<details>
<summary><b>Edição de testadores: um arquivo com tudo</b></summary>

1. Viu algo errado? Aperte **F8** na hora. O port guarda aquele momento: imagens do jogo, os dois segundos anteriores, o save e os botões que você apertou.
2. Feche o jogo. O launcher pergunta o que você viu: escreva com as suas palavras.
3. No launcher: **Ajustes → Sessões e relatos → Enviar relatório**. Ele cria um único arquivo zip e manda para o desenvolvedor do port, e para mais ninguém.
4. Sem internet, ou não deu para enviar? O launcher guarda o arquivo e diz onde: mande para quem te passou a edição de testadores. **Criar relatório** só cria o arquivo.

O arquivo leva o registro do port daquela sessão, as suas marcas com F8, o que você escreveu, e a versão do Windows e a placa de vídeo. Nada do jogo em si e nenhum outro arquivo do seu computador.

</details>

## Estado

- [x] O jogo inteiro em 100%: todas as missões principais e secundárias e tudo o mais do jogo, os extras (DLC) incluídos, até os créditos finais
- [x] Novo jogo, saves, som, filmes
- [x] Launcher com primeiros passos, as duas cópias do jogo, idiomas e extras
- [x] Teclado e mouse, controles de estilo Xbox e de PlayStation
- [x] DLSS, FSR 4 e 3.1, geração de quadros, sem limite de quadros
- [x] Pacotes de download que rodam de qualquer pasta
- [ ] 144 quadros por segundo sem geração de quadros
- [ ] FSR 4 confirmado numa placa AMD de verdade
- [ ] Troféus (nos planos, no fim da lista): aviso ao ganhar, a lista, e guardados entre as sessões

<details>
<summary><b>Compilar</b></summary>

Você precisa de: Visual Studio 2022 (C++), LLVM (clang-cl), CMake, Ninja e o SDK do .NET 8.

```powershell
.\tools\fetch-deps.ps1               # uma vez: os cabeçalhos do Vulkan e do SPIR-V
.\build.ps1                          # o port: build\RelWithDebInfo\ssn.exe
.\tools\package.ps1 -Version 0.1.0   # os dois pacotes de download em out\release
```

Como o port funciona, o estado atual e os próximos passos estão em [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) (em inglês); o histórico de cada mudança está no [CHANGELOG.md](CHANGELOG.md).

</details>

## Como foi feito

Todo o código daqui foi escrito para este projeto. Outros projetos foram lidos só para aprender fatos sobre o PS4 (formatos de arquivo, o que uma função do sistema faz); eles estão listados em [docs/PROJECT.md](docs/PROJECT.md). Nenhum arquivo do jogo está neste repositório; as imagens desta página são capturas do port rodando.

## Licença

[GPL-3.0](LICENSE). Copyright (C) 2026 tvnclr.

inFAMOUS Second Son é marca da Sony Interactive Entertainment, desenvolvido pela Sucker Punch Productions. Este projeto não tem ligação com elas nem o aval delas. DLSS é marca da NVIDIA; FSR é marca da AMD.
