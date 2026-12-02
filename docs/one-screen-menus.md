# Menus One Screen no PS Vita

No menu do port, abra **L + R + Select → One screen** e selecione **SIMPLE** ou **DETAIL**. Os dois modos usam a mesma composição para as telas descritas aqui. **OFF** usa o layout configurado no port.

## Abertura e menu inicial

- As marcas da abertura de Days aparecem no centro, uma por vez. A transição para o título segue o estado e o tempo da abertura do jogo.
- A tela de título do DS não aparece mais. Logo após as marcas, o menu inicial do Vita entra com o fade do próprio jogo (do branco para o menu). Estados do título sem menu legível mostram só o fundo e a logo. Filmes e cenas que o título abre continuam com a própria imagem.
- O menu inicial combina o fundo existente de Days com a logo da bolha usada no LiveArea e as barras e o cursor de Re:coded Vita.
- A seleção, as opções disponíveis, as transições e o áudio seguem o jogo. **Theater Mode** e **Continue** aparecem quando o estado do jogo permite. O submenu de **Mission Mode** oferece **Solo**.

## Filme de abertura e Theater Mode

- O filme de abertura usa a cena One Screen: a tela de cima sozinha ocupa o display, sem a tela de baixo. Isso vale para a abertura depois do New Game (cena 11) e para o filme que o título toca quando fica parado. O jogo põe o motor A na tela de baixo durante o filme, e o port não depende mais dessa posição para entrar na cena.
- **Theater Mode** usa o layout de duas telas configurado pelo jogador (`layout`), tanto na lista quanto nos filmes, inclusive a abertura tocada por ele. O fundo do título e o layout antigo de menus não aparecem mais ali.

## New Game

- **New Game** abre a escolha de dificuldade numa página própria, no mesmo estilo de Save e Load. As três dificuldades ficam à esquerda como cartões, com marcadores de nível. A selecionada fica em vermelho e dourado.
- À direita aparecem o nome e a descrição da dificuldade selecionada e, em vermelho, o aviso de que ela não pode ser trocada depois. O cabeçalho mostra a instrução do jogo ("Select a difficulty." ou "Review your choice.").
- Ao confirmar, os outros cartões escurecem e o rodapé mostra a pergunta do jogo com **Yes** e **No**, escolhidos com Esquerda/Direita. **Cancelar** volta à lista. Na lista, **Cancelar** volta ao menu do título.
- Todos os textos são os do próprio jogo (`UI/newgame/ngm_*.s`), no idioma da ROM. O jogo continua controlando a seleção, os sons, os fades e o início da partida. A página continua na tela durante o fade que inicia o jogo.

## Menu de História e modo Missão

- Os dois menus usam a mesma composição em preto e vermelho. As opções ficam à esquerda, o modelo 3D do personagem no centro e o retrato e os atributos à direita. Os rótulos dos atributos são vermelhos e os valores, dourados.
- Em História, o rótulo **DAY** e o número têm espaços próprios para evitar sobreposição. Quando o jogo fornece as contagens de tokens, o menu usa o emblema de prova e a coroa extraídos dos recursos de Days.
- O rodapé mostra Munny, Heart Points e a ajuda da opção selecionada. Use o direcional ou o analógico para navegar. O jogo controla a seleção, os cliques e a música.

## Panels

- O quadro de **Status** do menu é reaproveitado ao lado de **Abilities**. A grade de equipamentos, os painéis, as categorias e o inventário do jogo ficam à direita.
- Pressione **Triângulo** (botão mapeado para **X** do DS) para trocar os quadros de posição e ampliar **Abilities**. O cursor do jogo passa para a lista. Use **Cima/Baixo** para rolar. **Triângulo** ou **Cancelar** devolve o foco aos equipamentos.
- Com a lista em foco, a descrição da habilidade selecionada aparece num quadro logo abaixo da coluna. O texto é o mesmo que o jogo desenha para a habilidade, com quebra de linha refeita para a largura do Vita.
- Os ícones de botão do texto do jogo (A, B, X e Y) aparecem como ícones, no estilo da fonte do jogo. Com `button_icons = 1`, aparece o símbolo do botão do Vita que aciona aquele botão (Cruz, Círculo, Triângulo ou Quadrado), com A e B trocados quando `confirm_cross` está ativo, como a fonte do jogo faz nos menus. Com `button_icons = 0`, aparecem as letras do DS. O mesmo vale para os textos de ajuda do menu, para as mensagens de Save e Load e para as dicas de rodapé do port (OK, Abilities/Status, Save/Load, Cancelar e Apagar). Uma dica cujo botão do Vita não é um botão de face (L, R, START, SELECT) mostra o nome do botão.
- A lista aceita toque. Tocar numa habilidade dá foco à lista e seleciona a linha. Com a lista em foco, arraste o dedo pelas linhas para mudar a seleção, ou acima e abaixo delas para continuar rolando. O jogo move o próprio cursor, como faria com Cima/Baixo.
- A área da grade aceita toque quando o jogo a coloca na tela tátil do DS. O port seleciona a imagem do motor gráfico A pela posição que o jogo dá a ele naquele momento e converte o toque do Vita para as coordenadas da grade original.

