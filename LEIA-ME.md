<div align="center">

![Infam2-Ounce: inFAMOUS 2 refeito para rodar direto no Switch 2](docs/banner.jpg)

# Infam2-Ounce: inFAMOUS 2 no Nintendo Switch 2

**A sua cópia de PS3 do inFAMOUS 2, refeita como um programa nativo do Switch 2.**<br>
Sem emulador no console. Até 60 fps, menu de ajustes dentro do jogo e um aplicativo que monta tudo para você.

[![Beta](https://img.shields.io/badge/situa%C3%A7%C3%A3o-beta-f2b200)](#em-que-pé-está)
[![Switch 2 com kaiHEN](https://img.shields.io/badge/Switch%202-homebrew%20com%20kaiHEN-E60012?logo=nintendoswitch&logoColor=white)](#o-que-você-precisa)
[![Com carregador: uns 50 fps, chega a 60](https://img.shields.io/badge/com%20carregador-uns%2050%2C%20chega%20a%2060%20fps-1baf7a)](#quantos-fps-faz)
[![Na bateria: uns 40 fps](https://img.shields.io/badge/na%20bateria-uns%2040%20fps-1baf7a)](#quantos-fps-faz)
[![Vulkan](https://img.shields.io/badge/imagem-Vulkan%20(OunceVK)-AC162C?logo=vulkan&logoColor=white)](docs/BUILDING.md#how-it-works)
[![Licença: MIT](https://img.shields.io/badge/licen%C3%A7a-MIT-2a78d6)](LICENSE)

**[Read it in English](README.md)**

<a href="../../releases/latest"><img alt="Baixar o aplicativo para Windows" src="https://img.shields.io/badge/Baixar-aplicativo%20para%20Windows-f2b200?style=for-the-badge&logo=windows&logoColor=black" height="48"></a>

</div>

![Deslizando nos trilhos a 54 fps](docs/shots/hero.jpg)

*Nos trilhos de New Marais: 54 fps em 720p, com carregador.*

> **Aqui não tem nada do jogo, e não existe `.nro` pronto.** Você monta o programa no seu PC, com a sua própria cópia. O resultado contém o
> jogo, então é só seu: por favor, não compartilhe. [Por quê?](#perguntas-frequentes)

## Veja rodando

Estas imagens são de um Switch 2 de verdade, no portátil, no modo Desempenho em 720p. O número no canto é o overlay do próprio port. Cada par é
o mesmo lugar, com segundos de diferença.

| Só na bateria | Com carregador |
|:-:|:-:|
| ![Uma luta a 39 fps](docs/shots/fight-battery.jpg) | ![A mesma luta a 55 fps](docs/shots/fight-charger.jpg) |
| Uma luta: **39 fps** | **55 fps** |
| ![Do alto da catedral, 34 fps](docs/shots/cathedral-battery.jpg) | ![A mesma vista a 56 fps](docs/shots/cathedral-charger.jpg) |
| O alto da catedral: **34 fps** | **56 fps** |
| ![Uma rua a 36 fps](docs/shots/street-battery.jpg) | ![A mesma rua a 50 fps](docs/shots/street-charger.jpg) |
| Uma rua: **36 fps** | **50 fps** |

Na bateria, o jogo normalmente abre em 540p, que é mais rápido: uns 40 fps. [Todos os números](#quantos-fps-faz).

## O que esta versão traz

O port começou a partir do [fork de Switch 2 do Bryce4643](https://github.com/Bryce4643/infamous2-port-NX), que rodava a cidade entre 23 e
30 fps. Isto é o que veio depois:

- **Mais quadros.** O trabalho que ficava em um núcleo do processador agora é dividido entre vários, 167 das funções mais usadas do jogo foram
  refeitas, e o programa é montado com o que aprendeu em uma partida real.
- **Modo docked nas suas mãos.** Com uma fonte de energia externa, a placa de vídeo roda na velocidade do dock. Liga sozinho.
  [O que isso muda na bateria](#modo-docked-e-o-seu-console).
- **O que é pequeno demais sai da frente.** Objetos que você nem notaria não são mais desenhados. No lugar mais pesado que achamos, o jogo foi
  de **24 para uns 45 fps**. O que está perto do Cole sempre fica.
- **Dois modos gráficos**, Desempenho e Qualidade, escolhidos em um menu inicial com chuva, trovões e toque na tela.
- **Overlay em três tamanhos:** só o fps; com tempo do quadro e tempo de jogo; ou tudo, até cada núcleo do processador.
- **Funciona com a cópia em disco.** O fork pedia a versão digital e o RPCS3. Agora basta o disco, sem RPCS3.
- **Cheats.** Os 24 do port de PC, em uma aba do menu do jogo: vida, energia, pulo, poderes, karma, voo e locais salvos.
- **Pequenos confortos:** pular cutscenes segurando **+**, vibração na força que você quiser, botões do Switch 2 nos avisos do jogo e uma
  saída limpa para o menu de homebrew.
- **Ele mantém um diário.** Cada partida fica anotada no seu cartão, segundo a segundo. Assim dá para achar um problema em vez de adivinhar.

| Uma vista pesada na bateria, com todos os objetos pequenos: **25 fps** | A mesma vista, com eles escondidos: **31 fps** |
|:-:|:-:|
| ![Antes](docs/shots/cull-off.jpg) | ![Depois](docs/shots/cull-on.jpg) |

## A imagem

| | Desempenho | Qualidade (teste) |
|---|:-:|:-:|
| Resolução | 720p, ou 540p na bateria | 1080p |
| Meta | **até 60 fps** | 40 fps (34 em média para nós) |
| Carregador | não precisa | precisa |
| Tela | 120 Hz com VRR | 120 Hz com VRR |
| Melhor para | jogar agora | imagem mais nítida |

Os dois têm sombras do sol completas, FXAA, um pouco menos de detalhe ao longe e objetos pequenos distantes escondidos. Na aba **Avançado** do menu, você
muda cada ajuste do seu jeito.

> [!IMPORTANT]
> **O Qualidade só abre em 1080p na primeira abertura do jogo.** Se você sair e abrir de novo, o jogo avisa e abre em Desempenho. Para voltar ao 1080p, feche
> tudo pelo HOME e abra o menu de homebrew outra vez. Sem carregador, ele também abre em Desempenho.

**Por que essa regra?** Na 0.2.2, o nosso console **desligou sozinho duas vezes** em 1080p, e mais uma partida fechou sozinha. Nas três, o jogo tinha sido
reaberto sem fechar pelo HOME, e a placa de vídeo não conseguiu pegar memória. As três partidas que sabemos ter sido a primeira abertura
rodaram sem problema, uma delas por 12 minutos. Desde a 0.2.4, o jogo limpa essa memória ao fechar e ao abrir, e no nosso teste ela voltou inteira. A regra
acima continua valendo além disso. Ainda não provamos que foi
isso que desligou o console. Se acontecer com você, pare de usar o Qualidade e [conte para a gente](../../issues).

| Nos trilhos: **30 fps** | Do alto de uma torre: **30 fps** |
|:-:|:-:|
| ![1080p: Cole nos trilhos à noite, a 30 fps](docs/shots/quality-rails.jpg) | ![1080p: as ruas vistas do alto de uma torre, a 30 fps](docs/shots/quality-tower.jpg) |

*1080p, com carregador, na 0.2.2. Estas duas são de um modo Qualidade mais antigo, a 30 fps e com mais detalhes, que saiu.*

## Quantos fps faz

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/fps-dark-pt.svg">
  <img alt="Mesmo lugar, na bateria e com carregador, em 720p: alto da catedral 34 e 56 fps, luta 39 e 55, trilhos 35 e 54, rua 36 e 50" src="docs/fps-light-pt.svg" width="760">
</picture>

Médias, medidas em um Switch 2 no portátil com os registros do próprio port:

| Onde | Imagem | Versão | Fps |
|---|---|:-:|:-:|
| Pela cidade, **com carregador** | 720p, modo docked | 0.2.0 | **uns 50, e chega a 60 em lugares mais leves** |
| Pela cidade, **só na bateria**, uma partida de 85 minutos | 540p | 0.2.4 | **39** |
| Pela cidade, só na bateria, **montado pelo aplicativo** | 540p | 0.2.4 | **37** |
| Pela cidade, só na bateria, com ajustes mais leves | 540p | 0.1.8 | 44 |
| Pela cidade, só na bateria | 720p | 0.2.0 | 34 |
| O lugar mais pesado que achamos | 720p, modo docked | 0.1.2 | 24, ou **44 a 46** escondendo objetos pequenos |
| Pela cidade, **modo Qualidade**, 26 minutos em quatro partidas | 1080p, com carregador | 0.2.2 e 0.2.4 | **34** |
| Andando pela cidade | 1080p, modo docked | 0.1.1 | 36 |
| O lugar mais pesado | 1080p, modo docked | 0.1.1 | 24 |

"Modo docked" é o console nas mãos com uma fonte externa ligada. A partida de 85 minutos
ficou abaixo de 30 fps em 4% do tempo e não perdeu força com o passar do tempo. A dos ajustes mais leves (um nível de sombra do sol, metade das pessoas, objetos mais simples ao longe) são 14 minutos.
As duas linhas de 720p têm de três a cinco minutos cada, quase sempre em lugares pesados.

A resolução é escolhida quando o jogo abre: abra na bateria para 540p, ou já com o carregador para 720p.

**O seu pode ficar um pouco abaixo.** Estes números são da nossa montagem, que o compilador também ajustou com uma gravação do nosso jogo. Essa
gravação é feita a partir do jogo, então não pode ser compartilhada, e o aplicativo monta sem ela. Na bateria, a nossa deu 39 fps e a do aplicativo 37, uns 5% a menos.
Se quiser, [faça a sua](docs/BUILDING.md) (em inglês).

**Ainda não segura 60 fps.** Quase sempre quem limita é o processador: a tarefa principal do jogo ocupa cerca de 90% de um núcleo. As
cutscenes rodam a 30 fps, como no PS3. Os números são médias, e um momento cheio de gente pode ficar abaixo deles.

## Em que pé está

Isto é uma **beta**. O jogo roda, salva, vibra e fecha direito. Problemas conhecidos:

- **O Qualidade (1080p) é um teste.** Ele precisa do carregador e da primeira abertura do jogo. [Veja o porquê](#a-imagem).
- **A tela preta ao iniciar está resolvida**, até onde sabemos: ela não aparece para nós desde a 0.2.1. Se aparecer para você, feche o jogo pelo HOME,
  abra outra vez e [conte para nós](../../issues).
- Objetos pequenos podem surgir de repente ao longe.
- Jogamos no portátil. **No dock ainda não foi testado.**
- **O aplicativo é novo.** Fizemos com ele uma instalação completa, do zero, em um PC com Windows 11 que já tinha o WSL, e jogamos o resultado. Se o seu
  parar, [conte onde](../../issues), ou monte [à mão](docs/BUILDING.md) (em inglês).
- Só jogamos com o disco dos EUA. Veja [quais cópias funcionam](#o-que-você-precisa).

## O que você precisa

**Para jogar**

| | |
|---|---|
| Um Switch 2 com [kaiHEN](https://github.com/ouncebrew/kaihen) | Já rodando homebrew. Este projeto não ajuda com essa parte. |
| Um cartão microSD | Com uns 16 GB livres. **É só isso que o cartão precisa.** |

**Para montar, uma vez, no seu PC**

| | |
|---|---|
| A sua cópia do inFAMOUS 2 | A pasta com `PS3_GAME`, um `.iso` ou um `.pkg`. Um `.iso` encriptado precisa da chave do disco (`.dkey` ou `.ird`). |
| Um PC com Windows | Windows 10 ou 11, 64 bits. |
| Espaço livre **no PC** | Uns 40 GB, em um drive NTFS; uns 55 GB se a sua cópia for um `.iso` ou um `.pkg`, que é descompactado ali. **Não é espaço no cartão microSD**: é só para o Windows montar o jogo, e depois o botão **Liberar espaço** do aplicativo apaga as ferramentas de montagem. A versão 0.2.4 do aplicativo ainda mostra 65 GB, mais do que precisa: ela começa com 35 GB ou mais. |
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
   poucos minutos: o aplicativo reconhece o que já montou e o jogo que já está no cartão, e faz só o que mudou. Se quiser, marque *Montar tudo
   do zero*.

Se parar, ele diz o motivo e continua de onde estava na próxima vez. A sua cópia do jogo só é lida, nunca modificada.

Linux, ou prefere sem aplicativo? O [docs/BUILDING.md](docs/BUILDING.md) (em inglês) tem cada passo.

## Como jogar

1. No console, abra qualquer jogo **segurando R**. O menu de homebrew aparece com toda a memória livre, e o port precisa disso.
2. Escolha **inFAMOUS 2 port**. O menu inicial abre; aperte **+** para jogar.

| Botões | |
|---|---|
| **L + R + ZL + ZR**, ou **+** e **−** juntos | O menu dentro do jogo: imagem, detalhes, efeitos, overlay. As mudanças aparecem na hora. |
| **R**, dentro desse menu | Os cheats. **L** volta aos ajustes. Os que mudam o save na hora pedem A duas vezes: copie o save antes. |
| **L3 + R3** juntos | Tira um print direto da placa de vídeo, sem perda. Fica em `switch/infamous2-port/prints`. |
| **+**, segurando por um segundo | Pula uma cutscene. |

Os menus seguem o idioma do console: português, inglês, espanhol, francês, russo e chinês simplificado. Eles funcionam
perfeitamente no nosso console. Só uma pessoa testou, então, se alguma frase soar estranha no seu idioma, [conte para a gente](../../issues).

Para fechar, use **Sair do jogo** nesse menu, ou o HOME. Seus saves ficam em `switch/infamous2-port/game`, no cartão, e uma atualização não
mexe neles. Cada save também tem uma cópia em `Infamous2savebackup`,
na raiz do cartão, com a anterior ao lado (`.old`). No nosso teste da 0.2.2, a cópia foi feita já no primeiro save. Se a pasta do port for apagada, é só instalar de novo: as cópias voltam sozinhas, como cinco dos nossos voltaram no console.

### Modo docked e o seu console

O modo docked aumenta as frequências da placa de vídeo, de 561 para 1007 MHz, a mesma velocidade que a Nintendo usa no dock. **Ele precisa de
uma fonte de energia externa** e liga sozinho quando o console reconhece uma. Não há nada para ativar. A porta USB de um PC já basta para o
console reconhecer.

Só na bateria, a placa de vídeo e a memória ficam na velocidade normal do portátil. Qualquer aumento, por menor que seja, faz o console rodar o
processador pela metade, e o jogo cai para menos de 30 fps. O port cuida disso sozinho, e o modo Desempenho abre em 540p em vez de 720p.

- No USB de um PC a bateria continua caindo, perto de 1% por minuto em uma medição curta. Com carregador de parede, ela subiu durante o jogo.
- Só na bateria, medimos uns 45% por hora na 0.2.4, pouco mais de duas horas com a carga cheia.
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
  Nada é enviado sozinho. Na 0.2.2, uma queda de verdade no nosso console gravou o arquivo de relato sozinha.

Depois abra um [relato](../../issues/new/choose) e arraste o `.zip` para lá. Pode ser em português. É a melhor ajuda que você pode dar.

## Perguntas frequentes

**Por que não existe um `.nro` pronto?**<br>
Um emulador não tem o jogo dentro; este programa tem. O `.nro` é o próprio jogo, traduzido para o Switch 2. Distribuir seria distribuir o
jogo. Por isso cada um monta o seu, e ninguém deve passar adiante.

**É um emulador?**<br>
Não. O código de PS3 do jogo é traduzido para C no seu PC e compilado para o processador do console. A imagem é desenhada com Vulkan.

**Vou ter 60 fps?**<br>
Ainda não de forma estável. Com carregador, o jogo chega a 60 em lugares mais leves e faz uns 50 em média. Na bateria, a média é de uns 40, e o VRR deixa isso liso. [Os números reais estão aqui](#quantos-fps-faz).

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
Apague `switch/infamous2-port` e `switch/Infamous2Recomp-286.nro` do cartão, e a pasta do aplicativo no PC. Seus saves continuam em `Infamous2savebackup`, para quando você instalar de novo.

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
- [x] Menus em seis idiomas
- [x] Uma cópia de cada save em outra pasta
- [x] Diário da partida, e um arquivo de relato depois de uma queda
- [x] O aplicativo: uma instalação completa, do zero, em um PC até agora
- [x] A tela preta ao iniciar: não aparece desde a 0.2.1

**Pronto nas nossas versões de teste** (não está na 0.2.4; vem na próxima versão pública)
- [x] As sombras distantes do sol são guardadas por alguns quadros, em vez de redesenhadas toda vez: parado no mesmo lugar, na bateria, de 37 para 42 fps em 540p
- [x] A confirma e B volta nos menus do próprio jogo, como no resto do Switch
- [x] Porcentagem e tempo restante de bateria, no overlay médio e no completo
- [x] O aplicativo diz se você está na versão mais nova e atualiza com um clique
- [x] Quantos saves você quiser, numa lista com foto, karma, tempo de jogo, progresso e troféus de cada um
- [x] Aviso de troféu com o ícone do próprio troféu, e um som novo inspirado no do PS3
- [x] Os cheats mais novos do port de PC: todos os bônus de karma de uma vez e a cor do raio
- [x] "Liberar todos os poderes" que continua depois de salvar e carregar
- [x] Avisos de troféu animados, com uma festa na tela toda para a platina
- [x] O momento do troféu salvo como um vídeo de 30 segundos no Álbum do console

**Em teste agora**
- [ ] Menos engasgo quando a cidade carrega: cada quarteirão entra em vários quadros, e não num só
- [ ] Sombra nítida do sol que pode alcançar mais longe
- [ ] Dois modos mais nítidos, sem a etiqueta de teste: Equilibrado (900p, até 60 fps) e Qualidade (1080p, até 40 fps). O 1080p rodou 28 minutos sem falhas. Eles pedem carregador, e o jogo fechado pelo HOME antes de abrir

**Defeito conhecido**
- [ ] O Lightning Tether não prende nas paredes. A próxima versão anota cada passo dele, para descobrir o motivo

**Planejado para a 0.4.0**
- [ ] **FSR 2 e depois FSR 3.1, nos modos gráficos.** Desempenho em 540p e 60 fps, Equilibrado desenhado em 720p e mostrado em 1080p, a 40 fps, e Qualidade em 1080p cheio, com o FSR só para limpar o serrilhado (a ideia do DLAA)
- [ ] Texturas em HD, com o pacote do port de PC (baixado à parte)
- [ ] **Controles por movimento**: ajustar a mira mexendo o console ou o controle, e um balanço firme para bater com o Amp
- [ ] **Um menu novo dentro do jogo**, mais dinâmico e bonito, no estilo do menu do port de PC: grupos na lateral, chavinhas e barras, uma explicação curta de cada ajuste e o jogo aparecendo atrás

**Planejado**
- [ ] 40 fps firmes com VRR na bateria, e depois mais perto de 60: menos trabalho para a tarefa principal do jogo
- [ ] Legendas maiores e mais nítidas, com tamanho à escolha
- [ ] Logs bem menores, e um modo de economia de bateria com a tela em 60 Hz
- [ ] Objetos surgindo com mais suavidade
- [ ] Carregamento mais leve
- [ ] Perfil para o dock, começando em 1440p
- [ ] Uma lista com os seus troféus
- [ ] A DLC do próprio jogo (roupas, Amps e poderes), para quem tem os arquivos
- [ ] Lista de mods com liga e desliga
- [ ] HD Rumble no nível dos jogos de Switch 2

**Em espera:** geração de quadros com LSFG (com a sua cópia do Lossless Scaling). Ela roda nas nossas versões de teste, de 30 para 60 fps, mas o Cole aparece duplicado quando a câmera gira. 40 fps com VRR ficou melhor, então isso vem primeiro.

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
