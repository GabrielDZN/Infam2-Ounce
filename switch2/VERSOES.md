# Versões

- **0.0.x**: cada montagem nova que vai para o console sobe o último número.
- **0.x.0**: um grande avanço sobe o número do meio.
- **1.0.0**: a versão final do roadmap.

O número fica em `switch/horizon/include/inf2_versao.h`.

## 0.2.4 beta (01/01/2027, testada: 1080p a 34 fps na primeira abertura; reaberta, cai para Desempenho; a memória da placa voltou inteira)
- Dois modos na aba Gráficos: Desempenho e Qualidade. O Qualidade é o antigo Equilibrado (1080p, 40 fps, VRR), que rodou 12 minutos seguidos sem falhar. O Qualidade antigo (30 fps, mais detalhes) saiu.
- 1080p só com carregador e na primeira abertura do jogo. Sem isso, o jogo avisa e abre em Desempenho. Para voltar ao 1080p, feche pelo HOME e abra o menu homebrew de novo.
- Programa de instalação: arquivos com a hora no futuro não param mais a montagem, e uma montagem que parou continua sem traduzir o jogo de novo.
- "Voltar ao menu inicial" saiu do menu do jogo na versão pública e fica só nas nossas montagens (`HZ_DEV=1`). Para trocar de modo, saia do jogo e abra de novo.
- Ao fechar e ao abrir, o port devolve a memória da placa de vídeo que o driver deixava marcada. Nas partidas reabertas em 1080p, a placa não conseguia pegar memória, e o console desligou duas vezes.

## 0.2.3 (31/12/2026, publicada sem teste no console)
- A primeira versão pública.
- Os modos em 1080p (Equilibrado e Qualidade) saíram por enquanto: nos dois, a placa de vídeo ficou sem memória. Uma partida caiu, e na outra o console desligou sozinho 20 segundos depois. Quem tinha algum deles gravado, ou 1080p no Avançado, abre em Desempenho.

## 0.2.2 (31/12/2026, testada: backup do save funcionou; em 1080p faltou memória na placa de vídeo)
- Backup dos saves: cada save gravado é copiado também para `Infamous2savebackup`, na raiz do cartão, e a cópia anterior fica ao lado (`.old`). Se a pasta do port for apagada, as cópias voltam sozinhas na primeira abertura.
- Os três modos ficam lado a lado na aba Gráficos: Desempenho, Equilibrado (1080p, 40 fps, VRR) e Qualidade (1080p, 30 fps, imagem mais bonita). Os dois de 1080p só valem com carregador: sem ele, o jogo abre em Desempenho e guarda a escolha.
- Quem vinha da 0.2.0 com o Desempenho gravado ficava sem o VRR. Agora ele liga sozinho.
- O programa de instalação reconhece o que já montou e o jogo que já está no cartão, e faz só o que mudou. Há uma opção para montar tudo do zero.

## 0.2.1 (31/12/2026, testada: VRR liso, uns 38 fps na bateria em 540p)
- O modo Desempenho usa a tela em 120 Hz com VRR: ela acompanha o fps do jogo, e 40 a 50 fps ficam mais lisos.
- Tela preta ao abrir: o port agora espera a tela de carregamento soltar o vídeo antes de abrir a placa. Se não soltar, insiste por até 20 segundos.

## 0.2.0 (31/12/2026, testada: em 720p, 49 fps com carregador e 34 sem)
- Cheats do port de PC no menu do jogo: – e + abre, R vai para os cheats, L volta. São 24, nos seis idiomas. Os que mudam o save pedem A duas vezes.
- Na bateria, a placa de vídeo fica na velocidade normal do portátil. Qualquer aumento, por menor que seja, faz o console cortar o processador pela metade.

