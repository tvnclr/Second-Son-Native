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
  <img alt="Estado: jogável, em desenvolvimento" src="https://img.shields.io/badge/estado-jog%C3%A1vel%2C%20em%20desenvolvimento-E0452B"/>
  <img alt="Idiomas: English e Português" src="https://img.shields.io/badge/idiomas-English%20%7C%20Portugu%C3%AAs-4C9A2A"/>
  <a href="LICENSE"><img alt="Licença: GPL 3.0" src="https://img.shields.io/badge/licen%C3%A7a-GPL--3.0-blue"/></a>
</p>

---

O Second Son Native roda o código original do **inFAMOUS Second Son** (PS4, atualização 1.07) direto num PC com Windows. Não é um emulador que você precisa configurar: é um programa feito só para este jogo. Ele entrega ao jogo o que o console entregava (sistema, gráficos pelo Vulkan, som, controles, saves) e acrescenta o que um jogador de PC espera.

**O jogo não vem junto.** Você precisa da sua própria cópia, extraída do seu próprio PS4.

<p align="center">
  <img src="docs/images/setup-pt.png" width="49%" alt="Primeira vez: o launcher pergunta a pasta dos saves e o idioma"/>
  <img src="docs/images/settings-pt.png" width="49%" alt="Os ajustes de tela e imagem do launcher"/>
</p>

## O que ele tem

- **Um launcher que deixa tudo pronto.** Na primeira vez ele pergunta, um passo por vez, onde está o jogo, onde guardar os seus saves, o idioma, a placa de vídeo e o básico da imagem. Ele confere a sua cópia e diz em palavras simples o que está faltando.
- **Acima de 60 quadros por segundo.** No PS4 o jogo é limitado a 30 ou 60. Aqui ele roda sem limite, ou com o limite que você escolher.
- **DLSS e FSR.** NVIDIA DLSS nas placas RTX, AMD FSR 3.1 nas outras, e geração de quadros dos dois.
- **Teclado e mouse feitos para o jogo.** Câmera de mouse de verdade, os avisos de botão repintados no estilo de pichação do próprio jogo, e todas as teclas podem ser trocadas dentro do jogo com F1.
- **Controles.** Os de estilo Xbox, o DualSense e o DualShock 4 (com touchpad, sensor de movimento, luz e vibração).
- **As duas cópias do jogo.** A europeia (CUSA00004) e a americana (CUSA00223, com dublagem e texto em português do Brasil), cada uma com os seus idiomas, vozes, extras e saves.
- **Saves sob o seu controle.** Uma cópia de segurança antes de cada partida, várias jogatinas guardadas lado a lado, e a pasta que você escolher.
- **Português do Brasil e inglês** no launcher.

## O que você precisa

| | |
|---|---|
| **Jogo** | A sua própria cópia do inFAMOUS Second Son, extraída do seu PS4 para uma pasta, com a atualização 1.07 |
| **Sistema** | Windows 10 ou 11, 64 bits |
| **Placa de vídeo** | Vulkan 1.3 com drivers atualizados. Desenvolvido e testado numa NVIDIA RTX 4060 (8 GB) |
| **Memória** | 16 GB |

Placas AMD e Intel devem funcionar, mas ainda não foram testadas: relatos são bem-vindos.

## Como instalar

1. Baixe o zip mais novo em [Releases](https://github.com/tvnclr/Second-Son-Native/releases).
2. Descompacte em qualquer lugar, por exemplo `C:\Jogos\Second Son`.
3. Abra o `SecondSon.exe` e siga os primeiros passos.
4. Aperte **Jogar**. A primeira vez prepara o jogo para a sua placa de vídeo e demora um pouco mais.

Nada é instalado no Windows. Tudo que o port grava fica na pasta `local` ao lado do `SecondSon.exe`; a sua cópia do jogo nunca é alterada.

### Qual arquivo baixar?

| Arquivo | Para quem |
|---|---|
| `SecondSon-<versão>-win64.zip` | Jogadores. Só joga. |
| `SecondSon-<versão>-win64-testers.zip` | Testadores. O mesmo jogo, mais as ferramentas para relatar um problema (abaixo). |

## No jogo

| Tecla | O que faz |
|---|---|
| **F1** | Controles do teclado e mouse, e as velocidades do mouse |
| **Alt+F4** | Fecha o jogo |
| **F8** | Edição de testadores: marca o momento para um relato |

## Como relatar um problema (edição de testadores)

1. Viu algo errado? Aperte **F8** na hora. O port guarda aquele momento: imagens do jogo, os dois segundos anteriores, o save e os botões que você apertou.
2. Feche o jogo. O launcher pergunta o que você viu: escreva com as suas palavras.
3. No launcher: **Ajustes → Sessões e relatos → Criar relatório**. Ele cria um único arquivo zip.
4. Envie esse arquivo para quem te passou a edição de testadores.

O arquivo leva o registro do port daquela sessão, as suas marcas com F8, o que você escreveu, e a versão do Windows e a placa de vídeo. Nada do jogo em si e nenhum outro arquivo do seu computador.

## Estado

O jogo é jogável desde o começo; a história já foi jogada no port até uns 60% e o resto está sendo conferido. Espere bugs: é para isso que existe a edição de testadores.

- [x] Toda a abertura, novo jogo, saves, som, filmes
- [x] Launcher com primeiros passos, as duas cópias do jogo, idiomas e extras
- [x] Teclado e mouse, controles de estilo Xbox e de PlayStation
- [x] DLSS, FSR, geração de quadros, sem limite de quadros
- [x] Pacotes de download que rodam de qualquer pasta
- [ ] A segunda metade da história conferida do começo ao fim
- [ ] 144 quadros por segundo sem geração de quadros
- [ ] Troféus guardados entre as sessões

## Compilar

Você precisa de: Visual Studio 2022 (C++), LLVM (clang-cl), CMake, Ninja e o SDK do .NET 8.

```powershell
.\tools\fetch-deps.ps1           # uma vez: os cabeçalhos do Vulkan e do SPIR-V
.\build.ps1                      # o port: build\RelWithDebInfo\ssn.exe
.\tools\package.ps1 -Version 0.1.0   # os dois pacotes de download em out\release
```

Como o port funciona, o estado atual e os próximos passos estão em [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) (em inglês); o histórico de cada mudança está no [CHANGELOG.md](CHANGELOG.md).

## Como foi feito

Todo o código daqui foi escrito para este projeto. Outros projetos foram lidos só para aprender fatos sobre o PS4 (formatos de arquivo, o que uma função do sistema faz); eles estão listados em [docs/PROJECT.md](docs/PROJECT.md). Nada do jogo está neste repositório.

## Licença

[GPL-3.0](LICENSE). Copyright (C) 2026 tvnclr.

inFAMOUS Second Son é marca da Sony Interactive Entertainment, desenvolvido pela Sucker Punch Productions. Este projeto não tem ligação com elas nem o aval delas. DLSS é marca da NVIDIA; FSR é marca da AMD.