## Save e Load

- **Save** abre no menu do jogo. **Load** abre pelo **Continue** no título. Cada tela mostra os três slots originais de uma vez.
- O slot selecionado fica em vermelho. Slots preenchidos mostram dia, nível, dificuldade, Munny e tempo de jogo, com retrato e coroa conforme os dados disponíveis. Slots vazios e dados corrompidos têm mensagens próprias.
- O jogo continua responsável por gravar, sobrescrever, carregar e apagar os dados, incluindo as confirmações. Em **Load**, o botão mapeado para **X** do DS abre a confirmação de exclusão quando o slot contém dados. A opção nativa de convidado, quando disponível, aparece fora da lista de três slots.

## Código e recursos

| Parte | Onde fica |
| --- | --- |
| New Game (dificuldade e confirmação) | [camp_state.c](../platform/hw/camp_state.c) lê o subcenário do título (`data_ov000_0205ac28`: modo em `+0x4bc4`, dificuldade em `+0x20`, Sim/Não em `+0x24`, textos em `+0x4bb8`) enquanto o título está em `Ov000_WaitSubMenuResult`. [camp.c](../platform/core/camp.c) desenha a página (`camp_draw_newgame`). |
| Filme de abertura e Theater Mode | [title.c](../platform/hw/title.c) identifica o Theater (`Ov000_FinishMoviePlayback`) e a abertura (overlay 12 fora do Theater). [game.c](../platform/hw/game.c) põe a abertura na cena One Screen só com a tela de cima e deixa o Theater no layout do jogador. |
| Abertura e opções do título | [title.c](../platform/hw/title.c) lê o estado do título no overlay 0. [video.c](../platform/core/video.c) compõe a imagem e o menu. |
| Menus, status, habilidades e slots | [camp_state.c](../platform/hw/camp_state.c) lê o estado do jogo nos overlays 25 (História), 8 (Missão) e 0 (Load). [camp.c](../platform/core/camp.c) desenha a interface compartilhada. |
| Retratos e ícones de tokens | [camp_portrait.c](../platform/hw/camp_portrait.c) lê os recursos da ROM de Days. |
| Ativação e toque de Panels | [game.c](../platform/hw/game.c) decide quando usar a composição. [video.c](../platform/core/video.c) escolhe a imagem da grade e mapeia o toque. |
| Descrição e toque da lista de habilidades | [camp_state.c](../platform/hw/camp_state.c) envolve `ScrollMenuMoveTo` (lê a descrição que o jogo desenha no campo 0) e `TickMenuScrollInput` (aplica a linha tocada no quadro do jogo). [camp.c](../platform/core/camp.c) desenha o quadro e faz o hit-test. |

Na compilação, [configure_vita.py](../configure_vita.py) inclui, se presentes, `assets/titlescreen/bg.png` e `art_src/startup.png`. [recoded_title_marker.py](../tools/recoded_title_marker.py) extrai o cursor do `../coded.nds` local quando disponível. Esse arquivo é usado na compilação. No Vita, o port usa o cursor já empacotado. Se o VPK vier sem fundo, o port procura `ux0:data/khdays/menu_bg.png` ou `menu_bg.jpg`.

## Verificação da correção de Panels

O log do Vita, lido por FTP, registrou **SIMPLE** ativo e a fonte do menu carregada na sessão em que o usuário viu o layout antigo em Panels. A inicialização da grade move o motor A para a tela inferior do DS. A condição anterior de ativação exigia que esse motor estivesse na superior. A correção aceita as duas posições e usa a imagem correspondente.

A compilação do VPK e os testes locais de ativação, toque, foco e rolagem de Panels e de leitura dos slots passaram. A exibição da correção no Vita físico ainda precisa ser confirmada. Para acompanhar a ativação no console, procure `Panels state:` e `video: Panels One Screen` em `ux0:data/khdays/log.txt`.

## Botões X e Y do DS

Os botões **X** e **Y** do DS chegam ao jogo pela palavra do ARM7 em `0x027fffa8`, bits 10 e 11, ativos em nível baixo. Uma versão intermediária limpava os bits 0 e 1 dessa palavra, e o jogo nunca via **X** nem **Y**. Por isso o foco do cursor em **Abilities** e a exclusão de saves em **Load** não funcionavam. [game.c](../platform/hw/game.c) agora limpa os bits corretos.

## Link

O link define `__sce_headroom=0x1000`, que o script padrão do VitaSDK reserva depois do segmento de código. Sem essa folga, o `vita-elf-create` falha quando o código termina a menos de ~3,8 KB de um limite de página.