## 0.1.8 (31/12/2026, testada: de 27 para 43 a 47 fps sem cabo, com o processador inteiro)
- O "modo D" virou modo docked: aumenta as frequências da placa de vídeo quando o console reconhece uma fonte externa. Liga sozinho, sem opção no menu e sem atalho.
- Um aviso curto diz quando a fonte externa entra ou sai no meio do jogo.
- Só na bateria, a placa de vídeo sobe só um pouco, até onde o processador não é cortado.
- Processador pela metade sem cabo: a memória ficava em 3200 MHz ao abrir o port, e na bateria isso basta para o console cortar o processador. Agora memória e placa de vídeo descem para as velocidades portáteis ao abrir, ao tirar a energia e ao fechar.
- Carregador de parede reconhecido: além do que o console informa, o port olha se a bateria está subindo e a velocidade real do processador.
- Tela preta ao abrir: a nova tentativa de abrir a placa de vídeo, que não funcionava desde a 0.1.4, agora acontece.
- O overlay e o diário mostram a velocidade real do processador quando ele está cortado.

## 0.1.7 (31/12/2026, testada: em 540p, perto de 60 fps com carregador e 27 sem)
- Modo D sem cabo: o port não força mais 1007 MHz. Ele sobe a placa de vídeo aos poucos e para antes de o console cortar o processador pela metade.
- Tirar o cabo no meio do jogo não derruba mais o processador: a placa desce na hora e a busca recomeça. Com o cabo de volta, ela retorna aos 1007 MHz.
- Desempenho abre em 540p sem cabo e em 720p com cabo ("Resolução sem cabo", na aba Avançado).
- Espanhol nos menus, no overlay, nos avisos e no aplicativo.

## 0.1.6 (31/12/2026, testada: 47 fps com cabo e 30 sem)
- Diário da partida: uma linha por segundo, do começo ao fim, e um resumo a cada 5 minutos. Fechar pelo HOME não perde nada.
- Aviso de queda: se a última partida não terminou bem, a próxima abertura diz o que houve e mostra um código para o celular, que leva ao GitHub. Nada é enviado sozinho.
- Menus, overlay e avisos em cinco idiomas (português, inglês, russo, chinês e francês), seguindo o idioma do console.
- Um quadro na aba Gráficos explica o que cada modo faz.
- L3 + R3 salva uma imagem direto da placa de vídeo, sem perda.
- Modo D sempre ligado, com descanso sozinho com pouca bateria ou calor. As ferramentas de teste só aparecem com o arquivo dev.txt no cartão.
- Menu inicial: chuva em gotas em vez de chiado, trovões mais presentes, vibração leve com os raios, e raios que caem no botão ao iniciar.
- Aplicativo do PC (switch2/app) para montar o jogo a partir de qualquer cópia, sem Docker no Windows e com busca de versão nova.

## 0.1.5 (31/12/2026, montada; entrou na 0.1.6)
- Menu inicial em três abas: Gráficos (modo Desempenho pronto, Modo D, overlay), Jogo e Avançado (outros modos e todos os ajustes, com rolagem por botão ou dedo).
- Desempenho é o padrão: 720p, até 60 fps, Modo D ligando sozinho, pedestres 75%, trânsito 50%.
- Overlay em três tamanhos: Simples (só fps), Médio (fps, tempo do quadro, pior quadro e tempo de jogo) e Completo.
- O overlay deixa o jogo aparecer por trás. Cronômetro da jogatina no Médio e no Completo.
- Tela preta ao iniciar: se a placa de vídeo recusar a abertura, o port fecha tudo e tenta de novo, até 6 vezes, e o log diz o motivo.
- Traz também tudo da 0.1.4, que não chegou a ser montada.

## 0.1.4 (31/12/2026, não montada: entrou na 0.1.5)
- "Modo gráfico" no menu inicial: Desempenho (720p, 60 fps), Equilibrado (1080p, 40 fps, 120 Hz com VRR), Qualidade (1080p, 30 fps).
- "Tela": 60 Hz ou 120 Hz com VRR.
- "Modo D" pode ligar sozinho. Funciona na bateria e desliga abaixo de 20% ou com o console quente.
- O log de 60 s diz quanto a bateria gastou e quanto duraria cheia.

