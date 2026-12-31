/* The menus' language and every text in it (hz_lang.h). The letters of both tables are what switch/tools/menu_font.py puts in the
 * fonts: after a change here, run it. switch/tests/test_menu_lang.py checks that nothing is missing or too wide. */
#include <hz_lang.h>
#include <hz_menu.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hz_menu_cells.inc"

typedef struct { const char *text[HZ_LANGS]; } line;   /* Portuguese (the key), English, Russian, Chinese, French */

/* In the game: the settings menu, the overlay, the save list, the notes at the bottom. A line there has 45 cells, a Chinese
 * character is two. (Both menus may use it.) */
static const line s_game[] = {
    {{"AJUSTES", "SETTINGS", "НАСТРОЙКИ", "设置", "RÉGLAGES"}},
    {{"versão", "version", "версия", "版本", "version"}},
    {{"QUALIDADE", "QUALITY", "КАЧЕСТВО", "画质", "QUALITÉ"}},
    {{"Resolução interna *", "Internal resolution *", "Внутреннее разрешение *", "内部分辨率 *", "Résolution interne *"}},
    {{"* 1.0=720p 1.5=1080p. Salve e reabra o jogo", "* 1.0=720p 1.5=1080p. Save, then restart", "* 1.0=720p 1.5=1080p. Нужен перезапуск игры",
      "* 1.0=720p 1.5=1080p，保存后重启游戏", "* 1.0=720p 1.5=1080p. Sauvez et relancez"}},
    {{"Antisserrilhamento", "Anti-aliasing", "Сглаживание", "抗锯齿", "Anticrénelage"}},
    {{"SMAA é melhor e mais pesado que FXAA", "SMAA looks better and costs more than FXAA", "SMAA лучше, но тяжелее, чем FXAA", "SMAA 比 FXAA 更好，也更吃性能",
      "SMAA : plus beau et plus lourd que FXAA"}},
    {{"Filtro de texturas", "Texture filtering", "Фильтрация текстур", "纹理过滤", "Filtrage des textures"}},
    {{"Nitidez do chão e das ruas ao longe", "Sharper ground and streets far away", "Чёткость земли и улиц вдали", "让远处的地面和街道更清晰", "Sol et rues plus nets au loin"}},
    {{"Nitidez", "Sharpening", "Резкость", "锐化", "Netteté"}},
    {{"Realça os contornos", "Makes edges stand out", "Подчёркивает контуры", "突出物体的轮廓", "Accentue les contours"}},
    {{"MUNDO", "WORLD", "МИР", "世界", "MONDE"}},
    {{"Redução de detalhes", "Detail reduction", "Упрощение деталей", "细节削减", "Réduction des détails"}},
    {{"Nenhuma", "None", "Нет", "无", "Aucune"}},
    {{"Maior = mais fps e objetos mais simples", "Higher = more fps, simpler objects", "Больше = выше fps, проще объекты", "越高帧数越多，物体越简单",
      "Plus haut = plus de fps, objets simplifiés"}},
    {{"Distância de detalhe", "Detail distance", "Дальность детализации", "细节距离", "Distance des détails"}},
    {{"Total", "Full", "Полная", "完整", "Totale"}},
    {{"Menor = objetos simplificam mais perto", "Lower = objects get simpler closer to you", "Меньше = объекты упрощаются ближе", "越低，近处的物体也会简化",
      "Plus bas = objets simplifiés plus près"}},
    {{"Sumir objetos pequenos", "Hide small objects", "Скрывать мелкие объекты", "隐藏小物体", "Masquer les petits objets"}},
    {{"Maior = o que é pequeno e longe some antes", "Higher = small, distant things vanish sooner", "Больше = мелочь вдали исчезает раньше",
      "越高，远处的小物体越早消失", "Plus haut = le petit au loin disparaît tôt"}},
    {{"Manter perto do Cole", "Keep near Cole", "Не скрывать рядом с Коулом", "保留科尔附近", "Garder près de Cole"}},
    {{"Maior = menos coisas surgindo do nada", "Higher = fewer things popping up", "Больше = меньше внезапных появлений", "越高，突然冒出的物体越少",
      "Plus haut = moins d'objets qui surgissent"}},
    {{"Pessoas distantes", "Distant people", "Люди вдали", "远处的行人", "Passants éloignés"}},
    {{"Quem está longe e calmo pensa menos (CPU)", "Calm people far away think less often (CPU)", "Спокойные люди вдали думают реже (CPU)",
      "远处平静的行人思考更少（CPU）", "Au loin, les passants calmes pensent moins"}},
    {{"Redução automática até", "Auto reduction up to", "Автоупрощение до", "自动削减上限", "Réduction auto jusqu'à"}},
    {{"Só reduz enquanto o fps estiver baixo", "Only reduces while the fps is low", "Работает, только пока fps низкий", "只在帧数低时削减", "Ne réduit que si les fps sont bas"}},
    {{"Reduzir abaixo de", "Reduce below", "Упрощать ниже", "低于此值时削减", "Réduire sous"}},
    {{"Usado pela redução automática", "Used by the auto reduction", "Для автоупрощения", "用于自动削减", "Utilisé par la réduction auto"}},
    {{"Corte de triângulos", "Triangle trimming", "Отсечение треугольников", "三角形裁剪", "Tri des triangles"}},
    {{"Ligado quebra o rosto do Cole ao longe", "When on, Cole's face breaks from afar", "Если включить, портит лицо Коула вдали", "开启后，远看时科尔的脸会破损",
      "Activé, il abîme le visage de Cole au loin"}},
    {{"LUZ E EFEITOS", "LIGHT AND EFFECTS", "СВЕТ И ЭФФЕКТЫ", "光照与特效", "LUMIÈRE ET EFFETS"}},
    {{"Sombras do sol", "Sun shadows", "Тени от солнца", "阳光阴影", "Ombres du soleil"}},
    {{"Completas", "Full", "Полные", "完整", "Complètes"}},
    {{"Níveis de sombra; completas custa fps", "Shadow levels; full costs fps", "Уровни теней; полные снижают fps", "阴影级别；完整会降低帧数",
      "Niveaux d'ombre ; complètes coûte des fps"}},
    {{"Sombra só dos maiores", "Large shadows only", "Тени только крупных", "仅大物体有阴影", "Ombres des grands objets"}},
    {{"Todos", "All", "Все", "全部", "Tous"}},
    {{"Só faz efeito acima do Sumir objetos pequenos", "Works only above Hide small objects", "Действует выше порога скрытия мелочи", "需高于“隐藏小物体”的值才有效",
      "N'agit qu'au-dessus de Masquer les petits"}},
    {{"Sombras suaves", "Soft shadows", "Мягкие тени", "柔和阴影", "Ombres douces"}},
    {{"Desligadas", "Off", "Выкл.", "关闭", "Désactivées"}},
    {{"Borda da sombra menos serrilhada (GPU)", "Smoother shadow edges (GPU)", "Края теней ровнее (GPU)", "阴影边缘更平滑（GPU）", "Bords des ombres plus lisses (GPU)"}},
    {{"Oclusão de ambiente", "Ambient occlusion", "Фоновое затенение", "环境光遮蔽", "Occlusion ambiante"}},
    {{"PS3", "PS3", "PS3", "PS3", "PS3"}},
    {{"Sombra de contato: rosto, cantos (GPU)", "Contact shadows: faces, corners (GPU)", "Контактные тени: лица, углы (GPU)", "接触阴影：脸部、角落（GPU）",
      "Ombres de contact : visages, coins (GPU)"}},
    {{"Força da oclusão", "Occlusion strength", "Сила затенения", "遮蔽强度", "Force de l'occlusion"}},
    {{"100 é o original; mais deixa mais escuro", "100 is the original; higher is darker", "100 = как в оригинале; больше = темнее", "100 为原版，越高越暗",
      "100 = original ; plus haut = plus sombre"}},
    {{"Luzes sem faixas", "No light banding", "Свет без полос", "消除光带", "Lumières sans bandes"}},
    {{"Ligado", "On", "Вкл.", "开启", "Activé"}},
    {{"Desligado", "Off", "Выкл.", "关闭", "Désactivé"}},
    {{"Desligada", "Off", "Выкл.", "关闭", "Désactivée"}},
    {{"Degradê mais liso à noite", "Smoother gradients at night", "Плавные переходы ночью", "夜晚的渐变更平滑", "Dégradés plus lisses la nuit"}},
    {{"Tom das sombras", "Shadow tone", "Тон теней", "暗部色调", "Ton des ombres"}},
    {{"Negativo escurece as sombras", "Negative darkens the shadows", "Минус затемняет тени", "负值让暗部更暗", "Négatif : ombres plus sombres"}},
    {{"Tom dos meios", "Midtones", "Средние тона", "中间调", "Tons moyens"}},
    {{"Negativo escurece", "Negative darkens", "Минус затемняет", "负值变暗", "Négatif : plus sombre"}},
    {{"Tom das luzes", "Highlights", "Светлые тона", "亮部色调", "Hautes lumières"}},
    {{"Positivo clareia", "Positive brightens", "Плюс осветляет", "正值变亮", "Positif : plus clair"}},
    {{"Contraste local", "Local contrast", "Локальный контраст", "局部对比度", "Contraste local"}},
    {{"Realça volume e textura", "Brings out volume and texture", "Подчёркивает объём и фактуру", "增强立体感和纹理", "Fait ressortir volume et texture"}},
    {{"DESEMPENHO", "PERFORMANCE", "ПРОИЗВОДИТЕЛЬНОСТЬ", "性能", "PERFORMANCES"}},
    {{"Limite de fps", "Fps limit", "Лимит fps", "帧数上限", "Limite de fps"}},
    {{"Sem limite", "No limit", "Без лимита", "无上限", "Sans limite"}},
    {{"Sem limite mostra o fps real", "No limit shows the real fps", "Без лимита виден реальный fps", "无上限时可看到真实帧数", "Sans limite, on voit les vrais fps"}},
    {{"Overlay", "Overlay", "Оверлей", "性能显示", "Overlay"}},
    {{"Simples", "Simple", "Простой", "简单", "Simple"}},
    {{"Médio", "Medium", "Средний", "中等", "Moyen"}},
    {{"Completo", "Full", "Полный", "完整", "Complet"}},
    {{"Médio: fps, tempo do quadro e de jogo", "Medium: fps, frame time and play time", "Средний: fps, время кадра и игры", "中等：帧数、帧时间和游玩时间",
      "Moyen : fps, temps d'image et de jeu"}},
    {{"Lado do overlay", "Overlay side", "Сторона оверлея", "显示位置", "Côté de l'overlay"}},
    {{"Direita", "Right", "Справа", "右侧", "Droite"}},
    {{"Esquerda", "Left", "Слева", "左侧", "Gauche"}},
    {{"À esquerda ele cobre a barra de energia", "On the left it covers the energy bar", "Слева закрывает шкалу энергии", "放在左侧会遮住能量条", "À gauche, il cache la barre d'énergie"}},
    {{"Conferir geometria a cada", "Check geometry every", "Проверка геометрии", "几何检查间隔", "Vérifier géométrie tous les"}},
    {{"Conferir texturas a cada", "Check textures every", "Проверка текстур", "纹理检查间隔", "Vérifier textures tous les"}},
    {{"Mais quadros = menos CPU", "More frames = less CPU", "Больше кадров = меньше CPU", "帧数越大，越省 CPU", "Plus d'images = moins de CPU"}},
    {{"Sempre", "Always", "Всегда", "始终", "Toujours"}},
    {{"Leve", "Light", "Слабо", "弱", "Léger"}},
    {{"Forte", "Strong", "Сильно", "强", "Fort"}},
    {{" quadros", " frames", " кадр.", " 帧", " images"}},
    {{" m", " m", " м", " 米", " m"}},
    {{" fps", " fps", " fps", " fps", " fps"}},
    {{"AÇÕES", "ACTIONS", "ДЕЙСТВИЯ", "操作", "ACTIONS"}},
    {{"Salvar estes ajustes", "Save these settings", "Сохранить настройки", "保存这些设置", "Enregistrer ces réglages"}},
    {{"Valem também na próxima vez", "Kept for next time too", "Будут действовать и в следующий раз", "下次启动时也有效", "Gardés pour la prochaine fois"}},
    {{"Desfazer tudo", "Undo all", "Отменить всё", "全部撤销", "Tout annuler"}},
    {{"Volta ao que era quando o jogo abriu", "Back to how it was when the game opened", "Вернуть, как было при запуске", "恢复到游戏启动时的设置", "Revient à l'état du lancement"}},
    {{"Fechar", "Close", "Закрыть", "关闭菜单", "Fermer"}},
    {{"Ou aperte B", "Or press B", "Или нажмите B", "或按 B", "Ou appuyez sur B"}},
    {{"Voltar ao menu inicial", "Back to the start menu", "В начальное меню", "返回启动菜单", "Retour au menu de départ"}},
    {{"Reabre o jogo no menu. Salve a partida antes", "Reopens at the start menu. Save first", "Откроет начальное меню. Сперва сохранитесь", "重新打开启动菜单，请先存档",
      "Rouvre ce menu. Sauvegardez avant"}},
    {{"Sair do jogo", "Quit the game", "Выйти из игры", "退出游戏", "Quitter le jeu"}},
    {{"Volta para o hbmenu. Salve a partida antes", "Back to hbmenu. Save first", "Выход в hbmenu. Сперва сохранитесь", "返回 hbmenu，请先存档", "Retour à hbmenu. Sauvegardez avant"}},
    {{"Gravar log de 60 s", "Record a 60 s log", "Записать лог 60 с", "录制 60 秒日志", "Enregistrer un log de 60 s"}},
    {{"Desempenho detalhado e onde o tempo vai", "Detailed performance, and where time goes",
      "Подробно: куда уходит время", "详细性能与耗时分布",
      "Performances détaillées, où va le temps"}},
    {{"Tirar print", "Take a screenshot", "Сделать снимок", "截图", "Capture d'écran"}},
    {{"Ou, jogando, aperte L3 e R3 juntos", "Or press L3 and R3 together in the game",
      "Или нажмите L3 и R3 вместе в игре", "或在游戏中同时按下 L3 和 R3",
      "Ou, en jeu, appuyez sur L3 et R3 ensemble"}},
    {{"PRINT SALVO", "SCREENSHOT SAVED", "СНИМОК СОХРАНЁН", "截图已保存", "CAPTURE ENREGISTRÉE"}},
    {{"NÃO CONSEGUI SALVAR O PRINT", "SCREENSHOT NOT SAVED", "СНИМОК НЕ СОХРАНЁН", "截图保存失败", "CAPTURE NON ENREGISTRÉE"}},
    {{"Modo D: placa de vídeo do dock", "D mode: dock GPU speed", "Режим D: GPU как в доке", "D 模式：底座 GPU 频率", "Mode D : GPU du dock"}},
    {{"Ou segure só L+R por 3 s. Gasta mais bateria", "Or hold only L+R for 3 s. Uses more battery", "Или держите L+R 3 с. Батарея тратится быстрее", "或只按住 L+R 3 秒，更耗电",
      "Ou maintenez L+R 3 s. Batterie moins durable"}},
    {{"Não consegui salvar", "Could not save", "Не удалось сохранить", "无法保存", "Échec de l'enregistrement"}},
    {{"Salvo", "Saved", "Сохранено", "已保存", "Enregistré"}},
    {{"Tudo como no início", "Everything as at the start", "Всё как при запуске", "已恢复初始设置", "Tout comme au lancement"}},
    {{"Já estou gravando um log", "A log is already being recorded", "Лог уже записывается", "正在录制日志", "Un log est déjà en cours"}},
    {{"Aperte A de novo para reabrir no menu inicial", "Press A again to reopen the start menu", "Нажмите A ещё раз: начальное меню", "再按一次 A 打开启动菜单",
      "Encore A pour rouvrir le menu de départ"}},
    {{"Voltando ao menu inicial...", "Going back to the start menu...", "Возврат в начальное меню...", "正在返回启动菜单...", "Retour au menu de départ..."}},
    {{"Aberto deste jeito, não dá para voltar", "Opened this way, it cannot go back", "При таком запуске вернуться нельзя", "以此方式启动时无法返回", "Lancé ainsi, retour impossible"}},
    {{"Fechando...", "Closing...", "Закрытие...", "正在关闭...", "Fermeture..."}},
    {{"Aperte A de novo para voltar ao hbmenu", "Press A again to go back to hbmenu", "Нажмите A ещё раз: выход в hbmenu", "再按一次 A 返回 hbmenu", "Encore A pour retourner à hbmenu"}},
    {{"Cima/Baixo: pouco  Esq/Dir: muito  A: pronto", "Up/Down: little  Left/Right: big  A: done", "↑↓: понемногу  ←→: крупно  A: готово", "上下：微调  左右：大幅  A：完成",
      "Haut/Bas : un peu  G/D : beaucoup  A : ok"}},
    {{"Cima/Baixo: mover  Esq/Dir: mudar  B: fechar", "Up/Down: move  Left/Right: change  B: close", "↑↓: выбор  ←→: изменить  B: закрыть", "上下：选择  左右：更改  B：关闭",
      "Haut/Bas : choisir  G/D : changer  B : fermer"}},
    {{"Segure + para pular", "Hold + to skip", "Держите +: пропуск", "按住 + 跳过", "Maintenez + : passer"}},

    /* the save list */
    {{"SALVAR JOGO", "SAVE GAME", "СОХРАНИТЬ ИГРУ", "保存游戏", "SAUVEGARDER"}},
    {{"CARREGAR JOGO", "LOAD GAME", "ЗАГРУЗИТЬ ИГРУ", "读取游戏", "CHARGER UNE PARTIE"}},
    {{"Substituir este save?", "Replace this save?", "Заменить это сохранение?", "覆盖此存档？", "Remplacer cette sauvegarde ?"}},
    {{"Não", "No", "Нет", "否", "Non"}},
    {{"Sim, substituir", "Yes, replace it", "Да, заменить", "是，覆盖", "Oui, la remplacer"}},
    {{"Nenhum save encontrado", "No saves found", "Сохранений нет", "没有找到存档", "Aucune sauvegarde"}},
    {{"+ Novo save", "+ New save", "+ Новое сохранение", "+ 新存档", "+ Nouvelle sauvegarde"}},
    {{"Automático ", "Auto ", "Авто ", "自动 ", "Auto "}},
    {{"%d de %d", "%d of %d", "%d из %d", "%d / %d", "%d sur %d"}},
    {{"Cima/Baixo: escolher  A: confirmar  B: voltar", "Up/Down: choose  A: confirm  B: back", "↑↓: выбор  A: подтвердить  B: назад", "上下：选择  A：确认  B：返回",
      "Haut/Bas : choisir  A : valider  B : retour"}},
    {{"%d/%m/%Y %H:%M", "%Y-%m-%d %H:%M", "%d.%m.%Y %H:%M", "%Y-%m-%d %H:%M", "%d/%m/%Y %H:%M"}},

    /* the overlay: 27 cells, the names before a bar 9 */
    {{"méd", "avg", "ср.", "平均", "moy"}},
    {{"Núcleo %d", "Core %d", "Ядро %d", "核心 %d", "Cœur %d"}},
    {{"PIOR", "WORST", "ХУДШИЙ", "最慢", "PIRE"}},
    {{"JOGANDO", "PLAYING", "В ИГРЕ", "已玩", "EN JEU"}},
    {{"%u desenhos", "%u draws", "%u отрисовок", "%u 次绘制", "%u tracés"}},
    {{"RECUSADO", "REFUSED", "ОТКАЗ", "被拒绝", "REFUSÉ"}},
    {{"SEM GARGALO", "NO BOTTLENECK", "ЗАПАС ЕСТЬ", "没有瓶颈", "PAS DE GOULOT"}},
    {{"CPU GARGALANDO", "CPU BOTTLENECK", "УПОР В CPU", "CPU 瓶颈", "CPU SATURÉ"}},
    {{"GPU GARGALANDO", "GPU BOTTLENECK", "УПОР В GPU", "GPU 瓶颈", "GPU SATURÉ"}},
    {{"TAREFA PRINCIPAL", "MAIN TASK", "ГЛАВНЫЙ ПОТОК", "主线程", "TÂCHE PRINCIPALE"}},
    {{"TAREFA DOS DESENHOS", "DRAWING TASK", "ПОТОК ОТРИСОВКИ", "绘制线程", "TÂCHE D'AFFICHAGE"}},
    {{"TAREFA DO VULKAN", "VULKAN TASK", "ПОТОК VULKAN", "VULKAN 线程", "TÂCHE VULKAN"}},
    {{"GPU", "GPU", "GPU", "GPU", "GPU"}},
    {{"LIMITE DE FPS", "FPS LIMIT", "ЛИМИТ FPS", "帧数上限", "LIMITE DE FPS"}},

    /* the notes at the bottom: 39 cells */
    {{"MODO D: O CONSOLE RECUSOU", "D MODE: THE CONSOLE REFUSED", "РЕЖИМ D: КОНСОЛЬ ОТКАЗАЛА", "D 模式：被主机拒绝", "MODE D : REFUSÉ PAR LA CONSOLE"}},
    {{"MODO D DESLIGADO: BATERIA BAIXA", "D MODE OFF: LOW BATTERY", "РЕЖИМ D ВЫКЛ.: МАЛО ЗАРЯДА", "D 模式已关闭：电量低", "MODE D COUPÉ : BATTERIE FAIBLE"}},
    {{"MODO D DESLIGADO: CONSOLE QUENTE", "D MODE OFF: CONSOLE HOT", "РЕЖИМ D ВЫКЛ.: КОНСОЛЬ ГОРЯЧАЯ", "D 模式已关闭：主机过热", "MODE D COUPÉ : CONSOLE CHAUDE"}},
    {{"BATERIA BAIXA: DESEMPENHO REDUZIDO", "LOW BATTERY: REDUCED PERFORMANCE", "МАЛО ЗАРЯДА: СКОРОСТЬ СНИЖЕНА", "电量低：性能已降低", "BATTERIE FAIBLE : PERFORMANCES RÉDUITES"}},
    {{"CONSOLE QUENTE: DESEMPENHO REDUZIDO", "CONSOLE HOT: REDUCED PERFORMANCE", "КОНСОЛЬ ГОРЯЧАЯ: СКОРОСТЬ СНИЖЕНА", "主机过热：性能已降低", "CONSOLE CHAUDE : PERFORMANCES RÉDUITES"}},
    {{"MODO D: JÁ ESTÁ NO DOCK", "D MODE: ALREADY IN THE DOCK", "РЕЖИМ D: УЖЕ В ДОКЕ", "D 模式：已在底座上", "MODE D : DÉJÀ SUR LE DOCK"}},
    {{"MODO D LIGADO: GPU %u, CPU %u MHZ", "D MODE ON: GPU %u, CPU %u MHZ", "РЕЖИМ D ВКЛ.: GPU %u, CPU %u МГЦ", "D 模式已开启：GPU %u，CPU %u MHZ", "MODE D ACTIVÉ : GPU %u, CPU %u MHZ"}},
    {{"MODO D DESLIGADO", "D MODE OFF", "РЕЖИМ D ВЫКЛЮЧЕН", "D 模式已关闭", "MODE D DÉSACTIVÉ"}},
    {{"MODO D: LIGANDO...", "D MODE: TURNING ON...", "РЕЖИМ D: ВКЛЮЧЕНИЕ...", "D 模式：正在开启...", "MODE D : ACTIVATION..."}},
    {{"MODO D: DESLIGANDO...", "D MODE: TURNING OFF...", "РЕЖИМ D: ВЫКЛЮЧЕНИЕ...", "D 模式：正在关闭...", "MODE D : ARRÊT..."}},
    {{"LOG 1/2: GRAVANDO, FALTAM %2d S", "LOG 1/2: RECORDING, %2d S LEFT", "ЛОГ 1/2: ЗАПИСЬ, ОСТАЛОСЬ %2d С", "日志 1/2：录制中，还剩 %2d 秒", "LOG 1/2 : ENREGISTREMENT, RESTE %2d S"}},
    {{"LOG 2/2: ANALISANDO, FALTAM %2d S", "LOG 2/2: ANALYSING, %2d S LEFT", "ЛОГ 2/2: АНАЛИЗ, ОСТАЛОСЬ %2d С", "日志 2/2：分析中，还剩 %2d 秒", "LOG 2/2 : ANALYSE, RESTE %2d S"}},
    {{"LOG PRONTO! JÁ PODE PARAR", "LOG DONE! YOU CAN STOP NOW", "ЛОГ ГОТОВ! МОЖНО ОСТАНОВИТЬСЯ", "日志完成！可以停止了", "LOG PRÊT ! VOUS POUVEZ ARRÊTER"}},
    {{"LOG: NÃO CONSEGUI GRAVAR", "LOG: COULD NOT WRITE IT", "ЛОГ: НЕ УДАЛОСЬ ЗАПИСАТЬ", "日志：无法写入", "LOG : ÉCHEC DE L'ÉCRITURE"}},
    {{"LOG: VAI COMEÇAR", "LOG: ABOUT TO START", "ЛОГ: СЕЙЧАС НАЧНЁТСЯ", "日志：即将开始", "LOG : ÇA VA COMMENCER"}},
    {{"LOG: SALVANDO...", "LOG: SAVING...", "ЛОГ: СОХРАНЕНИЕ...", "日志：正在保存...", "LOG : ENREGISTREMENT..."}},
};

