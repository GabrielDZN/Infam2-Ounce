/* The menus' language and every text in it (hz_lang.h). The letters of both tables are what switch/tools/menu_font.py puts in the
 * fonts: after a change here, run it. switch/tests/test_menu_lang.py checks that nothing is missing or too wide. */
#include <hz_lang.h>
#include <hz_menu.h>
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hz_menu_cells.inc"

typedef struct { const char *text[HZ_LANGS]; } line;   /* Portuguese (the key), English, Russian, Chinese, French, Spanish */

/* In the game: the settings menu, the overlay, the save list, the notes at the bottom. A line there has 45 cells, a Chinese
 * character is two. (Both menus may use it.) */
static const line s_game[] = {
    {{"AJUSTES", "SETTINGS", "НАСТРОЙКИ", "设置", "RÉGLAGES", "AJUSTES"}},
    {{"versão", "version", "версия", "版本", "version", "versión"}},
    {{"QUALIDADE", "QUALITY", "КАЧЕСТВО", "画质", "QUALITÉ", "CALIDAD"}},
    {{"Resolução interna *", "Internal resolution *", "Внутреннее разрешение *", "内部分辨率 *", "Résolution interne *", "Resolución interna *"}},
    {{"* 1.0=720p 1.5=1080p. Salve e reabra o jogo", "* 1.0=720p 1.5=1080p. Save, then restart", "* 1.0=720p 1.5=1080p. Нужен перезапуск игры",
      "* 1.0=720p 1.5=1080p，保存后重启游戏", "* 1.0=720p 1.5=1080p. Sauvez et relancez", "* 1.0=720p 1.5=1080p. Guarda y reinicia"}},
    {{"Antisserrilhamento", "Anti-aliasing", "Сглаживание", "抗锯齿", "Anticrénelage", "Antialiasing"}},
    {{"SMAA é melhor e mais pesado que FXAA", "SMAA looks better and costs more than FXAA", "SMAA лучше, но тяжелее, чем FXAA", "SMAA 比 FXAA 更好，也更吃性能",
      "SMAA : plus beau et plus lourd que FXAA", "SMAA es mejor y más pesado que FXAA"}},
    {{"Filtro de texturas", "Texture filtering", "Фильтрация текстур", "纹理过滤", "Filtrage des textures", "Filtro de texturas"}},
    {{"Nitidez do chão e das ruas ao longe", "Sharper ground and streets far away", "Чёткость земли и улиц вдали", "让远处的地面和街道更清晰", "Sol et rues plus nets au loin", "Nitidez del suelo y las calles a lo lejos"}},
    {{"Nitidez", "Sharpening", "Резкость", "锐化", "Netteté", "Nitidez"}},
    {{"Realça os contornos", "Makes edges stand out", "Подчёркивает контуры", "突出物体的轮廓", "Accentue les contours", "Realza los contornos"}},
    {{"MUNDO", "WORLD", "МИР", "世界", "MONDE", "MUNDO"}},
    {{"Redução de detalhes", "Detail reduction", "Упрощение деталей", "细节削减", "Réduction des détails", "Reducción de detalles"}},
    {{"Nenhuma", "None", "Нет", "无", "Aucune", "Ninguna"}},
    {{"Maior = mais fps e objetos mais simples", "Higher = more fps, simpler objects", "Больше = выше fps, проще объекты", "越高帧数越多，物体越简单",
      "Plus haut = plus de fps, objets simplifiés", "Más = más fps y objetos más simples"}},
    {{"Distância de detalhe", "Detail distance", "Дальность детализации", "细节距离", "Distance des détails", "Distancia de detalle"}},
    {{"Total", "Full", "Полная", "完整", "Totale", "Total"}},
    {{"Menor = objetos simplificam mais perto", "Lower = objects get simpler closer to you", "Меньше = объекты упрощаются ближе", "越低，近处的物体也会简化",
      "Plus bas = objets simplifiés plus près", "Menos = los objetos se simplifican más cerca"}},
    {{"Sumir objetos pequenos", "Hide small objects", "Скрывать мелкие объекты", "隐藏小物体", "Masquer les petits objets", "Ocultar objetos pequeños"}},
    {{"Maior = o que é pequeno e longe some antes", "Higher = small, distant things vanish sooner", "Больше = мелочь вдали исчезает раньше",
      "越高，远处的小物体越早消失", "Plus haut = le petit au loin disparaît tôt", "Más = lo pequeño y lejano se oculta antes"}},
    {{"Manter perto do Cole", "Keep near Cole", "Не скрывать рядом с Коулом", "保留科尔附近", "Garder près de Cole", "Conservar cerca de Cole"}},
    {{"Maior = menos coisas surgindo do nada", "Higher = fewer things popping up", "Больше = меньше внезапных появлений", "越高，突然冒出的物体越少",
      "Plus haut = moins d'objets qui surgissent", "Más = menos cosas que aparecen de golpe"}},
    {{"Pessoas distantes", "Distant people", "Люди вдали", "远处的行人", "Passants éloignés", "Gente a lo lejos"}},
    {{"Quem está longe e calmo pensa menos (CPU)", "Calm people far away think less often (CPU)", "Спокойные люди вдали думают реже (CPU)",
      "远处平静的行人思考更少（CPU）", "Au loin, les passants calmes pensent moins", "La gente lejana y tranquila piensa menos"}},
    {{"Redução automática até", "Auto reduction up to", "Автоупрощение до", "自动削减上限", "Réduction auto jusqu'à", "Reducción automática hasta"}},
    {{"Só reduz enquanto o fps estiver baixo", "Only reduces while the fps is low", "Работает, только пока fps низкий", "只在帧数低时削减", "Ne réduit que si les fps sont bas", "Solo reduce mientras los fps están bajos"}},
    {{"Reduzir abaixo de", "Reduce below", "Упрощать ниже", "低于此值时削减", "Réduire sous", "Reducir por debajo de"}},
    {{"Usado pela redução automática", "Used by the auto reduction", "Для автоупрощения", "用于自动削减", "Utilisé par la réduction auto", "Lo usa la reducción automática"}},
    {{"Corte de triângulos", "Triangle trimming", "Отсечение треугольников", "三角形裁剪", "Tri des triangles", "Recorte de triángulos"}},
    {{"Ligado quebra o rosto do Cole ao longe", "When on, Cole's face breaks from afar", "Если включить, портит лицо Коула вдали", "开启后，远看时科尔的脸会破损",
      "Activé, il abîme le visage de Cole au loin", "Activado, estropea la cara de Cole a lo lejos"}},
    {{"LUZ E EFEITOS", "LIGHT AND EFFECTS", "СВЕТ И ЭФФЕКТЫ", "光照与特效", "LUMIÈRE ET EFFETS", "LUZ Y EFECTOS"}},
    {{"Sombras do sol", "Sun shadows", "Тени от солнца", "阳光阴影", "Ombres du soleil", "Sombras del sol"}},
    {{"Completas", "Full", "Полные", "完整", "Complètes", "Completas"}},
    {{"Níveis de sombra; completas custa fps", "Shadow levels; full costs fps", "Уровни теней; полные снижают fps", "阴影级别；完整会降低帧数",
      "Niveaux d'ombre ; complètes coûte des fps", "Niveles de sombra; completas cuesta fps"}},
    {{"Sombra só dos maiores", "Large shadows only", "Тени только крупных", "仅大物体有阴影", "Ombres des grands objets", "Sombra solo de los grandes"}},
    {{"Todos", "All", "Все", "全部", "Tous", "Todos"}},
    {{"Só faz efeito acima do Sumir objetos pequenos", "Works only above Hide small objects", "Действует выше порога скрытия мелочи", "需高于“隐藏小物体”的值才有效",
      "N'agit qu'au-dessus de Masquer les petits", "Solo actúa por encima de Ocultar pequeños"}},
    {{"Sombras suaves", "Soft shadows", "Мягкие тени", "柔和阴影", "Ombres douces", "Sombras suaves"}},
    {{"Desligadas", "Off", "Выкл.", "关闭", "Désactivées", "Desactivadas"}},
    {{"Borda da sombra menos serrilhada (GPU)", "Smoother shadow edges (GPU)", "Края теней ровнее (GPU)", "阴影边缘更平滑（GPU）", "Bords des ombres plus lisses (GPU)", "Bordes de sombra más suaves (GPU)"}},
    {{"Oclusão de ambiente", "Ambient occlusion", "Фоновое затенение", "环境光遮蔽", "Occlusion ambiante", "Oclusión ambiental"}},
    {{"PS3", "PS3", "PS3", "PS3", "PS3", "PS3"}},
    {{"Sombra de contato: rosto, cantos (GPU)", "Contact shadows: faces, corners (GPU)", "Контактные тени: лица, углы (GPU)", "接触阴影：脸部、角落（GPU）",
      "Ombres de contact : visages, coins (GPU)", "Sombra de contacto: caras, rincones (GPU)"}},
    {{"Força da oclusão", "Occlusion strength", "Сила затенения", "遮蔽强度", "Force de l'occlusion", "Fuerza de la oclusión"}},
    {{"100 é o original; mais deixa mais escuro", "100 is the original; higher is darker", "100 = как в оригинале; больше = темнее", "100 为原版，越高越暗",
      "100 = original ; plus haut = plus sombre", "100 es el original; más es más oscuro"}},
    {{"Luzes sem faixas", "No light banding", "Свет без полос", "消除光带", "Lumières sans bandes", "Luces sin bandas"}},
    {{"Ligado", "On", "Вкл.", "开启", "Activé", "Activado"}},
    {{"Desligado", "Off", "Выкл.", "关闭", "Désactivé", "Desactivado"}},
    {{"Desligada", "Off", "Выкл.", "关闭", "Désactivée", "Desactivada"}},
    {{"Degradê mais liso à noite", "Smoother gradients at night", "Плавные переходы ночью", "夜晚的渐变更平滑", "Dégradés plus lisses la nuit", "Degradados más suaves de noche"}},
    {{"Tom das sombras", "Shadow tone", "Тон теней", "暗部色调", "Ton des ombres", "Tono de las sombras"}},
    {{"Negativo escurece as sombras", "Negative darkens the shadows", "Минус затемняет тени", "负值让暗部更暗", "Négatif : ombres plus sombres", "Negativo oscurece las sombras"}},
    {{"Tom dos meios", "Midtones", "Средние тона", "中间调", "Tons moyens", "Tonos medios"}},
    {{"Negativo escurece", "Negative darkens", "Минус затемняет", "负值变暗", "Négatif : plus sombre", "Negativo oscurece"}},
    {{"Tom das luzes", "Highlights", "Светлые тона", "亮部色调", "Hautes lumières", "Tono de las luces"}},
    {{"Positivo clareia", "Positive brightens", "Плюс осветляет", "正值变亮", "Positif : plus clair", "Positivo aclara"}},
    {{"Contraste local", "Local contrast", "Локальный контраст", "局部对比度", "Contraste local", "Contraste local"}},
    {{"Realça volume e textura", "Brings out volume and texture", "Подчёркивает объём и фактуру", "增强立体感和纹理", "Fait ressortir volume et texture", "Realza el volumen y la textura"}},
    {{"DESEMPENHO", "PERFORMANCE", "ПРОИЗВОДИТЕЛЬНОСТЬ", "性能", "PERFORMANCES", "RENDIMIENTO"}},
    {{"Limite de fps", "Fps limit", "Лимит fps", "帧数上限", "Limite de fps", "Límite de fps"}},
    {{"Sem limite", "No limit", "Без лимита", "无上限", "Sans limite", "Sin límite"}},
    {{"Sem limite mostra o fps real", "No limit shows the real fps", "Без лимита виден реальный fps", "无上限时可看到真实帧数", "Sans limite, on voit les vrais fps", "Sin límite se ven los fps reales"}},
    {{"Overlay", "Overlay", "Оверлей", "性能显示", "Overlay", "Overlay"}},
    {{"Simples", "Simple", "Простой", "简单", "Simple", "Simple"}},
    {{"Médio", "Medium", "Средний", "中等", "Moyen", "Medio"}},
    {{"Completo", "Full", "Полный", "完整", "Complet", "Completo"}},
    {{"Médio: fps, tempo do quadro e de jogo", "Medium: fps, frame time and play time", "Средний: fps, время кадра и игры", "中等：帧数、帧时间和游玩时间",
      "Moyen : fps, temps d'image et de jeu", "Medio: fps, tiempo de cuadro y de juego"}},
    {{"Lado do overlay", "Overlay side", "Сторона оверлея", "显示位置", "Côté de l'overlay", "Lado del overlay"}},
    {{"Direita", "Right", "Справа", "右侧", "Droite", "Derecha"}},
    {{"Esquerda", "Left", "Слева", "左侧", "Gauche", "Izquierda"}},
    {{"À esquerda ele cobre a barra de energia", "On the left it covers the energy bar", "Слева закрывает шкалу энергии", "放在左侧会遮住能量条", "À gauche, il cache la barre d'énergie", "A la izquierda tapa la barra de energía"}},
    {{"Conferir geometria a cada", "Check geometry every", "Проверка геометрии", "几何检查间隔", "Vérifier géométrie tous les", "Revisar geometría cada"}},
    {{"Conferir texturas a cada", "Check textures every", "Проверка текстур", "纹理检查间隔", "Vérifier textures tous les", "Revisar texturas cada"}},
    {{"Mais quadros = menos CPU", "More frames = less CPU", "Больше кадров = меньше CPU", "帧数越大，越省 CPU", "Plus d'images = moins de CPU", "Más cuadros = menos CPU"}},
    {{"Sempre", "Always", "Всегда", "始终", "Toujours", "Siempre"}},
    {{"Leve", "Light", "Слабо", "弱", "Léger", "Leve"}},
    {{"Forte", "Strong", "Сильно", "强", "Fort", "Fuerte"}},
    {{" quadros", " frames", " кадр.", " 帧", " images", " cuadros"}},
    {{" m", " m", " м", " 米", " m", " m"}},
    {{" fps", " fps", " fps", " fps", " fps", " fps"}},
    {{"AÇÕES", "ACTIONS", "ДЕЙСТВИЯ", "操作", "ACTIONS", "ACCIONES"}},
    {{"Salvar estes ajustes", "Save these settings", "Сохранить настройки", "保存这些设置", "Enregistrer ces réglages", "Guardar estos ajustes"}},
    {{"Valem também na próxima vez", "Kept for next time too", "Будут действовать и в следующий раз", "下次启动时也有效", "Gardés pour la prochaine fois", "Valen también la próxima vez"}},
    {{"Desfazer tudo", "Undo all", "Отменить всё", "全部撤销", "Tout annuler", "Deshacer todo"}},
    {{"Volta ao que era quando o jogo abriu", "Back to how it was when the game opened", "Вернуть, как было при запуске", "恢复到游戏启动时的设置", "Revient à l'état du lancement", "Vuelve a como estaba al abrir el juego"}},
    {{"Fechar", "Close", "Закрыть", "关闭菜单", "Fermer", "Cerrar"}},
    {{"Ou aperte B", "Or press B", "Или нажмите B", "或按 B", "Ou appuyez sur B", "O pulsa B"}},
    {{"Voltar ao menu inicial", "Back to the start menu", "В начальное меню", "返回启动菜单", "Retour au menu de départ", "Volver al menú inicial"}},
    {{"Reabre o jogo no menu. Salve a partida antes", "Reopens at the start menu. Save first", "Откроет начальное меню. Сперва сохранитесь", "重新打开启动菜单，请先存档",
      "Rouvre ce menu. Sauvegardez avant", "Reabre el juego en el menú. Guarda antes"}},
    {{"Sair do jogo", "Quit the game", "Выйти из игры", "退出游戏", "Quitter le jeu", "Salir del juego"}},
    {{"Volta para o hbmenu. Salve a partida antes", "Back to hbmenu. Save first", "Выход в hbmenu. Сперва сохранитесь", "返回 hbmenu，请先存档", "Retour à hbmenu. Sauvegardez avant", "Vuelve a hbmenu. Guarda la partida antes"}},
    {{"Gravar log de 60 s", "Record a 60 s log", "Записать лог 60 с", "录制 60 秒日志", "Enregistrer un log de 60 s", "Grabar un log de 60 s"}},
    {{"Desempenho detalhado e onde o tempo vai", "Detailed performance, and where time goes",
      "Подробно: куда уходит время", "详细性能与耗时分布",
      "Performances détaillées, où va le temps", "Rendimiento detallado, dónde se va el tiempo"}},
    {{"Tirar print", "Take a screenshot", "Сделать снимок", "截图", "Capture d'écran", "Hacer una captura"}},
    {{"Ou, jogando, aperte L3 e R3 juntos", "Or press L3 and R3 together in the game",
      "Или нажмите L3 и R3 вместе в игре", "或在游戏中同时按下 L3 和 R3",
      "Ou, en jeu, appuyez sur L3 et R3 ensemble", "O, jugando, pulsa L3 y R3 a la vez"}},
    {{"PRINT SALVO", "SCREENSHOT SAVED", "СНИМОК СОХРАНЁН", "截图已保存", "CAPTURE ENREGISTRÉE", "CAPTURA GUARDADA"}},
    {{"NÃO CONSEGUI SALVAR O PRINT", "SCREENSHOT NOT SAVED", "СНИМОК НЕ СОХРАНЁН", "截图保存失败", "CAPTURE NON ENREGISTRÉE", "NO SE PUDO GUARDAR LA CAPTURA"}},
    {{"Não consegui salvar", "Could not save", "Не удалось сохранить", "无法保存", "Échec de l'enregistrement", "No se pudo guardar"}},
    {{"Salvo", "Saved", "Сохранено", "已保存", "Enregistré", "Guardado"}},
    {{"Tudo como no início", "Everything as at the start", "Всё как при запуске", "已恢复初始设置", "Tout comme au lancement", "Todo como al principio"}},
    {{"Já estou gravando um log", "A log is already being recorded", "Лог уже записывается", "正在录制日志", "Un log est déjà en cours", "Ya se está grabando un log"}},
    {{"Aperte A de novo para reabrir no menu inicial", "Press A again to reopen the start menu", "Нажмите A ещё раз: начальное меню", "再按一次 A 打开启动菜单",
      "Encore A pour rouvrir le menu de départ", "Pulsa A otra vez para reabrir el menú inicial"}},
    {{"Voltando ao menu inicial...", "Going back to the start menu...", "Возврат в начальное меню...", "正在返回启动菜单...", "Retour au menu de départ...", "Volviendo al menú inicial..."}},
    {{"Aberto deste jeito, não dá para voltar", "Opened this way, it cannot go back", "При таком запуске вернуться нельзя", "以此方式启动时无法返回", "Lancé ainsi, retour impossible", "Abierto de esta forma, no se puede volver"}},
    {{"Fechando...", "Closing...", "Закрытие...", "正在关闭...", "Fermeture...", "Cerrando..."}},
    {{"Aperte A de novo para voltar ao hbmenu", "Press A again to go back to hbmenu", "Нажмите A ещё раз: выход в hbmenu", "再按一次 A 返回 hbmenu", "Encore A pour retourner à hbmenu", "Pulsa A otra vez para volver a hbmenu"}},
    {{"Cima/Baixo: pouco  Esq/Dir: muito  A: pronto", "Up/Down: little  Left/Right: big  A: done", "↑↓: понемногу  ←→: крупно  A: готово", "上下：微调  左右：大幅  A：完成",
      "Haut/Bas : un peu  G/D : beaucoup  A : ok", "Arriba/Abajo: poco  Izq/Der: mucho  A: listo"}},
    {{"Cima/Baixo: mover  Esq/Dir: mudar  B: fechar", "Up/Down: move  Left/Right: change  B: close", "↑↓: выбор  ←→: изменить  B: закрыть", "上下：选择  左右：更改  B：关闭",
      "Haut/Bas : choisir  G/D : changer  B : fermer", "Arriba/Abajo: mover  Izq/Der: valor  B: salir"}},
    {{"Segure + para pular", "Hold + to skip", "Держите +: пропуск", "按住 + 跳过", "Maintenez + : passer", "Mantén + para saltar"}},

    /* the save list */
    {{"SALVAR JOGO", "SAVE GAME", "СОХРАНИТЬ ИГРУ", "保存游戏", "SAUVEGARDER", "GUARDAR PARTIDA"}},
    {{"CARREGAR JOGO", "LOAD GAME", "ЗАГРУЗИТЬ ИГРУ", "读取游戏", "CHARGER UNE PARTIE", "CARGAR PARTIDA"}},
    {{"Substituir este save?", "Replace this save?", "Заменить это сохранение?", "覆盖此存档？", "Remplacer cette sauvegarde ?", "¿Reemplazar esta partida?"}},
    {{"Não", "No", "Нет", "否", "Non", "No"}},
    {{"Sim, substituir", "Yes, replace it", "Да, заменить", "是，覆盖", "Oui, la remplacer", "Sí, reemplazar"}},
    {{"Nenhum save encontrado", "No saves found", "Сохранений нет", "没有找到存档", "Aucune sauvegarde", "No hay partidas guardadas"}},
    {{"+ Novo save", "+ New save", "+ Новое сохранение", "+ 新存档", "+ Nouvelle sauvegarde", "+ Nueva partida"}},
    {{"Automático ", "Auto ", "Авто ", "自动 ", "Auto ", "Auto "}},
    {{"%d de %d", "%d of %d", "%d из %d", "%d / %d", "%d sur %d", "%d de %d"}},
    {{"Cima/Baixo: escolher  A: confirmar  B: voltar", "Up/Down: choose  A: confirm  B: back", "↑↓: выбор  A: подтвердить  B: назад", "上下：选择  A：确认  B：返回",
      "Haut/Bas : choisir  A : valider  B : retour", "Arriba/Abajo: elegir  A: aceptar  B: volver"}},
    {{"%d/%m/%Y %H:%M", "%Y-%m-%d %H:%M", "%d.%m.%Y %H:%M", "%Y-%m-%d %H:%M", "%d/%m/%Y %H:%M", "%d/%m/%Y %H:%M"}},

    /* the overlay: 27 cells, the names before a bar 9 */
    {{"méd", "avg", "ср.", "平均", "moy", "med"}},
    {{"Núcleo %d", "Core %d", "Ядро %d", "核心 %d", "Cœur %d", "Núcleo %d"}},
    {{"PIOR", "WORST", "ХУДШИЙ", "最慢", "PIRE", "PEOR"}},
    {{"JOGANDO", "PLAYING", "В ИГРЕ", "已玩", "EN JEU", "JUGANDO"}},
    {{"%u desenhos", "%u draws", "%u отрисовок", "%u 次绘制", "%u tracés", "%u dibujos"}},
    {{"SEM GARGALO", "NO BOTTLENECK", "ЗАПАС ЕСТЬ", "没有瓶颈", "PAS DE GOULOT", "SIN CUELLO DE BOTELLA"}},
    {{"CPU GARGALANDO", "CPU BOTTLENECK", "УПОР В CPU", "CPU 瓶颈", "CPU SATURÉ", "CPU AL LÍMITE"}},
    {{"GPU GARGALANDO", "GPU BOTTLENECK", "УПОР В GPU", "GPU 瓶颈", "GPU SATURÉ", "GPU AL LÍMITE"}},
    {{"TAREFA PRINCIPAL", "MAIN TASK", "ГЛАВНЫЙ ПОТОК", "主线程", "TÂCHE PRINCIPALE", "TAREA PRINCIPAL"}},
    {{"TAREFA DOS DESENHOS", "DRAWING TASK", "ПОТОК ОТРИСОВКИ", "绘制线程", "TÂCHE D'AFFICHAGE", "TAREA DE DIBUJO"}},
    {{"TAREFA DO VULKAN", "VULKAN TASK", "ПОТОК VULKAN", "VULKAN 线程", "TÂCHE VULKAN", "TAREA DE VULKAN"}},
    {{"GPU", "GPU", "GPU", "GPU", "GPU", "GPU"}},
    {{"LIMITE DE FPS", "FPS LIMIT", "ЛИМИТ FPS", "帧数上限", "LIMITE DE FPS", "LÍMITE DE FPS"}},

    /* the Cheats tab (hz_cheats.inc) */
    {{"Normal", "Normal", "Обычная", "正常", "Normale", "Normal"}},
    {{"CHEATS", "CHEATS", "ЧИТЫ", "作弊", "TRICHES", "TRUCOS"}},
    {{"COLE", "COLE", "КОУЛ", "科尔", "COLE", "COLE"}},
    {{"Invencível", "Invincible", "Неуязвимость", "无敌", "Invincible", "Invencible"}},
    {{"A vida do Cole nunca cai", "Cole's health never drops", "Здоровье Коула не убывает", "科尔的生命不会减少", "La vie de Cole ne baisse jamais", "La vida de Cole nunca baja"}},
    {{"Energia infinita", "Infinite energy", "Бесконечная энергия", "无限能量", "Énergie infinie", "Energía infinita"}},
    {{"A eletricidade se enche sozinha", "Electricity refills by itself", "Электричество само пополняется", "电力会自动补满", "L'électricité se recharge seule", "La electricidad se llena sola"}},
    {{"Bateria do Cole no máximo", "Cole's battery at its most", "Полная батарея Коула", "科尔电池最大", "Batterie de Cole au maximum", "Batería de Cole al máximo"}},
    {{"A barra de energia no maior tamanho", "The energy bar at its largest", "Самая длинная шкала энергии", "能量条达到最长", "La barre d'énergie à sa taille maximale", "La barra de energía en su tamaño máximo"}},
    {{"Cargas iônicas infinitas", "Infinite ionic charges", "Бесконечные ионные заряды", "无限离子充能", "Charges ioniques infinies", "Cargas iónicas infinitas"}},
    {{"Precisa ter os poderes iônicos", "You need the ionic powers", "Нужны ионные способности", "需要先拥有离子能力", "Il faut avoir les pouvoirs ioniques", "Hay que tener los poderes iónicos"}},
    {{"Super pulo", "Super jump", "Суперпрыжок", "超级跳跃", "Super saut", "Supersalto"}},
    {{"A altura do pulo", "How high Cole jumps", "Высота прыжка", "跳跃的高度", "La hauteur du saut", "La altura del salto"}},
    {{"Planar por mais tempo", "Longer glide", "Долгое парение", "滑翔更久", "Planer plus longtemps", "Planear más tiempo"}},
    {{"Ao segurar R no ar", "While holding R in the air", "Если держать R в воздухе", "在空中按住 R 时", "En tenant R en l'air", "Al mantener R en el aire"}},
    {{"Mais", "Longer", "Дольше", "更久", "Plus", "Más"}},
    {{"INIMIGOS", "ENEMIES", "ВРАГИ", "敌人", "ENNEMIS", "ENEMIGOS"}},
    {{"Derrotar com um golpe", "One-hit knockout", "Победа с одного удара", "一击击倒", "Vaincre en un coup", "Derrotar de un golpe"}},
    {{"Só vale para os golpes do Cole", "Only for Cole's own hits", "Только для ударов Коула", "只对科尔的攻击有效", "Seulement pour les coups de Cole", "Solo para los golpes de Cole"}},
    {{"Velocidade dos inimigos", "Enemy speed", "Скорость врагов", "敌人速度", "Vitesse des ennemis", "Velocidad de los enemigos"}},
    {{"Vale também para quem anda na rua", "People in the street too", "Также и для прохожих", "对街上的行人也有效", "Aussi pour les passants", "También para la gente de la calle"}},
    {{"Parados", "Frozen", "Стоят", "静止", "Figés", "Quietos"}},
    {{"Inimigos não atacam", "Enemies hold fire", "Враги не атакуют", "敌人不攻击", "Les ennemis n'attaquent pas", "Los enemigos no atacan"}},
    {{"Torres e alguns de missão ainda atacam", "Turrets and some mission enemies still do", "Турели и часть врагов в миссиях атакуют", "炮塔和部分任务敌人仍会攻击", "Sauf tourelles et certains en mission", "Las torretas y algunos de misión sí atacan"}},
    {{"PODERES", "POWERS", "СПОСОБНОСТИ", "能力", "POUVOIRS", "PODERES"}},
    {{"Liberar todos os poderes", "Unlock all powers", "Открыть все способности", "解锁全部能力", "Débloquer tous les pouvoirs", "Todos los poderes"}},
    {{"Fica no save. Copie o save antes", "It stays in the save. Copy the save first", "Останется в сохранении. Сделайте копию", "会写入存档，请先备份存档", "Reste dans la sauvegarde. Copiez-la avant", "Queda en la partida. Cópiala antes"}},
    {{"Poderes dos dois lados", "Powers of both sides", "Силы обеих сторон", "双方阵营的能力", "Pouvoirs des deux camps", "Poderes de los dos lados"}},
    {{"Herói e vilão juntos, com qualquer karma", "Hero and evil together, at any karma", "Герой и злодей вместе при любой карме", "英雄和恶人能力可同时使用", "Héros et vilain, quel que soit le karma", "Héroe y villano juntos, con cualquier karma"}},
    {{"Ganhar XP", "Add XP", "Получить XP", "获得 XP", "Gagner des XP", "Ganar XP"}},
    {{"Esq/Dir: quanto  A: ganhar. Fica no save", "Left/Right: amount  A: add. Stays in the save", "←→: сколько  A: получить. Идёт в сохранение", "左右：数量  A：获得，会写入存档", "Gauche/Droite : combien  A : gagner", "Izq/Der: cuánto  A: ganar. Queda guardado"}},
    {{"KARMA", "KARMA", "КАРМА", "善恶值", "KARMA", "KARMA"}},
    {{"Nível de karma", "Karma rank", "Уровень кармы", "善恶等级", "Rang de karma", "Rango de karma"}},
    {{"Escolha e aperte A. Fica no save", "Choose, then press A. Stays in the save", "Выберите и нажмите A. Идёт в сохранение", "选好后按 A，会写入存档", "Choisissez, puis A. Reste sauvegardé", "Elige y pulsa A. Queda en la partida"}},
    {{"Herói", "Hero", "Герой", "英雄", "Héros", "Héroe"}},
    {{"Campeão", "Champion", "Чемпион", "勇士", "Champion", "Campeón"}},
    {{"Guardião", "Guardian", "Страж", "守护者", "Gardien", "Guardián"}},
    {{"Neutro", "Neutral", "Нейтрал", "中立", "Neutre", "Neutral"}},
    {{"Bandido", "Thug", "Бандит", "暴徒", "Voyou", "Matón"}},
    {{"Fora da lei", "Outlaw", "Преступник", "逃犯", "Hors-la-loi", "Forajido"}},
    {{"Infame", "Infamous", "Злодей", "恶名昭彰", "Infâme", "Infame"}},
    {{"Travar o karma", "Lock karma", "Закрепить карму", "锁定善恶值", "Bloquer le karma", "Fijar el karma"}},
    {{"O karma só anda para o lado escolhido", "Karma only moves to the chosen side", "Карма меняется только в одну сторону", "善恶值只向所选一方变化", "Le karma ne va que du côté choisi", "El karma solo va hacia el lado elegido"}},
    {{"Só herói", "Hero only", "Только герой", "仅英雄", "Héros seul", "Solo héroe"}},
    {{"Só vilão", "Evil only", "Только злодей", "仅恶人", "Vilain seul", "Solo villano"}},
    {{"Multiplicar o karma", "Karma multiplier", "Множитель кармы", "善恶值倍数", "Multiplier le karma", "Multiplicar el karma"}},
    {{"Cada ação vale mais karma", "Each action counts for more karma", "Каждый поступок даёт больше кармы", "每个行为获得更多善恶值", "Chaque action donne plus de karma", "Cada acción vale más karma"}},
    {{"XP por ponto de karma", "XP per karma point", "XP за очко кармы", "每点善恶值的 XP", "XP par point de karma", "XP por punto de karma"}},
    {{"Ganhar karma também dá XP", "Gaining karma also gives XP", "Карма даёт ещё и XP", "获得善恶值时也获得 XP", "Gagner du karma donne aussi des XP", "Ganar karma también da XP"}},
    {{"Ganhar karma de herói", "Add hero karma", "Карма героя", "获得英雄值", "Gagner du karma de héros", "Ganar karma de héroe"}},
    {{"Ganhar karma de vilão", "Add evil karma", "Карма злодея", "获得恶人值", "Gagner du karma de vilain", "Ganar karma de villano"}},
    {{"RAIO E VOO (PATCHES DE L_)", "LIGHTNING AND FLIGHT (PATCHES BY L_)", "МОЛНИИ И ПОЛЁТ (ПАТЧИ L_)", "闪电与飞行（L_ 的补丁）", "ÉCLAIRS ET VOL (PATCHES DE L_)", "RAYO Y VUELO (PARCHES DE L_)"}},
    {{"Raio preto", "Black lightning", "Чёрная молния", "黑色闪电", "Éclairs noirs", "Rayo negro"}},
    {{"Só muda a aparência do raio", "Only changes how lightning looks", "Меняет только вид молний", "只改变闪电的外观", "Change seulement l'aspect des éclairs", "Solo cambia el aspecto del rayo"}},
    {{"Voar com os propulsores", "Fly with the thrusters", "Полёт на ускорителях", "推进器飞行", "Voler avec les propulseurs", "Volar con los propulsores"}},
    {{"No ar, com R: o botão de pular sobe", "In the air, holding R: jump climbs", "В воздухе с R: кнопка прыжка поднимает", "空中按住 R：跳跃键上升", "En l'air, avec R : sauter fait monter", "En el aire, con R: el botón de saltar sube"}},
    {{"Rápido", "Fast", "Быстро", "快速", "Rapide", "Rápido"}},
    {{"Velocidade ao planar", "Glide speed", "Скорость парения", "滑翔速度", "Vitesse en planant", "Velocidad al planear"}},
    {{"Precisa da melhoria dos propulsores", "Needs a thrusters upgrade", "Нужно улучшение ускорителей", "需要推进器升级", "Il faut une amélioration des propulseurs", "Necesita la mejora de los propulsores"}},
    {{"LOCAIS SALVOS", "SAVED SPOTS", "СОХРАНЁННЫЕ МЕСТА", "已保存的地点", "LIEUX ENREGISTRÉS", "LUGARES GUARDADOS"}},
    {{"Local", "Spot", "Место", "地点", "Lieu", "Lugar"}},
    {{"Para onde ir", "Where to go", "Куда отправиться", "要去的地方", "Où aller", "Adónde ir"}},
    {{"Torre da catedral", "Cathedral spire", "Шпиль собора", "大教堂尖塔", "Flèche de la cathédrale", "Torre de la catedral"}},
    {{"Telhado da catedral", "Cathedral roof", "Крыша собора", "大教堂屋顶", "Toit de la cathédrale", "Tejado de la catedral"}},
    {{"Ir para o local", "Go to the spot", "Переместиться туда", "前往该地点", "Aller à ce lieu", "Ir al lugar"}},
    {{"Com o Cole em pé, fora de missão", "With Cole standing, outside missions", "Когда Коул стоит и нет миссии", "科尔站立且不在任务中时", "Cole debout, hors mission", "Con Cole de pie, fuera de misión"}},
    {{"Salvar este local", "Save this spot", "Запомнить это место", "保存当前地点", "Enregistrer ce lieu", "Guardar este lugar"}},
    {{"Guarda onde o Cole está agora", "Keeps where Cole is now", "Запоминает, где сейчас Коул", "记住科尔现在的位置", "Garde l'endroit où est Cole", "Guarda dónde está Cole ahora"}},
    {{"OPÇÕES", "OPTIONS", "ОПЦИИ", "选项", "OPTIONS", "OPCIONES"}},
    {{"Lembrar cheats", "Remember cheats", "Запоминать читы", "记住作弊", "Retenir les triches", "Recordar los trucos"}},
    {{"Liga de novo os mesmos na próxima vez", "The same ones come on next time", "В следующий раз включит те же", "下次自动开启相同的作弊", "Les mêmes seront actifs la prochaine fois", "La próxima vez se activan los mismos"}},
    {{"Desligar todos os cheats", "All cheats off", "Выключить все читы", "关闭全部作弊", "Désactiver toutes les triches", "Desactivar todos los trucos"}},
    {{"O que já foi para o save continua lá", "What went into the save stays there", "Сохранённое уже не отменить", "已写入存档的内容会保留", "Ce qui est déjà sauvegardé reste", "Lo que ya está guardado se queda"}},
    {{"CHEATS LIGADOS: %d", "CHEATS ON: %d", "ЧИТЫ ВКЛЮЧЕНЫ: %d", "已开启作弊：%d", "TRICHES ACTIVES : %d", "TRUCOS ACTIVOS: %d"}},
    {{"Não deu agora", "Not possible right now", "Сейчас нельзя", "现在无法执行", "Impossible pour l'instant", "Ahora no se puede"}},
    {{"Só com o Cole em jogo", "Only while playing", "Только во время игры", "仅在游戏中可用", "Seulement en jeu", "Solo durante la partida"}},
    {{"Não existe nesta montagem", "Not in this build", "Нет в этой сборке", "此版本没有该功能", "Absent de cette version", "No está en esta versión"}},
    {{"Esq/Dir: mudar  A: ligar  L: ajustes  B: sair", "Left/Right: change  L: settings  B: close", "←→: изменить  A: вкл.  L: настройки  B: выход", "左右：更改  A：开启  L：设置  B：关闭", "G/D : changer  A : activer  L : réglages", "Izq/Der: cambiar  L: ajustes  B: cerrar"}},
    {{"Fica no save. Aperte A de novo", "Stays in the save. Press A again", "Идёт в сохранение. Ещё раз A", "会写入存档，再按一次 A", "Reste sauvegardé. Appuyez encore sur A", "Queda en la partida. Pulsa A otra vez"}},
    {{"Todos desligados", "All off", "Все выключены", "已全部关闭", "Toutes désactivées", "Todos desactivados"}},
    {{"Feito", "Done", "Готово", "完成", "Fait", "Hecho"}},
    /* the notes at the bottom: 39 cells */
    {{"FONTE EXTERNA: MODO DOCKED LIGADO", "EXTERNAL POWER: DOCKED MODE ON", "ВНЕШНЕЕ ПИТАНИЕ: РЕЖИМ ДОКА ВКЛ.", "外接电源：底座模式已开启", "SECTEUR : MODE DOCKÉ ACTIVÉ", "CORRIENTE: MODO DOCK ACTIVADO"}},
    {{"SEM FONTE EXTERNA: MODO PORTÁTIL", "NO EXTERNAL POWER: HANDHELD MODE", "БЕЗ ПИТАНИЯ: ПОРТАТИВНЫЙ РЕЖИМ", "无外接电源：掌机模式", "SANS SECTEUR : MODE PORTABLE", "SIN CORRIENTE: MODO PORTÁTIL"}},
    {{"SEM CARREGADOR: ABRA DE NOVO PARA MAIS FPS", "NO CHARGER: REOPEN FOR MORE FPS", "БЕЗ ЗАРЯДКИ: ПЕРЕЗАПУСТИТЕ ИГРУ", "无外接电源：重新打开游戏，帧数更高", "SANS CHARGEUR : RELANCEZ LE JEU", "SIN CARGADOR: REABRE PARA MÁS FPS"}},
    {{"BATERIA BAIXA: DESEMPENHO REDUZIDO", "LOW BATTERY: REDUCED PERFORMANCE", "МАЛО ЗАРЯДА: СКОРОСТЬ СНИЖЕНА", "电量低：性能已降低", "BATTERIE FAIBLE : PERFORMANCES RÉDUITES", "BATERÍA BAJA: RENDIMIENTO REDUCIDO"}},
    {{"CONSOLE QUENTE: DESEMPENHO REDUZIDO", "CONSOLE HOT: REDUCED PERFORMANCE", "КОНСОЛЬ ГОРЯЧАЯ: СКОРОСТЬ СНИЖЕНА", "主机过热：性能已降低", "CONSOLE CHAUDE : PERFORMANCES RÉDUITES", "CONSOLA CALIENTE: RENDIMIENTO REDUCIDO"}},
    {{"LOG 1/2: GRAVANDO, FALTAM %2d S", "LOG 1/2: RECORDING, %2d S LEFT", "ЛОГ 1/2: ЗАПИСЬ, ОСТАЛОСЬ %2d С", "日志 1/2：录制中，还剩 %2d 秒", "LOG 1/2 : ENREGISTREMENT, RESTE %2d S", "LOG 1/2: GRABANDO, FALTAN %2d S"}},
    {{"LOG 2/2: ANALISANDO, FALTAM %2d S", "LOG 2/2: ANALYSING, %2d S LEFT", "ЛОГ 2/2: АНАЛИЗ, ОСТАЛОСЬ %2d С", "日志 2/2：分析中，还剩 %2d 秒", "LOG 2/2 : ANALYSE, RESTE %2d S", "LOG 2/2: ANALIZANDO, FALTAN %2d S"}},
    {{"LOG PRONTO! JÁ PODE PARAR", "LOG DONE! YOU CAN STOP NOW", "ЛОГ ГОТОВ! МОЖНО ОСТАНОВИТЬСЯ", "日志完成！可以停止了", "LOG PRÊT ! VOUS POUVEZ ARRÊTER", "¡LOG LISTO! YA PUEDES PARAR"}},
    {{"LOG: NÃO CONSEGUI GRAVAR", "LOG: COULD NOT WRITE IT", "ЛОГ: НЕ УДАЛОСЬ ЗАПИСАТЬ", "日志：无法写入", "LOG : ÉCHEC DE L'ÉCRITURE", "LOG: NO SE PUDO GUARDAR"}},
    {{"LOG: VAI COMEÇAR", "LOG: ABOUT TO START", "ЛОГ: СЕЙЧАС НАЧНЁТСЯ", "日志：即将开始", "LOG : ÇA VA COMMENCER", "LOG: VA A EMPEZAR"}},
    {{"LOG: SALVANDO...", "LOG: SAVING...", "ЛОГ: СОХРАНЕНИЕ...", "日志：正在保存...", "LOG : ENREGISTREMENT...", "LOG: GUARDANDO..."}},
};