## 0.1.3 (31/12/2026)
- "Tarefas auxiliares" no menu inicial: 4 núcleos ajudando (antes 3, número herdado do Switch 1). Também tem 3 e 5.
- "Pessoas distantes" no menu do jogo: quem está longe e calmo pensa menos vezes.
- "Manter perto do Cole" no menu do jogo: o corte de objetos pequenos não vale nos primeiros metros (menos pop-in).
- O medidor passou para a direita, fora da barra de energia ("Lado do medidor").
- "Listas de desenho" saiu do menu: fica sempre em Aproveitar.

## 0.1.2 (31/12/2026)
- A tarefa dos desenhos aproveita as listas que os outros núcleos já deixam prontas (antes eram refeitas do zero), e com elas
  o agrupamento das sombras volta a funcionar. "Listas de desenho" no menu inicial liga e desliga.
- No menu do jogo: "Sumir objetos pequenos" e "Sombra só dos maiores", que mudam na hora.
- O medidor mostra quantos desenhos cada quadro tem.

## 0.1.1 (31/12/2026)
- Modo D: segurar só L+R por 3 s deixa a placa de vídeo na velocidade do dock, no portátil e com o carregador.
- "Saída na tela" em 1080p, ampliada pelo FSR 1 (teste).
- Menu inicial com tempestade que vira vermelha, sons baixos, abas com L e R e tela de carregamento.
- O log da partida anterior não se perde mais ao voltar ao menu inicial.

## 0.1.0 (31/12/2026)
- Primeiro grande avanço: acima de 30 fps nos trilhos com sombras completas, a 540p (medido na 0.0.19).
- "Voltar ao menu inicial" no menu do jogo: reabre o port no menu, sem passar pelo hbmenu.
- Toque na tela no menu inicial.
- "2 núcleos" e as funções refeitas (todas) agora vêm ligados de fábrica.
- A montagem normal já usa o treino: não é preciso treinar de novo a cada versão.

## 0.0.19 (31/12/2026)
- O medidor e o menu do jogo voltam a aparecer: as letras novas passavam do espaço reservado (25 mil de 16 mil).
- Letras simples de reserva, se o desenho novo for recusado.
- Montagem otimizada com o treino da 0.0.18.
- As opções "conferir" das funções refeitas saíram do menu: faziam cada conta duas vezes.

## 0.0.18 (31/12/2026)
- Menu inicial desenhado, com abas, e menu do jogo redesenhado, com acentos.
- Medidor com uma barra por núcleo, GPU e RAM, e o que está segurando o fps no momento.
- Botões do Switch 2 nos avisos do jogo e ícone novo no hbmenu.
- O nível de teste da "Tarefa dos desenhos" saiu: deixava o jogo a 11,7 fps.
- Versão de treino (SWITCH2_PGO), para a montagem otimizada.

## 0.0.17 (31/12/2026)
- "Tarefa dos desenhos" no menu inicial: parte do preparo da imagem passa para outro núcleo. Dois níveis, desligada de fábrica.
- Iluminação por blocos, reaproveitamento das sombras e tempo da GPU no medidor funcionam junto com ela.
- O log de 60 s registra quais partes do jogo chamaram o quê na tarefa principal.

## 0.0.16 (30/12/2026)
- Funções refeitas da tarefa principal, do port de PC v0.7.0: 167, em dois níveis (Seguras e Todas), desligadas de fábrica.
- Corte de triângulos no menu inicial, desligado: conserta o rosto do Cole ao longe.
- 540p no menu inicial.
- Número da versão no menu inicial, no menu do jogo, no hbmenu e nos logs.

## Antes da numeração (30/12/2026)
- Junção com o checkpoint 286 do Switch 1, menu inicial e menu gráfico em português, medidor, pular cutscenes, vibração.
- Cutscenes a 30 fps.
- Log de 60 segundos com aviso na tela.
- SAIR DO JOGO volta ao hbmenu, e o hbmenu abre de novo sem reiniciar o console.
