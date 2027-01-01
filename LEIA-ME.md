<div align="center">

![Infam2-Ounce: inFAMOUS 2 refeito para rodar direto no Switch 2](docs/banner.jpg)

# Infam2-Ounce: inFAMOUS 2 no Nintendo Switch 2

**A sua cópia de PS3 do inFAMOUS 2, refeita como um programa nativo do Switch 2.**<br>
Sem emulador no console. Três modos gráficos, menu de ajustes dentro do jogo e um aplicativo que monta tudo para você.

[![Beta](https://img.shields.io/badge/situa%C3%A7%C3%A3o-beta-f2b200)](#em-que-pé-está)
[![Switch 2 com kaiHEN](https://img.shields.io/badge/Switch%202-homebrew%20com%20kaiHEN-E60012?logo=nintendoswitch&logoColor=white)](#o-que-você-precisa)
[![Na bateria: uns 45 fps](https://img.shields.io/badge/na%20bateria-uns%2045%20fps-1baf7a)](#quantos-fps-faz)
[![Vulkan](https://img.shields.io/badge/imagem-Vulkan%20(OunceVK)-AC162C?logo=vulkan&logoColor=white)](docs/BUILDING.md#how-it-works)
[![Licença: MIT](https://img.shields.io/badge/licen%C3%A7a-MIT-2a78d6)](LICENSE)

**[Read it in English](README.md)**

<a href="../../releases/latest"><img alt="Baixar o aplicativo para Windows" src="https://img.shields.io/badge/Baixar-aplicativo%20para%20Windows-f2b200?style=for-the-badge&logo=windows&logoColor=black" height="48"></a>

</div>

![New Marais no Switch 2](docs/shots/hero.jpg)

> **Aqui não tem nada do jogo, e não existe `.nro` pronto.** Você monta o programa no seu PC, com a sua própria cópia. O resultado contém o
> jogo, então é só seu: por favor, não compartilhe. [Por quê?](#perguntas-frequentes)

## Veja rodando

Todas as imagens são de um Switch 2 de verdade, no modo portátil. O número no canto é o overlay do próprio port.

| Desempenho | Equilibrado (teste) | Qualidade (teste) |
|:-:|:-:|:-:|
| ![Uma rua movimentada no Desempenho](docs/shots/city-performance.jpg) | ![A mesma rua no Equilibrado](docs/shots/city-balanced.jpg) | ![A mesma rua na Qualidade](docs/shots/city-quality.jpg) |

| Uma luta | Nos trilhos |
|:-:|:-:|
| ![Raios em uma luta](docs/shots/combat.jpg) | ![Deslizando nos trilhos](docs/shots/rails.jpg) |

## O que esta versão traz

O port começou a partir do [fork de Switch 2 do Bryce4643](https://github.com/Bryce4643/infamous2-port-NX), que rodava a cidade entre 23 e
30 fps. Isto é o que veio depois:

- **Mais quadros.** O trabalho que ficava em um núcleo do processador agora é dividido entre vários, 167 das funções mais usadas do jogo foram
  refeitas, e o programa é montado com o que aprendeu em uma partida real.
- **Modo docked nas suas mãos.** Com uma fonte de energia externa, a placa de vídeo roda na velocidade do dock. Liga sozinho.
  [O que isso muda na bateria](#modo-docked-e-o-seu-console).
- **O que é pequeno demais sai da frente.** Objetos que você nem notaria não são mais desenhados. No lugar mais pesado que achamos, o jogo foi
  de **24 para uns 45 fps**. O que está perto do Cole sempre fica.
- **Três modos gráficos**, prontos em um menu inicial com chuva, trovões e toque na tela.
- **Overlay em três tamanhos:** só o fps; com tempo do quadro e tempo de jogo; ou tudo, até cada núcleo do processador.
- **Funciona com a cópia em disco.** O fork pedia a versão digital e o RPCS3. Agora basta o disco, sem RPCS3.
- **Cheats.** Os 24 do port de PC, em uma aba do menu do jogo: vida, energia, pulo, poderes, karma, voo e locais salvos.
- **Pequenos confortos:** pular cutscenes segurando **+**, vibração na força que você quiser, botões do Switch 2 nos avisos do jogo e uma
  saída limpa para o menu de homebrew.
- **Ele mantém um diário.** Cada partida fica anotada no seu cartão, segundo a segundo. Assim dá para achar um problema em vez de adivinhar.

| O lugar mais pesado, com todos os objetos pequenos | O mesmo lugar, com eles escondidos |
|:-:|:-:|
| ![Antes](docs/shots/cull-off.jpg) | ![Depois](docs/shots/cull-on.jpg) |

## Os três modos

| | Desempenho | Equilibrado (teste) | Qualidade (teste) |
|---|:-:|:-:|:-:|
| Resolução | 720p, ou 540p na bateria | 1080p | 1080p |
| Meta | **até 60 fps** | 40 fps | 30 fps |
| Tela | 60 Hz | 120 Hz com VRR | 60 Hz |
| Sombras do sol | completas | completas | completas, com bordas suaves |
| Serrilhado | FXAA | FXAA | SMAA |
| Detalhe ao longe | um pouco menor | um pouco menor | completo |
| Objetos pequenos | escondidos | escondidos | quase todos ficam |
| Pessoas / trânsito | 75% / 50% | 75% / 50% | 100% / 100% |
| Melhor para | jogar agora | imagem mais nítida na tela do console | olhar a cidade com calma |

O Desempenho é o padrão, e é com ele que jogamos. O Equilibrado e a Qualidade **ainda não foram testados** na forma final: experimente e
[conte para a gente](../../issues) o que viu. Na aba **Avançado** do menu, você muda cada ajuste do seu jeito.

## Quantos fps faz

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/fps-dark-pt.svg">
  <img alt="Switch 2 no portátil. Nos trilhos em 540p: 25,1 fps na 0.0.16 e 40,6 na 0.0.19. No lugar mais pesado em 720p: 24,3 fps, e 44,5 escondendo objetos pequenos" src="docs/fps-light-pt.svg" width="760">
</picture>

Medido em um Switch 2 no portátil, com registros de cerca de um minuto:

| Onde | Imagem | Versão | Fps |
|---|---|:-:|:-:|
| Pela cidade, **só na bateria** | 540p | 0.1.8 | **uns 45** |
| Pela cidade, com carregador | 540p, modo docked | 0.1.8 | 52 |
| Andando por New Marais | 720p, modo docked | 0.1.3 | **41 a 48** |
| O lugar mais pesado que achamos | 720p, modo docked | 0.1.2 | 24, ou **44 a 46** escondendo objetos pequenos |
| Andando pela cidade | 1080p, modo docked | 0.1.1 | 36 |
| O lugar mais pesado | 1080p, modo docked | 0.1.1 | 24 |
| Pela cidade, escondendo objetos pequenos | 720p | 0.1.2 | 41 |
| Nos trilhos | 720p | 0.1.0 | 36 a 38 |
| Nos trilhos | 540p | 0.0.19 | 40,6 |

"Modo docked" é o console nas mãos com uma fonte externa ligada. As duas linhas da 0.1.8 são médias de jogo de verdade, 16 minutos na
bateria e um minuto e meio com carregador, e não do mesmo trajeto. Na bateria, o jogo ficou abaixo de 30 fps em menos de 1% do tempo.

**Ainda não segura 60 fps.** Quase sempre quem limita é o processador: a tarefa principal do jogo ocupa cerca de 90% de um núcleo. As
cutscenes rodam a 30 fps, como no PS3. Os números são médias, e um momento cheio de gente pode ficar abaixo deles.

## Em que pé está

Isto é uma **beta**. O jogo roda, salva, vibra e fecha direito. Problemas conhecidos:

- Às vezes a tela fica preta ao iniciar. A versão mais nova tenta de novo sozinha; se continuar preta, feche o jogo pelo HOME e abra outra vez.
  *(O conserto ainda não foi confirmado no console.)*
- Objetos pequenos podem surgir de repente ao longe.
- Jogamos no portátil. **No dock ainda não foi testado.**
- **O aplicativo é novo.** Cada parte foi testada separada, mas ainda não terminamos uma primeira instalação completa em um Windows limpo. Se ele
  parar, [conte onde](../../issues), ou monte [à mão](docs/BUILDING.md), que é como a nossa cópia é feita.
- Só jogamos com o disco dos EUA. Veja [quais cópias funcionam](#o-que-você-precisa).

## O que você precisa

**Para jogar**

| | |
|---|---|
| Um Switch 2 com [kaiHEN](https://github.com/ouncebrew/kaihen) | Já rodando homebrew. Este projeto não ajuda com essa parte. |
| Um cartão microSD | Com uns 16 GB livres. |

**Para montar, uma vez, no seu PC**

| | |
|---|---|
| A sua cópia do inFAMOUS 2 | A pasta com `PS3_GAME`, um `.iso` ou um `.pkg`. Um `.iso` encriptado precisa da chave do disco (`.dkey` ou `.ird`). |
| Um PC com Windows | Windows 10 ou 11, 64 bits. |
| Espaço livre | 65 GB, em um drive NTFS. |
| Memória | 8 GB no mínimo; 16 GB ou mais é bem melhor. |
| WSL | Já faz parte do Windows. Se estiver desligado, o aplicativo mostra um botão que liga; depois é só reiniciar o PC. Nada mais precisa ser instalado: as ferramentas ficam na pasta do aplicativo, e um botão as apaga quando você quiser. |
| Internet | Para as ferramentas e os arquivos de atualização da própria Sony. |

**Qual cópia?**

| Cópia | |
|---|---|
| BCUS98125 (disco dos EUA) | ✅ Jogada no console por nós |
| BCES01143, BCES01144 (Europa), BCES01229 (Turquia), BCAS20181 (Ásia) | Devem funcionar: o código do jogo é o mesmo. **Ainda não testadas** |
| NPUA80638 (EUA, digital) | O fork de onde este port saiu foi feito com ela. Ainda não testada por nós. Precisa da sua licença `.rap` |
| NPEA00318 (Europa, digital) | Deve funcionar. **Ainda não testada.** Precisa da sua licença `.rap` |

## Instale em 3 passos

![O aplicativo](docs/shots/app-pt.jpg)

1. Baixe o aplicativo na [versão mais recente](../../releases/latest), extraia o zip inteiro em uma pasta só dele e abra o
   **Infam2-Ounce Setup**. O Windows pode perguntar antes, porque o programa é novo e não tem assinatura: clique em *Mais informações* e em
   *Executar assim mesmo*.
2. **Escolha o jogo** e depois **o cartão microSD** (ou qualquer pasta, para copiar você mesmo). O campo da atualização pode ficar vazio: o
   aplicativo baixa a oficial do servidor da Sony.
3. Clique em **Começar** e espere. A primeira vez leva de 30 a 60 minutos em um PC de 4 núcleos, mais os downloads. As próximas versões levam
   poucos minutos, porque o jogo já traduzido é guardado.

Se parar, ele diz o motivo e continua de onde estava na próxima vez. A sua cópia do jogo só é lida, nunca modificada.

Linux, ou prefere sem aplicativo? O [docs/BUILDING.md](docs/BUILDING.md) (em inglês) tem cada passo.

## Como jogar

1. No console, abra qualquer jogo **segurando R**. O menu de homebrew aparece com toda a memória livre, e o port precisa disso.
2. Escolha **inFAMOUS 2 port**. O menu inicial abre; aperte **+** para jogar.

![O menu inicial](docs/shots/start-menu.jpg)

| Botões | |
|---|---|
| **L + R + ZL + ZR**, ou **+** e **−** juntos | O menu dentro do jogo: imagem, detalhes, efeitos, overlay. As mudanças aparecem na hora. |
| **R**, dentro desse menu | Os cheats. **L** volta aos ajustes. Os que mudam o save na hora pedem A duas vezes: copie o save antes. |
| **L3 + R3** juntos | Tira um print direto da placa de vídeo, sem perda. Fica em `switch/infamous2-port/prints`. |
| **+**, segurando por um segundo | Pula uma cutscene. |

![O menu dentro do jogo](docs/shots/game-menu.jpg)

Os menus seguem o idioma do console: português, inglês, espanhol, francês, russo e chinês simplificado. *(Novidade, ainda não testada no console.)*
Para fechar, use **Sair do jogo** nesse menu, ou o HOME. Seus saves ficam em `switch/infamous2-port/game`, no cartão, e uma atualização não
mexe neles.

### Modo docked e o seu console

O modo docked aumenta as frequências da placa de vídeo, de 561 para 1007 MHz, a mesma velocidade que a Nintendo usa no dock. **Ele precisa de
uma fonte de energia externa** e liga sozinho quando o console reconhece uma. Não há nada para ativar. A porta USB de um PC já basta para o
console reconhecer.

Só na bateria, a placa de vídeo e a memória ficam na velocidade normal do portátil. Qualquer aumento, por menor que seja, faz o console rodar o
processador pela metade, e o jogo cai para menos de 30 fps. O port cuida disso sozinho, e o modo Desempenho abre em 540p em vez de 720p.

- No USB de um PC a bateria continua caindo, perto de 1% por minuto em uma medição curta. Com carregador de parede, ela subiu durante o jogo.
- Só na bateria, medimos de 30 a 40% por hora.
- Desliga sozinho quando a bateria está caindo e abaixo de 20%, ou quando o console chega a 80 °C. Volta quando está tudo bem.
- A velocidade volta ao normal quando você fecha o jogo.

Ele vem ligado porque o jogo precisa. **O uso é por sua conta e risco**, e o mesmo vale para rodar homebrew: um console modificado pode ser
banido do online, e um exploit pode dar errado.

## Deu problema?

O port guarda um diário de cada partida em `switch/infamous2-port/logs`, no cartão. Nenhum nome, conta ou número de série entra nele.

| Arquivo | |
|---|---|
| `partida-….tsv` | A cada segundo: fps, núcleos, placa de vídeo, memória, temperatura, bateria e onde o Cole estava. |
| `resumo-….txt` | O mesmo em palavras, a cada cinco minutos. |
| `queda-….txt` | O que sobrou de uma partida que não terminou direito. |

- **No aplicativo:** escolha o cartão e clique no botão dos logs. Sai um `.zip` só, com um relatório fácil de ler e sem os nomes e pastas do
  seu PC.
- **No console:** depois de uma queda, a próxima abertura avisa e mostra um código para ler com o celular. Ele abre um relato já preenchido.
  Nada é enviado sozinho. *(Novidade, ainda não testada no console.)*

Depois abra um [relato](../../issues/new/choose) e arraste o `.zip` para lá. Pode ser em português. É a melhor ajuda que você pode dar.

## Perguntas frequentes

**Por que não existe um `.nro` pronto?**<br>
Um emulador não tem o jogo dentro; este programa tem. O `.nro` é o próprio jogo, traduzido para o Switch 2. Distribuir seria distribuir o
jogo. Por isso cada um monta o seu, e ninguém deve passar adiante.

**É um emulador?**<br>
Não. O código de PS3 do jogo é traduzido para C no seu PC e compilado para o processador do console. A imagem é desenhada com Vulkan.

**Vou ter 60 fps?**<br>
Ainda não de forma estável. O Desempenho mira nisso e faz uns 45 em média na bateria, e mais com carregador. [Os números reais estão aqui](#quantos-fps-faz).

**Onde consigo o jogo?**<br>
Do seu disco ou da sua compra. O guia do RPCS3 mostra [como copiar um disco](https://rpcs3.net/quickstart#dumping_drives). Por favor, não peça
cópias aqui.

**Preciso da atualização do jogo?**<br>
Sim, mas o aplicativo baixa sozinho, da Sony. Se você já tem, pode apontar a pasta.

**Tem dublagem em português?**<br>
Sim, se a sua cópia tiver. Você escolhe a voz e as legendas separadas, no menu inicial.

**Funciona no primeiro Switch?**<br>
Este não. Para ele, veja o [port do 4evry1](https://github.com/4evry1/infamous2-port-NX). Para PC, o
[do SamiEnazi](https://github.com/SamiEnazi/infamous2-port).

**Como atualizo?**<br>
O aplicativo procura uma versão nova toda vez que abre e mostra o que mudou. Clique em **Atualizar agora** e depois em **Começar**. Saves e ajustes ficam.

**Como removo?**<br>
Apague `switch/infamous2-port` e `switch/Infamous2Recomp-286.nro` do cartão, e a pasta do aplicativo no PC. Copie seus saves antes.

## Roadmap

**Pronto**
- [x] Cópia em disco, sem RPCS3
- [x] Trabalho de desenho dividido entre vários núcleos, e 167 funções refeitas
- [x] Saída em 1080p com FSR 1
- [x] Modo docked com fonte externa
- [x] Processador na velocidade cheia na bateria
- [x] Cheats do port de PC no menu do jogo
- [x] Objetos pequenos distantes escondidos, e pessoas longe pensando menos vezes
- [x] Menu inicial, menu dentro do jogo, pular cutscenes, vibração e saída limpa

**Em teste agora**
- [ ] Menu em seis idiomas, tamanhos do overlay, diário da partida e relato de queda
- [ ] Equilibrado (40 fps em 120 Hz com VRR) e Qualidade
- [ ] Conserto da tela preta ao iniciar
- [ ] O aplicativo em um PC limpo
- [ ] Tempo restante de bateria no overlay

**Planejado**
- [ ] Fps mais firme e mais perto de 60: menos trabalho para a tarefa principal do jogo
- [ ] FSR 2 e depois FSR 3.1, para um 1080p nítido que pesa menos
- [ ] Objetos surgindo com mais suavidade
- [ ] Carregamento mais leve
- [ ] Perfil para o dock, começando em 1440p
- [ ] Troféus em pop-up, e uma lista deles
- [ ] A DLC do próprio jogo (roupas, Amps e poderes), para quem tem os arquivos
- [ ] Lista de mods com liga e desliga
- [ ] HD Rumble no nível dos jogos de Switch 2

**Não dá:** DLSS. A versão oficial da NVIDIA depende de uma peça que só existe no driver de PC, então não abre em homebrew.

## Créditos

Este port existe por causa do trabalho de outras pessoas:

- **[Bryce4643/infamous2-port-NX](https://github.com/Bryce4643/infamous2-port-NX)**: o primeiro port para Switch 2, de onde este saiu: a camada
  do kaiHEN, a janela de memória, a montagem em contêiner e o menu dentro do jogo (MIT).
- **[SamiEnazi/infamous2-port](https://github.com/SamiEnazi/infamous2-port)**: o port nativo de PC e o motor ps3recomp que ele mantém
  (`engine/`), a base de tudo aqui (MIT).
- **[4evry1/infamous2-port-NX](https://github.com/4evry1/infamous2-port-NX)**: o port de Switch 1, com a camada Horizon, o trabalho em aarch64
  e os caminhos NEON da SPU (MIT).
- **[ps3recomp](https://github.com/sp00nznet/ps3recomp)**, de Ned Heller / sp00nznet e colaboradores, e o
  **[fork do Noah Peterson](https://github.com/NoahBPeterson/ps3recomp)**: o recompilador e o runtime (MIT; licença completa em
  [`engine/LICENSE`](engine/LICENSE), colaboradores em `engine/CONTRIBUTORS.md`).
- **[erikomis/infamous2-recomp](https://github.com/erikomis/infamous2-recomp)**, de Erik Martins: o port de onde o de PC começou, guardado em
  `base/` (MIT; [`base/LICENSE`](base/LICENSE), [`base/CREDITS.pt-BR.md`](base/CREDITS.pt-BR.md)).
- **[ThiagoFraga761/infamous2-pc](https://github.com/ThiagoFraga761/infamous2-pc)**: as versões nativas das tarefas SPU mais pesadas do jogo,
  em `natives/spu/`, e o trabalho de iluminação (MIT; o aviso dele fica em cada arquivo).
- **[ouncebrew](https://github.com/ouncebrew)**: kaiHEN, ounce-devkit, libounce e OunceVK, que tornam possível o homebrew no Switch 2.
- **bungholio** e [ArtemisPS3](https://github.com/bucanero/ArtemisPS3), **L_**, **tiffsomniac** e **Yahfz**: os códigos, patches e o formato de
  mods por trás dos cheats, mods e opções de corte do motor (veja `cheats/NOTES.md`).
- **[RPCS3](https://github.com/RPCS3/rpcs3)** e sua equipe: a pesquisa deles ensinou muito do que o port sabe sobre o PS3. Nenhum código do
  RPCS3 está aqui (ele é GPL).
- [devkitPro](https://devkitpro.org), [LLVM](https://llvm.org), [SIMDe](https://github.com/simd-everywhere/simde) (MIT),
  [glslang](https://github.com/KhronosGroup/glslang), os cabeçalhos do [SDL2](https://libsdl.org), SMAA, AMD FidelityFX FSR 1 / CAS, NVIDIA
  FXAA 3.11 e as outras bibliotecas em `engine/third_party/`, cada uma com a sua licença.
- Fontes: as letras dos menus vêm de fontes sob a [SIL Open Font License 1.1](https://openfontlicense.org), citadas em
  `switch/horizon/src/hz_ui_font.inc`.

O primeiro trabalho para Switch 2 é do Bryce4643, escrito com o [Claude Code](https://claude.com/claude-code).

O Infam2-Ounce é feito por [GabrielDZN](https://github.com/GabrielDZN): suporte ao disco, modo docked, modos gráficos, menus, overlay, diário,
aplicativo e os testes no console. O código também é escrito com o [Claude](https://claude.com/claude-code).

## Aviso legal

Este é um projeto de fã, para quem tem o jogo. Não é afiliado nem aprovado por Sony Interactive Entertainment, Sucker Punch Productions ou
Nintendo. *inFAMOUS* é marca da Sony Interactive Entertainment LLC; Nintendo Switch é marca da Nintendo.

Este repositório não contém arquivos do jogo, firmware nem chaves. Tudo o que é do jogo é lido da sua cópia, no seu PC. Não compartilhe
montagens do jogo nem arquivos tirados dele.

O código daqui está sob a licença MIT (veja [`LICENSE`](LICENSE)). O motor (`engine/`) e a base (`base/`) mantêm as próprias licenças MIT e
avisos de autoria. As bibliotecas em `engine/third_party/` mantêm as delas; `engine/third_party/rl_achievements` usa a Recomp Achievements
License 1.0, não a MIT. O `switch2/lsfg/lsfg-vk-switch.patch` é um patch do lsfg-vk e é GPL-3.0, como ele.