/* The start menu only. */
static const line s_start[] = {
    {{"GRÁFICOS", "GRAPHICS", "ГРАФИКА", "图形", "GRAPHISMES"}},
    {{"JOGO", "GAME", "ИГРА", "游戏", "JEU"}},
    {{"AVANÇADO", "ADVANCED", "ПОДРОБНО", "高级", "AVANCÉ"}},
    {{"INICIAR O JOGO", "START THE GAME", "НАЧАТЬ ИГРУ", "开始游戏", "LANCER LE JEU"}},
    {{"Restaurar o padrão", "Restore defaults", "Сбросить всё", "恢复默认", "Valeurs par défaut"}},
    {{"Sair para o hbmenu", "Exit to hbmenu", "Выйти в hbmenu", "退出到 hbmenu", "Quitter vers hbmenu"}},
    {{"começa sozinho em %d s", "starts by itself in %d s", "запуск через %d с", "%d 秒后自动开始", "démarre seul dans %d s"}},
    {{"Toque ou aperte um botão para ficar aqui", "Touch or press a button to stay here", "Нажмите что-нибудь, чтобы остаться", "触摸或按任意键留在这里", "Touchez ou appuyez pour rester ici"}},
    {{"Escolher", "Choose", "Выбор", "选择", "Choisir"}},
    {{"Mudar", "Change", "Изменить", "更改", "Changer"}},
    {{"Confirmar", "Confirm", "ОК", "确认", "Valider"}},
    {{"Abas", "Tabs", "Разделы", "切换页", "Onglets"}},
    {{"Iniciar", "Start", "Начать", "开始", "Lancer"}},
    {{"CARREGANDO", "LOADING", "ЗАГРУЗКА", "加载中", "CHARGEMENT"}},
    {{"Abre o jogo com as opções escolhidas", "Opens the game with the options chosen here", "Запустить игру с выбранными настройками", "以所选设置启动游戏", "Lance le jeu avec les options choisies"}},
    {{"Volta todas as opções ao padrão do port", "Puts every option back to the port's default", "Вернуть все настройки порта к исходным", "将所有选项恢复为默认值", "Remet toutes les options par défaut"}},
    {{"Volta ao hbmenu sem abrir o jogo", "Goes back to hbmenu without opening the game", "Вернуться в hbmenu, не запуская игру", "不启动游戏，返回 hbmenu", "Retourne à hbmenu sans lancer le jeu"}},
    {{"Tudo no padrão. Escolha INICIAR para gravar.", "Everything is at its default. Choose START to save it.", "Всё сброшено. Нажмите НАЧАТЬ, чтобы сохранить.", "已全部恢复默认，选择开始即可保存。",
      "Tout est par défaut. Choisissez LANCER pour enregistrer."}},
    {{"Não consegui gravar: as escolhas valem só para esta vez", "Could not save: these choices only count this time", "Не удалось сохранить: настройки только на этот раз", "无法保存：设置仅本次有效",
      "Échec de l'enregistrement : valable cette fois seulement"}},
    {{"Aperte qualquer botão para ficar aqui.", "Press any button to stay here.", "", "", "Appuyez sur un bouton pour rester ici."}},   /* the text menu, which has no Russian or Chinese letters */
    {{"Cima/Baixo: escolher   Esquerda/Direita: mudar   L/R: abas   A: confirmar   +: iniciar", "Up/Down: choose   Left/Right: change   L/R: tabs   A: confirm   +: start", "", "",
      "Haut/Bas : choisir  G/D : changer  L/R : onglets  A : valider  + : lancer"}},

    /* what each picture mode is */
    {{"Modo gráfico", "Graphics mode", "Режим графики", "图形模式", "Mode graphique"}},
    {{"Desempenho", "Performance", "Производительность", "性能", "Performances"}},
    {{"Avançado", "Advanced", "Подробно", "高级", "Avancé"}},
    {{"Outros modos", "Other modes", "Другие режимы", "其他模式", "Autres modes"}},
    {{"Seus ajustes", "Your settings", "Свои настройки", "自定义设置", "Vos réglages"}},
    {{"Equilibrado (teste)", "Balanced (test)", "Баланс (тест)", "均衡（测试）", "Équilibré (test)"}},
    {{"Qualidade (teste)", "Quality (test)", "Качество (тест)", "画质（测试）", "Qualité (test)"}},
    {{"Já vem pronto. É o mais leve e o mais testado", "Ready to play. The lightest and the most tested one", "Всё уже настроено. Самый лёгкий и проверенный режим", "开箱即用，最轻便、测试最充分的模式",
      "Déjà réglé. Le plus léger et le plus testé"}},
    {{"1080p, 40 fps, com a tela em 120 Hz e VRR", "1080p, 40 fps, with the screen at 120 Hz and VRR", "1080p, 40 fps, экран 120 Гц с VRR", "1080p，40 fps，屏幕 120 Hz 并开启 VRR",
      "1080p, 40 fps, avec l'écran à 120 Hz et VRR"}},
    {{"1080p, 30 fps, com mais detalhes ao longe e sombras suaves", "1080p, 30 fps, with more distant detail and soft shadows", "1080p, 30 fps, больше деталей вдали и мягкие тени", "1080p，30 fps，远景细节更多，阴影更柔和",
      "1080p, 30 fps, plus de détails au loin et ombres douces"}},
    {{"Vale o que está na aba Avançado: %s", "Uses what is in the Advanced section: %s", "Как задано в разделе «Подробно»: %s", "使用高级页中的设置：%s", "Utilise la section Avancé : %s"}},
    {{"Mudar qualquer coisa nesta aba troca o modo gráfico para Avançado", "Changing anything here switches the graphics mode to Advanced", "Любое изменение здесь включает режим «Подробно»", "更改此页的任何设置都会切换到高级模式",
      "Tout changement ici fait passer le mode graphique en Avancé"}},
    {{"Melhor para jogar no dia a dia: a imagem mais fluida.", "Best for everyday play: the smoothest picture.", "Лучше всего для обычной игры: самая плавная картинка.", "最适合日常游玩：画面最流畅。",
      "Idéal pour jouer au quotidien : l'image la plus fluide."}},
    {{"Melhor para quem quer imagem nítida e movimento liso. Ainda em teste.", "Best for a sharp picture with smooth motion. Still being tested.", "Для чёткой картинки и плавного движения. Ещё тестируется.", "适合想要清晰画面和顺滑动作的玩家，仍在测试中。",
      "Pour une image nette et des mouvements fluides. Encore en test."}},
    {{"Melhor para admirar a cidade, sem pressa. Ainda em teste.", "Best for enjoying the city at an easy pace. Still being tested.", "Чтобы любоваться городом без спешки. Ещё тестируется.", "适合慢慢欣赏城市，仍在测试中。",
      "Pour admirer la ville sans se presser. Encore en test."}},
    {{"O que você escolheu na aba Avançado ou no menu do jogo.", "What you chose in Advanced or in the game's menu.", "То, что вы выбрали в «Подробно» или в меню игры.", "您在高级页或游戏内菜单中选择的设置。",
      "Vos choix de la section Avancé ou du menu du jeu."}},
    {{"Resolução", "Resolution", "Разрешение", "分辨率", "Résolution"}},
    {{"%dp", "%dp", "%dp", "%dp", "%dp"}},
    {{"%dp, na tela %sp", "%dp, shown at %sp", "%dp, вывод %sp", "%dp，输出 %sp", "%dp, affiché en %sp"}},
    {{"Quadros", "Frame rate", "Частота", "帧数", "Fluidité"}},
    {{"até %s fps", "up to %s fps", "до %s fps", "最高 %s fps", "jusqu'à %s fps"}},
    {{"sem limite", "no limit", "без лимита", "无上限", "sans limite"}},
    {{"Tela", "Screen", "Экран", "屏幕", "Écran"}},
    {{"60 Hz", "60 Hz", "60 Гц", "60 Hz", "60 Hz"}},
    {{"120 Hz com VRR", "120 Hz with VRR", "120 Гц с VRR", "120 Hz，VRR", "120 Hz avec VRR"}},
    {{"Contornos", "Edges", "Контуры", "边缘", "Contours"}},
    {{"sem suavização", "not smoothed", "без сглаживания", "无抗锯齿", "sans lissage"}},
    {{"suavizados (%s)", "smoothed (%s)", "сглажены (%s)", "抗锯齿（%s）", "lissés (%s)"}},
    {{"Sombras", "Shadows", "Тени", "阴影", "Ombres"}},
    {{"completas", "full", "полные", "完整", "complètes"}},
    {{"completas e suaves", "full and soft", "полные и мягкие", "完整且柔和", "complètes et douces"}},
    {{"reduzidas", "reduced", "урезаны", "已削减", "réduites"}},
    {{"Ao longe", "Far away", "Вдали", "远景", "Au loin"}},
    {{"detalhe total", "full detail", "все детали", "完整细节", "tous les détails"}},
    {{"quase tudo visível", "nearly all visible", "видно почти всё", "几乎全部可见", "presque tout visible"}},
    {{"objetos pequenos somem", "small objects hidden", "мелочь скрыта", "隐藏小物体", "petits objets masqués"}},
    {{"objetos mais simples", "simpler objects", "упрощённые объекты", "物体简化", "objets simplifiés"}},
    {{"Pessoas e carros", "People and cars", "Люди и машины", "行人和车辆", "Passants, voitures"}},
    {{"%d%% e %d%%", "%d%% and %d%%", "%d%% и %d%%", "%d%% 和 %d%%", "%d%% et %d%%"}},
    {{"todos", "all of them", "все", "全部", "tous"}},
    {{"Bateria", "Battery", "Батарея", "电池", "Batterie"}},
    {{"gasta mais rápido", "drains faster", "тратится быстрее", "耗电较快", "baisse plus vite"}},
    {{"gasto normal", "normal use", "обычный расход", "正常耗电", "usage normal"}},

    {{"Simples: só fps. Médio: fps, tempo do quadro e tempo de jogo. Completo: tudo", "Simple: fps only. Medium: fps, frame time and play time. Full: everything", "Простой: только fps. Средний: ещё время кадра и игры. Полный: всё",
      "简单：仅帧数。中等：帧数、帧时间、游玩时间。完整：全部", "Simple : fps. Moyen : fps, temps d'image et de jeu. Complet : tout"}},
    {{"Modo D", "D mode", "Режим D", "D 模式", "Mode D"}},
    {{"Só com L+R", "Only with L+R", "Только по L+R", "仅用 L+R", "Avec L+R seulement"}},
    {{"Ligar sozinho (padrão)", "On by itself (default)", "Сам (по умолчанию)", "自动开启（默认）", "Tout seul (par défaut)"}},
    {{"A placa de vídeo no ritmo do dock. Mais fps e mais gasto de bateria", "The GPU at its dock speed. More fps, more battery use", "GPU на частоте дока. Выше fps, но больше расход батареи", "GPU 以底座频率运行，帧数更高，也更耗电",
      "Le GPU à la vitesse du dock. Plus de fps, plus de batterie utilisée"}},

    /* JOGO */
    {{"Idioma do menu", "Menu language", "Язык меню", "菜单语言", "Langue du menu"}},
    {{"Automático", "Automatic", "Автоматически", "自动", "Automatique"}},
    {{"Português", "Português", "Português", "Português", "Português"}},
    {{"English", "English", "English", "English", "English"}},
    {{"Русский", "Русский", "Русский", "Русский", "Русский"}},
    {{"中文", "中文", "中文", "中文", "中文"}},
    {{"Français", "Français", "Français", "Français", "Français"}},
    {{"Automático segue o idioma do console. Vale para os menus do port", "Automatic follows the console's language. For the port's own menus", "«Автоматически» — как в консоли. Только для меню порта", "自动即跟随主机语言，仅影响移植版菜单",
      "Automatique suit la langue de la console. Pour les menus du portage"}},
    {{"Dublagem", "Voices", "Озвучка", "语音", "Voix"}},
    {{"Do console", "The console's", "Как в консоли", "跟随主机", "Celle de la console"}},
    {{"Português (Brasil)", "Portuguese (Brazil)", "Португальский (Браз.)", "葡萄牙语（巴西）", "Portugais (Brésil)"}},
    {{"Inglês", "English", "Английский", "英语", "Anglais"}},
    {{"Espanhol (latino)", "Spanish (Latin America)", "Испанский (Лат. Ам.)", "西班牙语（拉美）", "Espagnol (latino)"}},
    {{"Espanhol (Espanha)", "Spanish (Spain)", "Испанский (Испания)", "西班牙语（西班牙）", "Espagnol (Espagne)"}},
    {{"Francês", "French", "Французский", "法语", "Français"}},
    {{"Italiano", "Italian", "Итальянский", "意大利语", "Italien"}},
    {{"Alemão", "German", "Немецкий", "德语", "Allemand"}},
    {{"Português (Portugal)", "Portuguese (Portugal)", "Португальский (Порт.)", "葡萄牙语（葡萄牙）", "Portugais (Portugal)"}},
    {{"Japonês", "Japanese", "Японский", "日语", "Japonais"}},
    {{"O idioma das vozes e das cutscenes", "The language of the voices and the cutscenes", "Язык голосов и роликов", "语音和过场动画的语言", "La langue des voix et des cinématiques"}},
    {{"Legendas e menus", "Subtitles and menus", "Субтитры и меню", "字幕和游戏菜单", "Sous-titres et menus"}},
    {{"Pode ser diferente da dublagem", "Can be different from the voices", "Может отличаться от озвучки", "可以与语音不同", "Peut être différente des voix"}},
    {{"Pular cutscenes com +", "Skip cutscenes with +", "Пропуск роликов: +", "用 + 跳过过场动画", "Passer les scènes avec +"}},
    {{"Segure + por um segundo durante um vídeo", "Hold + for one second during a video", "Удерживайте + одну секунду во время ролика", "播放视频时按住 + 一秒", "Maintenez + une seconde pendant une vidéo"}},
    {{"Vibração", "Rumble", "Вибрация", "振动", "Vibration"}},
    {{"Fraca", "Weak", "Слабая", "弱", "Faible"}},
    {{"Normal", "Normal", "Обычная", "正常", "Normale"}},
    {{"Força da vibração dos controles", "How strong the controllers rumble", "Сила вибрации контроллеров", "手柄的振动强度", "Force de vibration des manettes"}},
    {{"Som do menu", "Menu sound", "Звук меню", "菜单声音", "Son du menu"}},
    {{"Chuva e trovões baixinhos aqui no menu inicial", "Quiet rain and thunder here in the start menu", "Тихий дождь и гром в этом меню", "启动菜单中的轻微雨声和雷声", "Pluie et tonnerre discrets dans ce menu"}},

    /* AVANÇADO */
    {{"30 é o ritmo original; sem limite serve para medir", "30 is the original pace; no limit is for measuring", "30 = как в оригинале; без лимита — для замеров", "30 为原版节奏；无上限用于测试", "30 = rythme d'origine ; sans limite sert à mesurer"}},
    {{"Resolução interna", "Internal resolution", "Внутреннее разрешение", "内部分辨率", "Résolution interne"}},
    {{"540p (teste)", "540p (test)", "540p (тест)", "540p（测试）", "540p (test)"}},
    {{"Menor = mais fps e menos nitidez. Acima de 720p ainda é teste", "Lower = more fps, less sharp. Above 720p is still a test", "Меньше = выше fps, но не так чётко. Выше 720p — тест", "越低帧数越多但越模糊，高于 720p 仍在测试",
      "Plus bas = plus de fps, moins net. Au-delà de 720p : en test"}},
    {{"Saída na tela", "Screen output", "Вывод на экран", "屏幕输出", "Sortie à l'écran"}},
    {{"720p (padrão)", "720p (default)", "720p (по умолч.)", "720p（默认）", "720p (par défaut)"}},
    {{"1080p, com FSR (teste)", "1080p, with FSR (test)", "1080p, с FSR (тест)", "1080p，FSR（测试）", "1080p, avec FSR (test)"}},
    {{"Em 1080p, o FSR amplia a resolução interna. Pesa na placa de vídeo", "At 1080p, FSR enlarges the internal resolution. Heavier on the GPU", "В 1080p FSR увеличивает внутреннее разрешение. Нагружает GPU", "1080p 时由 FSR 放大内部分辨率，GPU 负担更重",
      "En 1080p, le FSR agrandit l'image interne. Plus lourd pour le GPU"}},
    {{"60 Hz (padrão)", "60 Hz (default)", "60 Гц (по умолч.)", "60 Hz（默认）", "60 Hz (par défaut)"}},
    {{"120 Hz com VRR (teste)", "120 Hz with VRR (test)", "120 Гц с VRR (тест)", "120 Hz，VRR（测试）", "120 Hz avec VRR (test)"}},
    {{"Com 120 Hz, 40 fps ficam lisos. No dock, depende da sua TV", "At 120 Hz, 40 fps look smooth. In the dock it depends on your TV", "На 120 Гц 40 fps идут плавно. В доке зависит от телевизора", "120 Hz 下 40 fps 也很流畅，底座模式取决于电视",
      "À 120 Hz, 40 fps restent fluides. Sur le dock, selon votre télé"}},
    {{"Suavização", "Anti-aliasing", "Сглаживание", "抗锯齿", "Lissage"}},
    {{"FXAA", "FXAA", "FXAA", "FXAA", "FXAA"}},
    {{"SMAA", "SMAA", "SMAA", "SMAA", "SMAA"}},
    {{"SMAA é melhor e um pouco mais pesada", "SMAA looks better and is a little heavier", "SMAA лучше, но чуть тяжелее", "SMAA 效果更好，稍耗性能", "SMAA est plus beau et un peu plus lourd"}},
    {{"1 nível", "1 level", "1 уровень", "1 级", "1 niveau"}},
    {{"2 níveis", "2 levels", "2 уровня", "2 级", "2 niveaux"}},
    {{"Completas (padrão)", "Full (default)", "Полные (по умолч.)", "完整（默认）", "Complètes (par défaut)"}},
    {{"Completas deixam a luz no rosto do Cole certa, mas custam fps", "Full gets the light on Cole's face right, but costs fps", "С полными свет на лице Коула верный, но fps ниже", "完整阴影让科尔脸部光照正确，但会降低帧数",
      "Complètes : lumière correcte sur le visage de Cole, mais moins de fps"}},
    {{"Nenhuma (padrão)", "None (default)", "Нет (по умолч.)", "无（默认）", "Aucune (par défaut)"}},
    {{"Média", "Medium", "Средне", "中", "Moyenne"}},
    {{"Alta", "High", "Сильно", "高", "Élevée"}},
    {{"Muito alta", "Very high", "Очень сильно", "很高", "Très élevée"}},
    {{"Mais redução, mais fps e objetos mais simples ao longe", "More reduction, more fps and simpler objects far away", "Больше упрощения: выше fps, проще объекты вдали", "削减越多，帧数越高，远处物体越简单", "Plus de réduction, plus de fps, objets lointains plus simples"}},
    {{"Pedestres", "Pedestrians", "Пешеходы", "行人", "Piétons"}},
    {{"Menos gente na rua, mais fps", "Fewer people in the street, more fps", "Меньше людей на улице, выше fps", "街上行人越少，帧数越高", "Moins de monde dans la rue, plus de fps"}},
    {{"Trânsito", "Traffic", "Транспорт", "车流", "Circulation"}},
    {{"Sem carros", "No cars", "Без машин", "没有车辆", "Sans voitures"}},
    {{"Menos carros, mais fps", "Fewer cars, more fps", "Меньше машин, выше fps", "车辆越少，帧数越高", "Moins de voitures, plus de fps"}},
    {{"Texturas na memória", "Textures in memory", "Текстуры в памяти", "内存中的纹理", "Textures en mémoire"}},
    {{"4096 (padrão)", "4096 (default)", "4096 (по умолч.)", "4096（默认）", "4096 (par défaut)"}},
    {{"Mais RAM em uso, menos recarga de texturas", "More RAM in use, fewer textures loaded again", "Больше памяти, меньше повторных загрузок текстур", "占用更多内存，减少纹理重新加载", "Plus de RAM utilisée, moins de textures rechargées"}},
    {{"Otimizações da 286", "Optimisations of 286", "Оптимизации 286", "286 版优化", "Optimisations de la 286"}},
    {{"Seguras", "Safe ones", "Безопасные", "安全的", "Sûres"}},
    {{"Todas (padrão)", "All (default)", "Все (по умолч.)", "全部（默认）", "Toutes (par défaut)"}},
    {{"Se mudar, feche e abra o jogo de novo", "If you change it, close and open the game again", "После изменения перезапустите игру", "更改后请重新启动游戏", "Après un changement, fermez et rouvrez le jeu"}},
    {{"Funções refeitas (v0.7)", "Rewritten functions (v0.7)", "Новые функции (v0.7)", "重写的函数（v0.7）", "Fonctions refaites (v0.7)"}},
    {{"Alivia a tarefa principal", "Takes load off the main task", "Разгружает главный поток", "减轻主线程负担", "Allège la tâche principale"}},
    {{"Tarefa dos desenhos", "Drawing task", "Поток отрисовки", "绘制线程", "Tâche d'affichage"}},
    {{"1 núcleo (como antes)", "1 core (as before)", "1 ядро (как раньше)", "1 核（同以前）", "1 cœur (comme avant)"}},
    {{"2 núcleos (padrão)", "2 cores (default)", "2 ядра (по умолч.)", "2 核（默认）", "2 cœurs (par défaut)"}},
    {{"Passa parte do preparo da imagem para um núcleo mais livre", "Moves part of the picture's preparation to a freer core", "Часть подготовки кадра уходит на свободное ядро", "把部分图像准备工作交给更空闲的核心", "Une partie du travail d'image passe sur un cœur plus libre"}},
    {{"Tarefas auxiliares", "Helper tasks", "Вспомогат. потоки", "辅助线程", "Tâches auxiliaires"}},
    {{"3 núcleos (como antes)", "3 cores (as before)", "3 ядра (как раньше)", "3 核（同以前）", "3 cœurs (comme avant)"}},
    {{"4 núcleos (padrão)", "4 cores (default)", "4 ядра (по умолч.)", "4 核（默认）", "4 cœurs (par défaut)"}},
    {{"5 núcleos (teste)", "5 cores (test)", "5 ядер (тест)", "5 核（测试）", "5 cœurs (test)"}},
    {{"Mais núcleos ajudando: a tarefa principal espera menos", "More cores helping: the main task waits less", "Больше ядер в помощь: главный поток меньше ждёт", "更多核心协助，主线程等待更少", "Plus de cœurs en renfort : la tâche principale attend moins"}},
    /* the notice after a session that did not end well (hz_crash.c) */
    {{"Algo incomum aconteceu na última partida", "Something unusual happened last time",
      "В прошлый раз что-то пошло не так", "上次游戏时出现了异常",
      "Il s'est passé quelque chose d'anormal la dernière fois"}},
    {{"O jogo deu um erro grave e parou.", "The game hit a serious error and stopped.",
      "В игре произошла серьёзная ошибка, и она остановилась.", "游戏发生严重错误并停止运行。",
      "Le jeu a rencontré une erreur grave et s'est arrêté."}},
    {{"O jogo abriu, mas a imagem não apareceu.", "The game started, but no picture appeared.",
      "Игра запустилась, но изображение не появилось.", "游戏已启动，但没有显示画面。",
      "Le jeu s'est lancé, mais aucune image n'est apparue."}},
    {{"A imagem congelou e não voltou.", "The picture froze and did not come back.",
      "Изображение зависло и не восстановилось.", "画面卡住，未能恢复。",
      "L'image s'est figée et n'est pas revenue."}},
    {{"O jogo fechou com a bateria quase no fim.", "The game closed with the battery nearly empty.",
      "Игра закрылась при почти разряженной батарее.", "游戏关闭时电量即将耗尽。",
      "Le jeu s'est fermé alors que la batterie était presque vide."}},
    {{"O jogo fechou com o console muito quente.", "The game closed with the console very hot.",
      "Игра закрылась, когда консоль была очень горячей.", "游戏关闭时主机温度很高。",
      "Le jeu s'est fermé alors que la console était très chaude."}},
    {{"O jogo fechou com a memória quase cheia.", "The game closed with memory nearly full.",
      "Игра закрылась при почти заполненной памяти.", "游戏关闭时内存即将用尽。",
      "Le jeu s'est fermé alors que la mémoire était presque pleine."}},
    {{"O jogo fechou de um jeito fora do normal.", "The game closed in an unusual way.",
      "Игра закрылась необычным образом.", "游戏以异常方式关闭。",
      "Le jeu s'est fermé de façon inhabituelle."}},
    {{"Tempo de jogo: %s", "Time played: %s", "Время игры: %s", "游戏时长：%s", "Temps de jeu : %s"}},
    {{"O registro está no cartão:", "The log is on the card:", "Журнал находится на карте памяти:", "日志保存在存储卡中：", "Le journal est sur la carte :"}},
    {{"Não consegui gravar o registro. Veja se há espaço no cartão.", "The log could not be saved. Check that the card has free space.",
      "Не удалось сохранить журнал. Проверьте свободное место на карте.", "日志无法保存。请检查存储卡剩余空间。",
      "Impossible d'enregistrer le journal. Vérifiez l'espace libre sur la carte."}},
    {{"Quer ajudar a corrigir?", "Want to help fix it?", "Хотите помочь это исправить?", "想帮忙修复吗？", "Envie d'aider à corriger ?"}},
    {{"1. Aponte a câmera do celular para o código.", "1. Point your phone's camera at the code.",
      "1. Наведите камеру телефона на код.", "1. 用手机相机扫描二维码。",
      "1. Visez le code avec l'appareil photo du téléphone."}},
    {{"2. Entre no GitHub e anexe o arquivo acima.", "2. Sign in to GitHub and attach the file above.",
      "2. Войдите в GitHub и прикрепите файл, указанный выше.", "2. 登录 GitHub，附上上面的文件。",
      "2. Connectez-vous à GitHub et joignez le fichier ci-dessus."}},
    {{"Nada é enviado sozinho.", "Nothing is sent by itself.",
      "Ничего не отправляется автоматически.", "不会自动发送任何内容。",
      "Rien n'est envoyé automatiquement."}},
    {{"Guarde este arquivo: ele ajuda a descobrir o motivo.", "Keep this file: it helps to find the cause.",
      "Сохраните этот файл: он поможет найти причину.", "请保留此文件，它有助于查明原因。",
      "Gardez ce fichier : il aide à trouver la cause."}},
    {{"Continuar", "Continue", "Продолжить", "继续", "Continuer"}},
    {{"Não mostrar mais", "Don't show again", "Больше не показывать", "不再显示", "Ne plus afficher"}},
};

