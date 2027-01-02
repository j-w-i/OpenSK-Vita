/* Words the game has none for: the rows this port adds to the settings, in the languages Skyrim comes in. The language is that of
 * the data's own words, any one of `known` (game settings, as in ui_say.inc.h). NULL = as in the code. */
enum { OWN_EN, OWN_DE, OWN_FR, OWN_IT, OWN_ES, OWN_PL, OWN_RU, OWN_CS, OWN_JA, OWN_ZH, OWN_LANGS };
static const char *const k_own_known[3] = {"Yes", "Open", "Take"};
static const char *const k_own_lang[OWN_LANGS][3] = {
    [OWN_DE] = {"Ja", "Öffnen", "Nehmen"},
    [OWN_FR] = {"Oui", "Ouvrir", "Prendre"},
    [OWN_IT] = {"Sì", "Apri", "Prendi"},
    [OWN_ES] = {"Sí", "Abrir", "Coger"},
    [OWN_PL] = {"Tak", "Otwórz", "Weź"},
    [OWN_RU] = {"Да", "Открыть", "Взять"},
    [OWN_CS] = {"Ano", "Otevřít", "Vzít"},
    [OWN_JA] = {"はい", "開く", "取る"},
    [OWN_ZH] = {"是", "打开", "拿取"},
};
static const char *const k_own[][OWN_LANGS] = {
    {"Performance", "Leistung", "Performances", "Prestazioni", "Rendimiento", "Wydajność", "Производительность", "Výkon", "パフォーマンス", "性能"},
    {"FPS Counter", "FPS-Anzeige", "Compteur FPS", "Contatore FPS", "Contador FPS", "Licznik FPS", "Счётчик FPS", "Počítadlo FPS", "FPS表示", "FPS显示"},
    {"Graphics Mode", "Grafikmodus", "Mode graphique", "Modalità grafica", "Modo gráfico", "Tryb grafiki", "Режим графики", "Režim grafiky", "グラフィックモード", "图形模式"},
    {"Visuals", "Qualität", "Qualité", "Qualità", "Calidad", "Jakość", "Качество", "Kvalita", "画質", "画质"},
    {"Battery", "Akku", "Batterie", "Batteria", "Batería", "Bateria", "Батарея", "Baterie", "バッテリー", "电池"},
    {"Shadows", "Schatten", "Ombres", "Ombre", "Sombras", "Cienie", "Тени", "Stíny", "影", "阴影"},
    {"Distant Mountains", "Ferne Berge", "Montagnes lointaines", "Montagne lontane", "Montañas lejanas", "Odległe góry", "Дальние горы", "Vzdálené hory", "遠くの山", "远山"},
    {"Mountain Clouds", "Bergwolken", "Nuages de montagne", "Nubi sui monti", "Nubes de montaña", "Chmury w górach", "Облака в горах", "Mraky v horách", "山の雲", "山间云雾"},
    {"Field of View", "Sichtfeld", "Champ de vision", "Campo visivo", "Campo de visión", "Pole widzenia", "Поле зрения", "Zorné pole", "視野", "视野"},
    {"HUD Size", "HUD-Größe", "Taille du HUD", "Dimensioni HUD", "Tamaño del HUD", "Rozmiar HUD", "Размер HUD", "Velikost HUD", "HUDサイズ", "HUD大小"},
    {"Subtitle Size", "Untertitelgröße", "Taille des sous-titres", "Dim. sottotitoli", "Tamaño de subtítulos", "Rozmiar napisów", "Размер субтитров", "Velikost titulků", "字幕サイズ", "字幕大小"},
    {"Dialogue Text Size", "Dialoggröße", "Taille des dialogues", "Dim. dialoghi", "Tamaño de diálogos", "Rozmiar dialogów", "Размер диалогов", "Velikost dialogů", "会話の文字サイズ", "对话文字大小"},
    /* the controls' list: an action gives its button back */
    {"Clear", "Löschen", "Effacer", "Cancella", "Borrar", "Wyczyść", "Очистить", "Vymazat", "消去", "清除"},
    /* the touch halves there */
    {"Screen: left", "Bildschirm: links", "Écran : gauche", "Schermo: sinistra", "Pantalla: izquierda", "Ekran: lewa strona", "Экран: слева", "Obrazovka: vlevo", "画面：左", "屏幕：左侧"},
    {"Screen: right", "Bildschirm: rechts", "Écran : droite", "Schermo: destra", "Pantalla: derecha", "Ekran: prawa strona", "Экран: справа", "Obrazovka: vpravo", "画面：右", "屏幕：右侧"},
    {"Rear pad: left", "Rückseite: links", "Pavé arrière : gauche", "Retro: sinistra", "Panel trasero: izquierda", "Tył: lewa strona", "Задняя панель: слева", "Zadní panel: vlevo", "背面：左", "背面：左侧"},
    {"Rear pad: right", "Rückseite: rechts", "Pavé arrière : droite", "Retro: destra", "Panel trasero: derecha", "Tył: prawa strona", "Задняя панель: справа", "Zadní panel: vpravo", "背面：右", "背面：右侧"},
};