/* The start menu only. */
static const line s_start[] = {
    {{"GRÁFICOS", "GRAPHICS", "ГРАФИКА", "图形", "GRAPHISMES", "GRÁFICOS"}},
    {{"JOGO", "GAME", "ИГРА", "游戏", "JEU", "JUEGO"}},
    {{"AVANÇADO", "ADVANCED", "ПОДРОБНО", "高级", "AVANCÉ", "AVANZADO"}},
    {{"INICIAR O JOGO", "START THE GAME", "НАЧАТЬ ИГРУ", "开始游戏", "LANCER LE JEU", "INICIAR EL JUEGO"}},
    {{"Restaurar o padrão", "Restore defaults", "Сбросить всё", "恢复默认", "Valeurs par défaut", "Restablecer todo"}},
    {{"Sair para o hbmenu", "Exit to hbmenu", "Выйти в hbmenu", "退出到 hbmenu", "Quitter vers hbmenu", "Salir a hbmenu"}},
    {{"começa sozinho em %d s", "starts by itself in %d s", "запуск через %d с", "%d 秒后自动开始", "démarre seul dans %d s", "empieza solo en %d s"}},
    {{"Toque ou aperte um botão para ficar aqui", "Touch or press a button to stay here", "Нажмите что-нибудь, чтобы остаться", "触摸或按任意键留在这里", "Touchez ou appuyez pour rester ici", "Toca o pulsa un botón para quedarte aquí"}},
    {{"Escolher", "Choose", "Выбор", "选择", "Choisir", "Elegir"}},
    {{"Mudar", "Change", "Изменить", "更改", "Changer", "Cambiar"}},
    {{"Confirmar", "Confirm", "ОК", "确认", "Valider", "Aceptar"}},
    {{"Abas", "Tabs", "Разделы", "切换页", "Onglets", "Pestañas"}},
    {{"Iniciar", "Start", "Начать", "开始", "Lancer", "Iniciar"}},
    {{"CARREGANDO", "LOADING", "ЗАГРУЗКА", "加载中", "CHARGEMENT", "CARGANDO"}},
    {{"Abre o jogo com as opções escolhidas", "Opens the game with the options chosen here", "Запустить игру с выбранными настройками", "以所选设置启动游戏", "Lance le jeu avec les options choisies", "Abre el juego con las opciones elegidas"}},
    {{"Volta todas as opções ao padrão do port", "Puts every option back to the port's default", "Вернуть все настройки порта к исходным", "将所有选项恢复为默认值", "Remet toutes les options par défaut", "Devuelve todas las opciones a su valor predeterminado"}},
    {{"Volta ao hbmenu sem abrir o jogo", "Goes back to hbmenu without opening the game", "Вернуться в hbmenu, не запуская игру", "不启动游戏，返回 hbmenu", "Retourne à hbmenu sans lancer le jeu", "Vuelve a hbmenu sin abrir el juego"}},
    {{"Tudo no padrão. Escolha INICIAR para gravar.", "Everything is at its default. Choose START to save it.", "Всё сброшено. Нажмите НАЧАТЬ, чтобы сохранить.", "已全部恢复默认，选择开始即可保存。",
      "Tout est par défaut. Choisissez LANCER pour enregistrer.", "Todo está predeterminado. Elige INICIAR para guardarlo."}},
    {{"Não consegui gravar: as escolhas valem só para esta vez", "Could not save: these choices only count this time", "Не удалось сохранить: настройки только на этот раз", "无法保存：设置仅本次有效",
      "Échec de l'enregistrement : valable cette fois seulement", "No se pudo guardar: las opciones solo valen esta vez"}},
    {{"Aperte qualquer botão para ficar aqui.", "Press any button to stay here.", "", "", "Appuyez sur un bouton pour rester ici.", "Pulsa cualquier botón para quedarte aquí."}},   /* the text menu, which has no Russian or Chinese letters */
    {{"Cima/Baixo: escolher   Esquerda/Direita: mudar   L/R: abas   A: confirmar   +: iniciar", "Up/Down: choose   Left/Right: change   L/R: tabs   A: confirm   +: start", "", "",
      "Haut/Bas : choisir  G/D : changer  L/R : onglets  A : valider  + : lancer", "Arriba/Abajo: elegir   Izq/Der: cambiar   L/R: pestañas   A: aceptar   +: iniciar"}},

    /* what each picture mode is */
    {{"Modo gráfico", "Graphics mode", "Режим графики", "图形模式", "Mode graphique", "Modo gráfico"}},
    {{"Desempenho", "Performance", "Производительность", "性能", "Performances", "Rendimiento"}},
    {{"Avançado", "Advanced", "Подробно", "高级", "Avancé", "Avanzado"}},
    {{"Seus ajustes", "Your settings", "Свои настройки", "自定义设置", "Vos réglages", "Tus ajustes"}},
    {{"Equilibrado (teste)", "Balanced (test)", "Баланс (тест)", "均衡（测试）", "Équilibré (test)", "Equilibrado (prueba)"}},
    {{"Qualidade (teste)", "Quality (test)", "Качество (тест)", "画质（测试）", "Qualité (test)", "Calidad (prueba)"}},
    {{"Já vem pronto. É o mais leve e o mais testado", "Ready to play. The lightest and the most tested one", "Всё уже настроено. Самый лёгкий и проверенный режим", "开箱即用，最轻便、测试最充分的模式",
      "Déjà réglé. Le plus léger et le plus testé", "Ya viene listo. Es el más ligero y el más probado"}},
    {{"1080p, 40 fps, com VRR. Sem carregador, abre em Desempenho", "1080p, 40 fps, with VRR. No charger: starts in Performance", "1080p, 40 fps, с VRR. Без зарядки: быстрый режим", "1080p，40 fps，开启 VRR；未充电时以性能模式启动",
      "1080p, 40 fps, avec VRR. Sans chargeur : Performances", "1080p, 40 fps, con VRR. Sin cargador: Rendimiento"}},
    {{"1080p, 30 fps, a imagem mais bonita. Sem carregador, abre em Desempenho", "1080p, 30 fps, the best picture. No charger: starts in Performance", "1080p, 30 fps, лучшая картинка. Без зарядки: быстрый режим", "1080p，30 fps，画质最好；未充电时以性能模式启动",
      "1080p, 30 fps, la plus belle image. Sans chargeur : Performances", "1080p, 30 fps, la mejor imagen. Sin cargador: Rendimiento"}},
    {{"1080p, com carregador", "1080p, on the charger", "1080p, с зарядкой", "1080p（充电时）", "1080p, avec chargeur", "1080p, con cargador"}},
    {{"Sem carregador: abrindo no modo Desempenho", "No charger: starting in Performance mode", "Без зарядки: запуск в режиме производительности", "未充电：以性能模式启动",
      "Sans chargeur : lancement en mode Performances", "Sin cargador: se abre en modo Rendimiento"}},
    {{"Mudar qualquer coisa nesta aba troca o modo gráfico para Avançado", "Changing anything here switches the graphics mode to Advanced", "Любое изменение здесь включает режим «Подробно»", "更改此页的任何设置都会切换到高级模式",
      "Tout changement ici fait passer le mode graphique en Avancé", "Cambiar algo en esta sección pasa el modo gráfico a Avanzado"}},
    {{"Melhor para jogar no dia a dia: a imagem mais fluida.", "Best for everyday play: the smoothest picture.", "Лучше всего для обычной игры: самая плавная картинка.", "最适合日常游玩：画面最流畅。",
      "Idéal pour jouer au quotidien : l'image la plus fluide.", "Lo mejor para jugar a diario: la imagen más fluida."}},
    {{"Melhor para quem quer imagem nítida e movimento liso. Ainda em teste.", "Best for a sharp picture with smooth motion. Still being tested.", "Для чёткой картинки и плавного движения. Ещё тестируется.", "适合想要清晰画面和顺滑动作的玩家，仍在测试中。",
      "Pour une image nette et des mouvements fluides. Encore en test.", "Para quien quiere imagen nítida y movimiento suave. Aún en pruebas."}},
    {{"Melhor para admirar a cidade, sem pressa. Ainda em teste.", "Best for enjoying the city at an easy pace. Still being tested.", "Чтобы любоваться городом без спешки. Ещё тестируется.", "适合慢慢欣赏城市，仍在测试中。",
      "Pour admirer la ville sans se presser. Encore en test.", "Lo mejor para admirar la ciudad, sin prisa. Aún en pruebas."}},
    {{"O que você escolheu na aba Avançado ou no menu do jogo.", "What you chose in Advanced or in the game's menu.", "То, что вы выбрали в «Подробно» или в меню игры.", "您在高级页或游戏内菜单中选择的设置。",
      "Vos choix de la section Avancé ou du menu du jeu.", "Lo que elegiste en la sección Avanzado o en el menú del juego."}},
    {{"Resolução", "Resolution", "Разрешение", "分辨率", "Résolution", "Resolución"}},
    {{"%dp", "%dp", "%dp", "%dp", "%dp", "%dp"}},
    {{"%dp, na tela %sp", "%dp, shown at %sp", "%dp, вывод %sp", "%dp，输出 %sp", "%dp, affiché en %sp", "%dp, mostrada a %sp"}},
    {{"Quadros", "Frame rate", "Частота", "帧数", "Fluidité", "Cuadros"}},
    {{"até %s fps", "up to %s fps", "до %s fps", "最高 %s fps", "jusqu'à %s fps", "hasta %s fps"}},
    {{"sem limite", "no limit", "без лимита", "无上限", "sans limite", "sin límite"}},
    {{"Tela", "Screen", "Экран", "屏幕", "Écran", "Pantalla"}},
    {{"60 Hz", "60 Hz", "60 Гц", "60 Hz", "60 Hz", "60 Hz"}},
    {{"120 Hz com VRR", "120 Hz with VRR", "120 Гц с VRR", "120 Hz，VRR", "120 Hz avec VRR", "120 Hz con VRR"}},
    {{"Contornos", "Edges", "Контуры", "边缘", "Contours", "Contornos"}},
    {{"sem suavização", "not smoothed", "без сглаживания", "无抗锯齿", "sans lissage", "sin suavizar"}},
    {{"suavizados (%s)", "smoothed (%s)", "сглажены (%s)", "抗锯齿（%s）", "lissés (%s)", "suavizados (%s)"}},
    {{"Sombras", "Shadows", "Тени", "阴影", "Ombres", "Sombras"}},
    {{"completas", "full", "полные", "完整", "complètes", "completas"}},
    {{"completas e suaves", "full and soft", "полные и мягкие", "完整且柔和", "complètes et douces", "completas y suaves"}},
    {{"reduzidas", "reduced", "урезаны", "已削减", "réduites", "reducidas"}},
    {{"Ao longe", "Far away", "Вдали", "远景", "Au loin", "A lo lejos"}},
    {{"detalhe total", "full detail", "все детали", "完整细节", "tous les détails", "detalle total"}},
    {{"quase tudo visível", "nearly all visible", "видно почти всё", "几乎全部可见", "presque tout visible", "casi todo visible"}},
    {{"objetos pequenos somem", "small objects hidden", "мелочь скрыта", "隐藏小物体", "petits objets masqués", "sin objetos pequeños"}},
    {{"objetos mais simples", "simpler objects", "упрощённые объекты", "物体简化", "objets simplifiés", "objetos más simples"}},
    {{"Pessoas e carros", "People and cars", "Люди и машины", "行人和车辆", "Passants, voitures", "Gente y coches"}},
    {{"%d%% e %d%%", "%d%% and %d%%", "%d%% и %d%%", "%d%% 和 %d%%", "%d%% et %d%%", "%d%% y %d%%"}},
    {{"todos", "all of them", "все", "全部", "tous", "todos"}},

    {{"Simples: só fps. Médio: fps, tempo do quadro e tempo de jogo. Completo: tudo", "Simple: fps only. Medium: fps, frame time and play time. Full: everything", "Простой: только fps. Средний: ещё время кадра и игры. Полный: всё",
      "简单：仅帧数。中等：帧数、帧时间、游玩时间。完整：全部", "Simple : fps. Moyen : fps, temps d'image et de jeu. Complet : tout", "Simple: solo fps. Medio: fps, tiempo de cuadro y de juego. Completo: todo"}},

    /* JOGO */
    {{"Idioma do menu", "Menu language", "Язык меню", "菜单语言", "Langue du menu", "Idioma del menú"}},
    {{"Automático", "Automatic", "Автоматически", "自动", "Automatique", "Automático"}},
    {{"Português", "Português", "Português", "Português", "Português", "Português"}},
    {{"English", "English", "English", "English", "English", "English"}},
    {{"Русский", "Русский", "Русский", "Русский", "Русский", "Русский"}},
    {{"中文", "中文", "中文", "中文", "中文", "中文"}},
    {{"Français", "Français", "Français", "Français", "Français", "Français"}},
    {{"Español", "Español", "Español", "Español", "Español", "Español"}},
    {{"Automático segue o idioma do console. Vale para os menus do port", "Automatic follows the console's language. For the port's own menus", "«Автоматически» — как в консоли. Только для меню порта", "自动即跟随主机语言，仅影响移植版菜单",
      "Automatique suit la langue de la console. Pour les menus du portage", "Automático sigue el idioma de la consola. Vale para los menús del port"}},
    {{"Dublagem", "Voices", "Озвучка", "语音", "Voix", "Voces"}},
    {{"Do console", "The console's", "Как в консоли", "跟随主机", "Celle de la console", "El de la consola"}},
    {{"Português (Brasil)", "Portuguese (Brazil)", "Португальский (Браз.)", "葡萄牙语（巴西）", "Portugais (Brésil)", "Portugués (Brasil)"}},
    {{"Inglês", "English", "Английский", "英语", "Anglais", "Inglés"}},
    {{"Espanhol (latino)", "Spanish (Latin America)", "Испанский (Лат. Ам.)", "西班牙语（拉美）", "Espagnol (latino)", "Español (Latinoamérica)"}},
    {{"Espanhol (Espanha)", "Spanish (Spain)", "Испанский (Испания)", "西班牙语（西班牙）", "Espagnol (Espagne)", "Español (España)"}},
    {{"Francês", "French", "Французский", "法语", "Français", "Francés"}},
    {{"Italiano", "Italian", "Итальянский", "意大利语", "Italien", "Italiano"}},
    {{"Alemão", "German", "Немецкий", "德语", "Allemand", "Alemán"}},
    {{"Português (Portugal)", "Portuguese (Portugal)", "Португальский (Порт.)", "葡萄牙语（葡萄牙）", "Portugais (Portugal)", "Portugués (Portugal)"}},
    {{"Japonês", "Japanese", "Японский", "日语", "Japonais", "Japonés"}},
    {{"O idioma das vozes e das cutscenes", "The language of the voices and the cutscenes", "Язык голосов и роликов", "语音和过场动画的语言", "La langue des voix et des cinématiques", "El idioma de las voces y las cinemáticas"}},
    {{"Legendas e menus", "Subtitles and menus", "Субтитры и меню", "字幕和游戏菜单", "Sous-titres et menus", "Subtítulos y menús"}},
    {{"Pode ser diferente da dublagem", "Can be different from the voices", "Может отличаться от озвучки", "可以与语音不同", "Peut être différente des voix", "Puede ser distinto del de las voces"}},
    {{"Pular cutscenes com +", "Skip cutscenes with +", "Пропуск роликов: +", "用 + 跳过过场动画", "Passer les scènes avec +", "Saltar cinemáticas con +"}},
    {{"Segure + por um segundo durante um vídeo", "Hold + for one second during a video", "Удерживайте + одну секунду во время ролика", "播放视频时按住 + 一秒", "Maintenez + une seconde pendant une vidéo", "Mantén + un segundo durante un vídeo"}},
    {{"Vibração", "Rumble", "Вибрация", "振动", "Vibration", "Vibración"}},
    {{"Fraca", "Weak", "Слабая", "弱", "Faible", "Débil"}},
    {{"Força da vibração dos controles", "How strong the controllers rumble", "Сила вибрации контроллеров", "手柄的振动强度", "Force de vibration des manettes", "Fuerza de la vibración de los mandos"}},
    {{"Som do menu", "Menu sound", "Звук меню", "菜单声音", "Son du menu", "Sonido del menú"}},
    {{"Chuva e trovões baixinhos aqui no menu inicial", "Quiet rain and thunder here in the start menu", "Тихий дождь и гром в этом меню", "启动菜单中的轻微雨声和雷声", "Pluie et tonnerre discrets dans ce menu", "Lluvia y truenos bajitos aquí en el menú inicial"}},

    /* AVANÇADO */
    {{"Resolução interna", "Internal resolution", "Внутреннее разрешение", "内部分辨率", "Résolution interne", "Resolución interna"}},
    {{"540p (teste)", "540p (test)", "540p (тест)", "540p（测试）", "540p (test)", "540p (prueba)"}},
    {{"Menor = mais fps e menos nitidez. Acima de 720p ainda é teste", "Lower = more fps, less sharp. Above 720p is still a test", "Меньше = выше fps, но не так чётко. Выше 720p — тест", "越低帧数越多但越模糊，高于 720p 仍在测试",
      "Plus bas = plus de fps, moins net. Au-delà de 720p : en test", "Menos = más fps y menos nitidez. Por encima de 720p aún es prueba"}},
    {{"Resolução na bateria", "Resolution on battery", "Разрешение от батареи", "使用电池时的分辨率", "Résolution sur batterie", "Resolución con batería"}},
    {{"Sem fonte externa, o console segura a placa de vídeo. Vale para 720p", "Without external power the console holds the GPU back. For 720p only", "Без внешнего питания консоль ограничивает GPU. Только для 720p", "无外接电源时主机会限制 GPU。仅对 720p 有效", "Sans alimentation externe, la console bride le GPU. Pour le 720p", "Sin corriente externa, la consola frena la GPU. Solo para 720p"}},
    {{"720p (540p na bateria)", "720p (540p on battery)", "720p (540p от батареи)", "720p（电池时 540p）", "720p (540p sur batterie)", "720p (540p con batería)"}},
    {{"docked com fonte externa", "docked on external power", "как в доке, от питания", "外接电源时为底座模式", "mode docké sur secteur", "modo dock con corriente"}},
    {{"540p (padrão)", "540p (default)", "540p (по умолч.)", "540p（默认）", "540p (par défaut)", "540p (por defecto)"}},
    {{"A mesma", "The same", "То же", "相同", "La même", "La misma"}},
    {{"Saída na tela", "Screen output", "Вывод на экран", "屏幕输出", "Sortie à l'écran", "Salida en pantalla"}},
    {{"720p (padrão)", "720p (default)", "720p (по умолч.)", "720p（默认）", "720p (par défaut)", "720p (por defecto)"}},
    {{"1080p, com FSR (teste)", "1080p, with FSR (test)", "1080p, с FSR (тест)", "1080p，FSR（测试）", "1080p, avec FSR (test)", "1080p, con FSR (prueba)"}},
    {{"Em 1080p, o FSR amplia a resolução interna. Pesa na placa de vídeo", "At 1080p, FSR enlarges the internal resolution. Heavier on the GPU", "В 1080p FSR увеличивает внутреннее разрешение. Нагружает GPU", "1080p 时由 FSR 放大内部分辨率，GPU 负担更重",
      "En 1080p, le FSR agrandit l'image interne. Plus lourd pour le GPU", "A 1080p, el FSR amplía la resolución interna. Exige más a la GPU"}},
    {{"120 Hz com VRR (padrão)", "120 Hz with VRR (default)", "120 Гц с VRR (по умолч.)", "120 Hz，VRR（默认）", "120 Hz avec VRR (par défaut)", "120 Hz con VRR (por defecto)"}},
    {{"Com VRR, a tela acompanha o fps do jogo. No dock, depende da sua TV", "With VRR the screen follows the game's fps. In the dock it depends on your TV", "С VRR экран подстраивается под fps игры. В доке зависит от телевизора", "VRR 让屏幕跟随游戏帧数，底座模式取决于电视",
      "Avec le VRR, l'écran suit les fps du jeu. Sur le dock, selon votre télé", "Con VRR, la pantalla sigue los fps del juego. En el dock, depende de tu tele"}},
    {{"Suavização", "Anti-aliasing", "Сглаживание", "抗锯齿", "Lissage", "Antialiasing"}},
    {{"FXAA", "FXAA", "FXAA", "FXAA", "FXAA", "FXAA"}},
    {{"SMAA", "SMAA", "SMAA", "SMAA", "SMAA", "SMAA"}},
    {{"SMAA é melhor e um pouco mais pesada", "SMAA looks better and is a little heavier", "SMAA лучше, но чуть тяжелее", "SMAA 效果更好，稍耗性能", "SMAA est plus beau et un peu plus lourd", "SMAA es mejor y un poco más pesado"}},
    {{"1 nível", "1 level", "1 уровень", "1 级", "1 niveau", "1 nivel"}},
    {{"2 níveis", "2 levels", "2 уровня", "2 级", "2 niveaux", "2 niveles"}},
    {{"Completas (padrão)", "Full (default)", "Полные (по умолч.)", "完整（默认）", "Complètes (par défaut)", "Completas (por defecto)"}},
    {{"Completas deixam a luz no rosto do Cole certa, mas custam fps", "Full gets the light on Cole's face right, but costs fps", "С полными свет на лице Коула верный, но fps ниже", "完整阴影让科尔脸部光照正确，但会降低帧数",
      "Complètes : lumière correcte sur le visage de Cole, mais moins de fps", "Completas corrige la luz en la cara de Cole, pero cuesta fps"}},
    {{"Nenhuma (padrão)", "None (default)", "Нет (по умолч.)", "无（默认）", "Aucune (par défaut)", "Ninguna (por defecto)"}},
    {{"Média", "Medium", "Средне", "中", "Moyenne", "Media"}},
    {{"Alta", "High", "Сильно", "高", "Élevée", "Alta"}},
    {{"Muito alta", "Very high", "Очень сильно", "很高", "Très élevée", "Muy alta"}},
    {{"Mais redução, mais fps e objetos mais simples ao longe", "More reduction, more fps and simpler objects far away", "Больше упрощения: выше fps, проще объекты вдали", "削减越多，帧数越高，远处物体越简单", "Plus de réduction, plus de fps, objets lointains plus simples", "Más reducción, más fps y objetos más simples a lo lejos"}},
    {{"Pedestres", "Pedestrians", "Пешеходы", "行人", "Piétons", "Peatones"}},
    {{"Menos gente na rua, mais fps", "Fewer people in the street, more fps", "Меньше людей на улице, выше fps", "街上行人越少，帧数越高", "Moins de monde dans la rue, plus de fps", "Menos gente en la calle, más fps"}},
    {{"Trânsito", "Traffic", "Транспорт", "车流", "Circulation", "Tráfico"}},
    {{"Sem carros", "No cars", "Без машин", "没有车辆", "Sans voitures", "Sin coches"}},
    {{"Menos carros, mais fps", "Fewer cars, more fps", "Меньше машин, выше fps", "车辆越少，帧数越高", "Moins de voitures, plus de fps", "Menos coches, más fps"}},
    {{"Texturas na memória", "Textures in memory", "Текстуры в памяти", "内存中的纹理", "Textures en mémoire", "Texturas en memoria"}},
    {{"4096 (padrão)", "4096 (default)", "4096 (по умолч.)", "4096（默认）", "4096 (par défaut)", "4096 (por defecto)"}},
    {{"Mais RAM em uso, menos recarga de texturas", "More RAM in use, fewer textures loaded again", "Больше памяти, меньше повторных загрузок текстур", "占用更多内存，减少纹理重新加载", "Plus de RAM utilisée, moins de textures rechargées", "Más RAM en uso, menos recarga de texturas"}},
    {{"Otimizações da 286", "Optimisations of 286", "Оптимизации 286", "286 版优化", "Optimisations de la 286", "Optimizaciones de la 286"}},
    {{"Seguras", "Safe ones", "Безопасные", "安全的", "Sûres", "Seguras"}},
    {{"Todas (padrão)", "All (default)", "Все (по умолч.)", "全部（默认）", "Toutes (par défaut)", "Todas (por defecto)"}},
    {{"Se mudar, feche e abra o jogo de novo", "If you change it, close and open the game again", "После изменения перезапустите игру", "更改后请重新启动游戏", "Après un changement, fermez et rouvrez le jeu", "Si lo cambias, cierra y abre el juego de nuevo"}},
    {{"Funções refeitas (v0.7)", "Rewritten functions (v0.7)", "Новые функции (v0.7)", "重写的函数（v0.7）", "Fonctions refaites (v0.7)", "Funciones rehechas (v0.7)"}},
    {{"Alivia a tarefa principal", "Takes load off the main task", "Разгружает главный поток", "减轻主线程负担", "Allège la tâche principale", "Alivia la tarea principal"}},
    {{"Tarefa dos desenhos", "Drawing task", "Поток отрисовки", "绘制线程", "Tâche d'affichage", "Tarea de dibujo"}},
    {{"1 núcleo (como antes)", "1 core (as before)", "1 ядро (как раньше)", "1 核（同以前）", "1 cœur (comme avant)", "1 núcleo (como antes)"}},
    {{"2 núcleos (padrão)", "2 cores (default)", "2 ядра (по умолч.)", "2 核（默认）", "2 cœurs (par défaut)", "2 núcleos (por defecto)"}},
    {{"Passa parte do preparo da imagem para um núcleo mais livre", "Moves part of the picture's preparation to a freer core", "Часть подготовки кадра уходит на свободное ядро", "把部分图像准备工作交给更空闲的核心", "Une partie du travail d'image passe sur un cœur plus libre", "Pasa parte de la preparación de la imagen a un núcleo más libre"}},
    {{"Tarefas auxiliares", "Helper tasks", "Вспомогат. потоки", "辅助线程", "Tâches auxiliaires", "Tareas auxiliares"}},
    {{"3 núcleos (como antes)", "3 cores (as before)", "3 ядра (как раньше)", "3 核（同以前）", "3 cœurs (comme avant)", "3 núcleos (como antes)"}},
    {{"4 núcleos (padrão)", "4 cores (default)", "4 ядра (по умолч.)", "4 核（默认）", "4 cœurs (par défaut)", "4 núcleos (por defecto)"}},
    {{"5 núcleos (teste)", "5 cores (test)", "5 ядер (тест)", "5 核（测试）", "5 cœurs (test)", "5 núcleos (prueba)"}},
    {{"Mais núcleos ajudando: a tarefa principal espera menos", "More cores helping: the main task waits less", "Больше ядер в помощь: главный поток меньше ждёт", "更多核心协助，主线程等待更少", "Plus de cœurs en renfort : la tâche principale attend moins", "Más núcleos ayudando: la tarea principal espera menos"}},
    /* the notice after a session that did not end well (hz_crash.c) */
    {{"Algo incomum aconteceu na última partida", "Something unusual happened last time",
      "В прошлый раз что-то пошло не так", "上次游戏时出现了异常",
      "Il s'est passé quelque chose d'anormal la dernière fois", "Pasó algo inusual en la última partida"}},
    {{"O jogo deu um erro grave e parou.", "The game hit a serious error and stopped.",
      "В игре произошла серьёзная ошибка, и она остановилась.", "游戏发生严重错误并停止运行。",
      "Le jeu a rencontré une erreur grave et s'est arrêté.", "El juego tuvo un error grave y se detuvo."}},
    {{"O jogo abriu, mas a imagem não apareceu.", "The game started, but no picture appeared.",
      "Игра запустилась, но изображение не появилось.", "游戏已启动，但没有显示画面。",
      "Le jeu s'est lancé, mais aucune image n'est apparue.", "El juego se abrió, pero la imagen no apareció."}},
    {{"A imagem congelou e não voltou.", "The picture froze and did not come back.",
      "Изображение зависло и не восстановилось.", "画面卡住，未能恢复。",
      "L'image s'est figée et n'est pas revenue.", "La imagen se congeló y no volvió."}},
    {{"O jogo fechou com a bateria quase no fim.", "The game closed with the battery nearly empty.",
      "Игра закрылась при почти разряженной батарее.", "游戏关闭时电量即将耗尽。",
      "Le jeu s'est fermé alors que la batterie était presque vide.", "El juego se cerró con la batería casi agotada."}},
    {{"O jogo fechou com o console muito quente.", "The game closed with the console very hot.",
      "Игра закрылась, когда консоль была очень горячей.", "游戏关闭时主机温度很高。",
      "Le jeu s'est fermé alors que la console était très chaude.", "El juego se cerró con la consola muy caliente."}},
    {{"O jogo fechou com a memória quase cheia.", "The game closed with memory nearly full.",
      "Игра закрылась при почти заполненной памяти.", "游戏关闭时内存即将用尽。",
      "Le jeu s'est fermé alors que la mémoire était presque pleine.", "El juego se cerró con la memoria casi llena."}},
    {{"O jogo fechou de um jeito fora do normal.", "The game closed in an unusual way.",
      "Игра закрылась необычным образом.", "游戏以异常方式关闭。",
      "Le jeu s'est fermé de façon inhabituelle.", "El juego se cerró de una forma fuera de lo normal."}},
    {{"Tempo de jogo: %s", "Time played: %s", "Время игры: %s", "游戏时长：%s", "Temps de jeu : %s", "Tiempo de juego: %s"}},
    {{"O registro está no cartão:", "The log is on the card:", "Журнал находится на карте памяти:", "日志保存在存储卡中：", "Le journal est sur la carte :", "El registro está en la tarjeta:"}},
    {{"Não consegui gravar o registro. Veja se há espaço no cartão.", "The log could not be saved. Check that the card has free space.",
      "Не удалось сохранить журнал. Проверьте свободное место на карте.", "日志无法保存。请检查存储卡剩余空间。",
      "Impossible d'enregistrer le journal. Vérifiez l'espace libre sur la carte.", "No se pudo guardar el registro. Mira si hay espacio en la tarjeta."}},
    {{"Quer ajudar a corrigir?", "Want to help fix it?", "Хотите помочь это исправить?", "想帮忙修复吗？", "Envie d'aider à corriger ?", "¿Quieres ayudar a corregirlo?"}},
    {{"1. Aponte a câmera do celular para o código.", "1. Point your phone's camera at the code.",
      "1. Наведите камеру телефона на код.", "1. 用手机相机扫描二维码。",
      "1. Visez le code avec l'appareil photo du téléphone.", "1. Apunta la cámara del móvil al código."}},
    {{"2. Entre no GitHub e anexe o arquivo acima.", "2. Sign in to GitHub and attach the file above.",
      "2. Войдите в GitHub и прикрепите файл, указанный выше.", "2. 登录 GitHub，附上上面的文件。",
      "2. Connectez-vous à GitHub et joignez le fichier ci-dessus.", "2. Entra en GitHub y adjunta el archivo de arriba."}},
    {{"Nada é enviado sozinho.", "Nothing is sent by itself.",
      "Ничего не отправляется автоматически.", "不会自动发送任何内容。",
      "Rien n'est envoyé automatiquement.", "No se envía nada automáticamente."}},
    {{"Guarde este arquivo: ele ajuda a descobrir o motivo.", "Keep this file: it helps to find the cause.",
      "Сохраните этот файл: он поможет найти причину.", "请保留此文件，它有助于查明原因。",
      "Gardez ce fichier : il aide à trouver la cause.", "Guarda este archivo: ayuda a encontrar la causa."}},
    {{"Continuar", "Continue", "Продолжить", "继续", "Continuer", "Continuar"}},
    {{"Não mostrar mais", "Don't show again", "Больше не показывать", "不再显示", "Ne plus afficher", "No volver a mostrar"}},
};

/* ---- which language ---- */
static int s_lang = -1;
static const char *const s_names[HZ_LANGS] = {"pt", "en", "ru", "zh", "fr", "es"};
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
    case SetLanguage_ES: case SetLanguage_ES419: found = HZ_ES; break;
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
