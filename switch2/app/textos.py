"""The app's words. T[key] = (Portuguese, English, French, Russian, Simplified Chinese)."""
import locale
import os

LANGS = (("pt", "PT"), ("en", "EN"), ("fr", "FR"), ("ru", "RU"), ("zh", "中文"))
T = {
 "intro": ("Monta o inFAMOUS 2 para o Switch 2 a partir da sua cópia do jogo de PS3.", "Builds inFAMOUS 2 for the Switch 2 from your own copy of the PS3 game.", "Compile inFAMOUS 2 pour Switch 2 à partir de votre copie du jeu PS3.", "Собирает inFAMOUS 2 для Switch 2 из вашей копии игры для PS3.", "用你自己的 PS3 游戏副本为 Switch 2 构建 inFAMOUS 2。"),
 "warn": ("O programa que sai daqui contém o jogo. É só para uso próprio: não compartilhe nem envie para a internet.", "The program this makes contains the game. It is for your own use only: do not share or upload it.", "Le programme créé contient le jeu. Pour votre usage personnel uniquement : ne le partagez pas.", "Готовая программа содержит игру. Только для личного использования: не распространяйте её.", "生成的程序包含游戏内容，仅供个人使用，请勿分享或上传。"),
 "game": ("Sua cópia do jogo", "Your copy of the game", "Votre copie du jeu", "Ваша копия игры", "你的游戏副本"),
 "game_hint": ("Pasta com PS3_GAME, .iso, .pkg ou a pasta da versão digital", "Folder with PS3_GAME, .iso, .pkg or the digital version's folder", "Dossier avec PS3_GAME, .iso, .pkg ou dossier de la version numérique", "Папка с PS3_GAME, .iso, .pkg или папка цифровой версии", "含 PS3_GAME 的文件夹、.iso、.pkg 或数字版文件夹"),
 "update": ("Atualização (opcional)", "Update (optional)", "Mise à jour (facultatif)", "Обновление (необязательно)", "更新（可选）"),
 "update_hint": ("Vazio: baixa a oficial da Sony, uns 250 MB", "Empty: gets the official one from Sony, about 250 MB", "Vide : télécharge l’officielle chez Sony, environ 250 Mo", "Пусто: скачает официальное с сервера Sony, около 250 МБ", "留空：从索尼服务器下载官方更新，约 250 MB"),
 "key": ("Chave ou licença", "Key or license", "Clé ou licence", "Ключ или лицензия", "密钥或许可证"),
 "key_iso": ("Este .iso está protegido: escolha o arquivo .dkey, .key ou .ird dele", "This .iso is encrypted: choose its .dkey, .key or .ird file", "Cet .iso est chiffré : choisissez son fichier .dkey, .key ou .ird", "Этот .iso зашифрован: выберите его файл .dkey, .key или .ird", "此 .iso 已加密：请选择对应的 .dkey、.key 或 .ird 文件"),
 "key_rap": ("Versão digital: escolha a sua licença, o arquivo .rap", "Digital version: choose your license, the .rap file", "Version numérique : choisissez votre licence, le fichier .rap", "Цифровая версия: выберите вашу лицензию, файл .rap", "数字版：请选择你的许可证 .rap 文件"),
 "dest": ("Cartão do Switch 2", "Switch 2 card", "Carte de la Switch 2", "Карта Switch 2", "Switch 2 存储卡"),
 "dest_hint": ("A letra do microSD, ou uma pasta para você copiar depois", "The microSD's drive, or a folder to copy from later", "Le lecteur de la microSD, ou un dossier à copier plus tard", "Диск microSD или папка, чтобы скопировать позже", "microSD 盘符，或稍后再复制的文件夹"),
 "folder": ("Pasta...", "Folder...", "Dossier...", "Папка...", "文件夹..."),
 "file": ("Arquivo...", "File...", "Fichier...", "Файл...", "文件..."),
 "pc": ("Este PC", "This PC", "Ce PC", "Этот ПК", "此电脑"),
 "pc_docker": ("Docker pronto", "Docker ready", "Docker prêt", "Docker готов", "Docker 就绪"),
 "pc_docker_off": ("Docker instalado, mas fechado: abro sozinho ao começar", "Docker is installed but closed: opened when you start", "Docker est installé mais fermé : ouvert au démarrage", "Docker установлен, но закрыт: откроется при запуске", "Docker 已安装但未运行：开始时会自动打开"),
 "pc_docker_none": ("Falta o Docker Desktop, que faz a montagem", "Docker Desktop is missing: it does the building", "Il manque Docker Desktop, qui fait la compilation", "Нет Docker Desktop, он выполняет сборку", "缺少 Docker Desktop，构建需要它"),
 "pc_space": ("Espaço livre", "Free space", "Espace libre", "Свободное место", "可用空间"),
 "pc_memory": ("Memória do Docker", "Docker's memory", "Mémoire de Docker", "Память Docker", "Docker 内存"),
 "get_docker": ("Baixar o Docker", "Get Docker", "Obtenir Docker", "Скачать Docker", "下载 Docker"),
 "again": ("Verificar de novo", "Check again", "Vérifier à nouveau", "Проверить снова", "重新检查"),
 "start": ("Começar", "Start", "Démarrer", "Начать", "开始"),
 "stop": ("Parar", "Stop", "Arrêter", "Остановить", "停止"),
 "logs": ("Enviar logs", "Send logs", "Envoyer les journaux", "Отправить журналы", "发送日志"),
 "details": ("Detalhes", "Details", "Détails", "Подробности", "详细信息"),
 "looking": ("Lendo a sua cópia...", "Reading your copy...", "Lecture de votre copie...", "Чтение копии...", "正在读取你的副本..."),
 "copy_ok": ("Cópia reconhecida: {0}", "Copy recognised: {0}", "Copie reconnue : {0}", "Копия распознана: {0}", "已识别副本：{0}"),
 "copy_bad": ("Esta cópia não serve: {0}", "This copy cannot be used: {0}", "Cette copie ne convient pas : {0}", "Эта копия не подходит: {0}", "无法使用此副本：{0}"),
 "first": ("A primeira montagem leva de 30 minutos a algumas horas, conforme o PC. As próximas levam minutos.", "The first build takes from 30 minutes to a few hours, depending on the PC. Later ones take minutes.", "La première compilation prend de 30 minutes à quelques heures selon le PC. Les suivantes, quelques minutes.", "Первая сборка займёт от 30 минут до нескольких часов, следующие — минуты.", "首次构建需要 30 分钟到数小时，视电脑而定；之后只需几分钟。"),
 "prepare": ("Preparando a sua cópia e a atualização", "Preparing your copy and the update", "Préparation de votre copie et de la mise à jour", "Подготовка копии и обновления", "正在准备你的副本和更新"),
 "tools": ("Baixando as ferramentas de montagem", "Getting the build tools", "Téléchargement des outils de compilation", "Загрузка инструментов сборки", "正在获取构建工具"),
 "step_deps": ("Baixando as bibliotecas", "Getting the libraries", "Téléchargement des bibliothèques", "Загрузка библиотек", "正在获取依赖库"),
 "step_glslang": ("Montando o tradutor de gráficos", "Building the shader translator", "Compilation du traducteur de shaders", "Сборка транслятора шейдеров", "正在构建着色器转换器"),
 "step_bink": ("Montando o leitor de vídeos", "Building the movie player", "Compilation du lecteur vidéo", "Сборка видеоплеера", "正在构建视频播放器"),
 "step_lift": ("Traduzindo o jogo para o Switch 2", "Translating the game for the Switch 2", "Traduction du jeu pour la Switch 2", "Перевод игры для Switch 2", "正在为 Switch 2 转换游戏"),
 "step_compile": ("Montando o jogo (a parte mais longa)", "Building the game (the longest part)", "Compilation du jeu (l’étape la plus longue)", "Сборка игры (самая долгая часть)", "正在构建游戏（耗时最长）"),
 "step_link": ("Juntando tudo no programa", "Putting the program together", "Assemblage du programme", "Сборка программы воедино", "正在合成程序"),
 "place": ("Copiando para o destino", "Copying to the destination", "Copie vers la destination", "Копирование в место назначения", "正在复制到目标位置"),
 "done": ("Pronto! O jogo está em {0}", "Done! The game is in {0}", "Terminé ! Le jeu est dans {0}", "Готово! Игра находится в {0}", "完成！游戏位于 {0}"),
 "done_how": ("No Switch 2 com kaiHEN: abra qualquer jogo segurando R para entrar no menu homebrew e escolha inFAMOUS 2.", "On the Switch 2 with kaiHEN: open any game while holding R to reach the homebrew menu, then choose inFAMOUS 2.", "Sur la Switch 2 avec kaiHEN : lancez un jeu en maintenant R pour ouvrir le menu homebrew, puis choisissez inFAMOUS 2.", "На Switch 2 с kaiHEN: запустите любую игру, удерживая R, чтобы открыть меню homebrew, и выберите inFAMOUS 2.", "在装有 kaiHEN 的 Switch 2 上：按住 R 打开任意游戏进入自制软件菜单，然后选择 inFAMOUS 2。"),
 "stopped": ("Parado. O que já foi feito fica guardado: Começar continua daqui.", "Stopped. What is done is kept: Start goes on from here.", "Arrêté. Le travail fait est conservé : Démarrer reprend ici.", "Остановлено. Сделанное сохранено: «Начать» продолжит отсюда.", "已停止。已完成的部分会保留：点击开始可继续。"),
 "no_docker": ("Instale o Docker Desktop, reinicie o PC e tente de novo.", "Install Docker Desktop, restart the PC and try again.", "Installez Docker Desktop, redémarrez le PC et réessayez.", "Установите Docker Desktop, перезагрузите ПК и попробуйте снова.", "请安装 Docker Desktop，重启电脑后再试。"),
 "docker_off": ("O Docker Desktop não respondeu. Abra-o, espere ficar pronto e tente de novo.", "Docker Desktop did not answer. Open it, wait until it is ready and try again.", "Docker Desktop ne répond pas. Ouvrez-le, attendez qu’il soit prêt et réessayez.", "Docker Desktop не отвечает. Откройте его, дождитесь готовности и попробуйте снова.", "Docker Desktop 没有响应。请打开它，等待就绪后再试。"),
 "no_space": ("Falta espaço no disco desta pasta ({0}).", "Not enough free space on this folder's drive ({0}).", "Espace insuffisant sur le disque de ce dossier ({0}).", "Недостаточно места на диске этой папки ({0}).", "此文件夹所在磁盘空间不足（{0}）。"),
 "prepare_failed": ("Não consegui preparar a sua cópia: {0}", "Your copy could not be prepared: {0}", "Impossible de préparer votre copie : {0}", "Не удалось подготовить копию: {0}", "无法准备你的副本：{0}"),
 "tools_failed": ("Não consegui baixar as ferramentas. Confira a internet e tente de novo.", "The build tools could not be fetched. Check the internet connection and try again.", "Impossible de télécharger les outils. Vérifiez la connexion et réessayez.", "Не удалось загрузить инструменты. Проверьте интернет и попробуйте снова.", "无法获取构建工具。请检查网络后重试。"),
 "build_failed": ("A montagem parou. Clique em Enviar logs e mande o arquivo no relato.", "The build stopped. Click Send logs and attach the file to a report.", "La compilation s’est arrêtée. Cliquez sur Envoyer les journaux et joignez le fichier au rapport.", "Сборка остановилась. Нажмите «Отправить журналы» и приложите файл к отчёту.", "构建已停止。请点击发送日志，并把文件附在报告中。"),
 "card_full": ("Falta espaço no destino: são precisos {0}.", "Not enough space at the destination: {0} needed.", "Espace insuffisant à destination : {0} nécessaires.", "Недостаточно места: нужно {0}.", "目标位置空间不足：需要 {0}。"),
 "card_failed": ("A cópia para o destino falhou em {0}", "Copying to the destination failed at {0}", "La copie a échoué sur {0}", "Ошибка копирования: {0}", "复制失败：{0}"),
 "error": ("Algo deu errado: {0}", "Something went wrong: {0}", "Une erreur est survenue : {0}", "Что-то пошло не так: {0}", "出错了：{0}"),
 "logs_pick": ("Escolha o microSD do Switch 2, ou a pasta de logs que você copiou dele", "Choose the Switch 2's microSD, or the logs folder you copied from it", "Choisissez la microSD de la Switch 2, ou le dossier de journaux copié", "Выберите microSD из Switch 2 или скопированную папку журналов", "选择 Switch 2 的 microSD，或你复制出来的日志文件夹"),
 "logs_none": ("Não achei logs do jogo nessa pasta. O jogo já foi aberto uma vez? Só os logs deste PC foram juntados.", "No logs of the game in that folder. Has it been started once? Only this PC's logs were gathered.", "Aucun journal du jeu dans ce dossier. Seuls les journaux de ce PC ont été réunis.", "В этой папке нет журналов игры. Собраны только журналы этого ПК.", "该文件夹中没有游戏日志。仅收集了此电脑的日志。"),
 "logs_done": ("Logs juntados, sem dados pessoais: {0}\n\nAbrir a página de relatos do GitHub? Lá é só arrastar esse arquivo para o texto.", "Logs gathered, without personal data: {0}\n\nOpen the GitHub report page? Just drag this file into the text there.", "Journaux réunis, sans données personnelles : {0}\n\nOuvrir la page de rapport GitHub ? Glissez-y ce fichier.", "Журналы собраны без личных данных: {0}\n\nОткрыть страницу отчёта на GitHub? Перетащите туда этот файл.", "日志已收集，不含个人信息：{0}\n\n要打开 GitHub 报告页面吗？把该文件拖入文本框即可。"),
 "need_game": ("Escolha a sua cópia do jogo.", "Choose your copy of the game.", "Choisissez votre copie du jeu.", "Выберите копию игры.", "请选择你的游戏副本。"),
 "need_dest": ("Escolha o destino.", "Choose the destination.", "Choisissez la destination.", "Выберите место назначения.", "请选择目标位置。"),
 "quit": ("A montagem está em andamento. Parar e fechar?", "The build is running. Stop it and close?", "La compilation est en cours. L’arrêter et fermer ?", "Идёт сборка. Остановить и закрыть?", "正在构建。要停止并关闭吗？"),
}


def system_language():
    code = os.environ.get("INFAM2_LANG", "")
    if not code and os.name == "nt":
        try:
            import ctypes
            code = locale.windows_locale.get(ctypes.windll.kernel32.GetUserDefaultUILanguage(), "")
        except (AttributeError, OSError):
            pass
    code = (code or os.environ.get("LC_ALL") or os.environ.get("LANG") or "en")[:2].lower()
    return code if code in [c for c, _ in LANGS] else "en"


def t(lang, key, *args):
    s = T[key][[c for c, _ in LANGS].index(lang)]
    return s.format(*args) if args else s