/* ---- which language ---- */
static int s_lang = -1;
static const char *const s_names[HZ_LANGS] = {"pt", "en", "ru", "zh", "fr"};
static int of_console(void)
{
    static int found = -1;
    if (found >= 0) return found;
    u64 code = 0;
    SetLanguage l = SetLanguage_ENUS;
    if (R_FAILED(setInitialize())) return HZ_EN;
    const Result rc = setGetSystemLanguage(&code);
    if (R_FAILED(rc) || R_FAILED(setMakeLanguage(code, &l))) l = SetLanguage_ENUS;
    setExit();
    switch (l) {
    case SetLanguage_PT: case SetLanguage_PTBR: found = HZ_PT; break;
    case SetLanguage_RU: found = HZ_RU; break;
    case SetLanguage_FR: case SetLanguage_FRCA: found = HZ_FR; break;
    case SetLanguage_ZHCN: case SetLanguage_ZHTW: case SetLanguage_ZHHANS: case SetLanguage_ZHHANT: found = HZ_ZH; break;
    default: found = HZ_EN;
    }
    fprintf(stderr, "[lang] the console's language is number %d: %s\n", (int)l, s_names[found]);
    return found;
}
void hz_lang_set(const char *name)
{
    int l = -1;
    for (int i = 0; name && i < HZ_LANGS; ++i) if (!strcmp(name, s_names[i])) l = i;
    __atomic_store_n(&s_lang, l >= 0 ? l : of_console(), __ATOMIC_RELEASE);
}
int hz_lang(void)
{
    if (__atomic_load_n(&s_lang, __ATOMIC_ACQUIRE) < 0) hz_lang_set(getenv("HZ_LANG"));
    return __atomic_load_n(&s_lang, __ATOMIC_RELAXED);
}
void hz_lang_latin(void)
{
    const int l = hz_lang();
    if (l == HZ_RU || l == HZ_ZH) __atomic_store_n(&s_lang, HZ_EN, __ATOMIC_RELEASE);
}

const char *hz_t_in(int lang, const char *pt)
{
    if (!pt || !*pt || lang <= HZ_PT || lang >= HZ_LANGS) return pt ? pt : "";
    for (size_t i = 0; i < sizeof s_game / sizeof s_game[0]; ++i) if (!strcmp(s_game[i].text[0], pt)) return s_game[i].text[lang];
    for (size_t i = 0; i < sizeof s_start / sizeof s_start[0]; ++i) if (!strcmp(s_start[i].text[0], pt)) return s_start[i].text[lang];
    if (*pt >= '0' && *pt <= '9') return pt;   /* a number, "720p", "50%": the same in all of them */
    static char said[32][24];   /* once for each */
    for (int i = 0; i < 32; ++i) {
        if (!strncmp(said[i], pt, sizeof said[i] - 1)) break;
        if (said[i][0]) continue;
        snprintf(said[i], sizeof said[i], "%s", pt);
        fprintf(stderr, "[lang] no %s for: %s\n", s_names[lang], pt);
        break;
    }
    return pt;
}
const char *hz_t(const char *pt) { return hz_t_in(hz_lang(), pt); }

/* ---- the panels' cells ---- */
static unsigned next_letter(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned c = *p++;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0x80) c &= more == 3 ? 7 : more == 2 ? 15 : 31;
    while (more-- > 0 && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 63);
    *s = (const char *)p;
    return c;
}
static int place_of(const unsigned short *list, int n, unsigned c)
{
    for (int i = 0; i < n; ++i) if (list[i] == c) return i;
    return -1;
}
void hz_cells(char *out, size_t size, const char *utf8)
{
    static const char bare[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0..U+00FF */
    const int lang = hz_lang();
    size_t n = 0;
    while (*utf8 && n + 1 < size) {
        const unsigned c = next_letter(&utf8);
        int k;
        if (c >= 32 && c < 127) out[n++] = (char)c;
        else if (c == 0x2018 || c == 0x2019) out[n++] = '\'';
        else if (lang == HZ_RU && (k = place_of(cells_ru, (int)(sizeof cells_ru / sizeof cells_ru[0]), c)) >= 0) out[n++] = (char)(0x80 + k);
        else if (lang == HZ_ZH && (k = place_of(cells_zh, (int)(sizeof cells_zh / sizeof cells_zh[0]), c)) >= 0) {
            if (n + 2 >= size) break;
            out[n++] = (char)(0x80 | k >> 6);
            out[n++] = (char)(0xC0 | (k & 63));
        } else if (lang == HZ_RU || lang == HZ_ZH) out[n++] = c >= 0xC0 && c <= 0xFF ? bare[c - 0xC0] : ' ';
        else out[n++] = c == 0x153 ? (char)0x9C : c >= 0xA0 && c <= 0xFF ? (char)c : ' ';
    }
    if (size) out[n] = 0;
}
