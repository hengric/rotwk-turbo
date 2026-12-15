#pragma once
#define TEXTS(X) \
    X(T_TITLE, L"RotWK Turbo %s — установка и настройка", L"RotWK Turbo %s — setup") \
    X(T_DIR, L"Папка игры", L"Game folder") \
    X(T_BROWSE, L"Выбрать…", L"Browse…") \
    X(T_LANG, L"English", L"Русский") \
    X(T_ABOUT, L"О программе", L"About") \
    X(T_BROWSE_TITLE, L"Папка The Rise of the Witch-king (в ней лежит game.dat)", \
      L"The Rise of the Witch-king folder (the one with game.dat)") \
    X(T_NODIR, L"не найдена — нажмите «Выбрать…»", L"not found — click Browse…") \
    X(T_GD_OK, L"game.dat: RotWK 2.02 — поддерживается", L"game.dat: RotWK 2.02 — supported") \
    X(T_GD_OTHER, L"game.dat другой версии (метка %08X): патч встанет, но не включится — нужен RotWK 2.02", \
      L"game.dat of another version (stamp %08X): the patch installs but stays idle — RotWK 2.02 needed") \
    X(T_GD_MISSING, L"В папке нет game.dat — выберите папку игры", L"No game.dat here — choose the game folder") \
    X(T_GRP_STATE, L"Состояние", L"Status") \
    X(T_L_PATCH, L"Патч:", L"Patch:") \
    X(T_L_DXVK, L"DXVK:", L"DXVK:") \
    X(T_L_GPUS, L"Видеокарты:", L"GPUs:") \
    X(T_L_GPUPREF, L"Для игры:", L"For the game:") \
    X(T_P_NONE, L"не установлен", L"not installed") \
    X(T_P_FOREIGN, L"в папке чужой dinput8.dll (другой мод) — при установке он уйдёт в резервную копию", \
      L"another dinput8.dll is there (a different mod) — installing moves it to the backup") \
    X(T_P_VER, L"версия %s", L"version %s") \
    X(T_P_LEGACY, L"сборка без номера версии от %s", L"build without a version number, %s") \
    X(T_P_CURRENT, L"актуальная", L"up to date") \
    X(T_P_OLDER, L"есть обновление до %s", L"update to %s available") \
    X(T_P_NEWER, L"новее, чем в программе (%s)", L"newer than this program's (%s)") \
    X(T_P_OTHER, L"другая сборка этой версии", L"another build of this version") \
    X(T_P_REMOVED, L"стёрт из папки игры — лаунчер BFME (All In One / Arena) удаляет чужие файлы при синхронизации", \
      L"deleted from the game folder — the BFME launcher (All In One / Arena) removes foreign files when it syncs") \
    X(T_P_BACK_SOON, L"; защита вернёт его через несколько секунд", L"; the guard puts it back in a few seconds") \
    X(T_P_BACK_INSTALL, L"; нажмите «Установить»", L"; click Install") \
    X(T_P_GUARDED, L"лаунчер BFME может стереть патч — защита вернёт его сама", \
      L"the BFME launcher may delete the patch — the guard puts it back") \
    X(T_P_UNGUARDED, L"лаунчер BFME может стереть патч — защита не запущена: нажмите «Переустановить»", \
      L"the BFME launcher may delete the patch — the guard is not running: click Reinstall") \
    X(T_P_ON, L"ВКЛЮЧЁН", L"ON") \
    X(T_P_OFF, L"ВЫКЛЮЧЕН: ускорения и исправления не работают, замеры FPS идут (для сравнения)", \
      L"OFF: speed-ups and fixes disabled, FPS still measured (for comparison)") \
    X(T_D_OURS, L"включён — DXVK %s (Direct3D 9 через Vulkan)", L"on — DXVK %s (Direct3D 9 over Vulkan)") \
    X(T_D_FOREIGN, L"в папке чужой d3d9.dll — программа его не трогает", L"another d3d9.dll is there — left as is") \
    X(T_D_NONE, L"выключен — родной Direct3D 9", L"off — native Direct3D 9") \
    X(T_VK_WAIT, L"проверка Vulkan…", L"checking Vulkan…") \
    X(T_VK_FIT, L"Vulkan %s", L"Vulkan %s") \
    X(T_VK_LOW, L"Vulkan %s — мало для DXVK", L"Vulkan %s — too old for DXVK") \
    X(T_VK_CPU, L"Vulkan %s, программная", L"Vulkan %s, software") \
    X(T_D_CAN, L" (можно включить: есть Vulkan 1.3)", L" (can be turned on: Vulkan 1.3 is there)") \
    X(T_D_CANT, L" (DXVK нельзя: нет видеокарты с Vulkan 1.3)", L" (no DXVK: no GPU with Vulkan 1.3)") \
    X(T_VK_NO, L"без Vulkan", L"no Vulkan") \
    X(T_VK_NONE, L"Vulkan для 32-битных программ нет — DXVK недоступен", \
      L"no Vulkan for 32-bit programs — DXVK unavailable") \
    X(T_VK_FAIL, L"проверка Vulkan не удалась (%s) — DXVK не предлагается", \
      L"Vulkan check failed (%s) — DXVK not offered") \
    X(T_VK_OLDLOADER, L"загрузчик Vulkan старше 1.3 — DXVK недоступен", L"Vulkan loader older than 1.3 — no DXVK") \
    X(T_G_HIGH, L"мощная видеокарта (настройка Windows)", L"high-performance GPU (Windows setting)") \
    X(T_G_SAVE, L"энергосберегающая видеокарта (настройка Windows)", L"power-saving GPU (Windows setting)") \
    X(T_G_AUTO, L"видеокарту выбирает Windows", L"Windows picks the GPU") \
    X(T_G_ONE, L"одна видеокарта — выбирать нечего", L"one GPU — nothing to choose") \
    X(T_G_OLDWIN, L"видеокарту для игры выбирают в панели NVIDIA / AMD", \
      L"pick the game's GPU in the NVIDIA / AMD control panel") \
    X(T_B_INSTALL, L"Установить", L"Install") \
    X(T_B_UPDATE, L"Обновить до %s", L"Update to %s") \
    X(T_B_REINSTALL, L"Переустановить", L"Reinstall") \
    X(T_B_UNINSTALL, L"Удалить", L"Uninstall") \
    X(T_B_OFF, L"Выключить патч", L"Turn patch off") \
    X(T_B_ON, L"Включить патч", L"Turn patch on") \
    X(T_B_DXVK_ON, L"Включить DXVK", L"Turn DXVK on") \
    X(T_B_DXVK_OFF, L"Выключить DXVK", L"Turn DXVK off") \
    X(T_B_GPU_HIGH, L"Игре — мощную видеокарту", L"Fast GPU for the game") \
    X(T_B_GPU_AUTO, L"Видеокарту пусть выбирает Windows", L"Let Windows pick the GPU") \
    X(T_N_RUNNING, L"Игра запущена — закройте её полностью, чтобы что-то менять.", \
      L"The game is running — close it completely to change anything.") \
    X(T_N_ADMIN, L"Папка игры защищена от записи — для изменений программа попросит права администратора.", \
      L"The game folder is write-protected — changes will ask for administrator rights.") \
    X(T_N_UPDATE, L"Стоит сборка без номера версии: выключатель и настройки заработают после обновления.", \
      L"A build without a version number is installed: the switch and settings work after the update.") \
    X(T_N_UPDATE17, L"Обновите патч: с 1.7 настройки и DXVK лежат вне папки игры — лаунчер BFME стирает там чужие " \
                    L"файлы.", \
      L"Update the patch: since 1.7 the settings and DXVK live outside the game folder — the BFME launcher " \
      L"deletes foreign files there.") \
    X(T_N_UCRT, L"Нет компонента Windows «Universal C Runtime» (KB2999226): без него игра с патчем не " \
                L"запустится. Установите обновления Windows.", \
      L"The Windows “Universal C Runtime” (KB2999226) is missing: the game would not start with the patch. " \
      L"Install Windows updates.") \
    X(T_N_NOFILES, L"Рядом с программой нет папки files\\ с патчем — запускайте RotWK_Turbo.exe из его папки " \
                   L"(рядом должны быть files\\, licenses\\, maps\\), не переносите .exe отдельно.", \
      L"No files\\ folder with the patch next to the program — run RotWK_Turbo.exe from its own folder " \
      L"(files\\, licenses\\, maps\\ beside it); do not move the .exe out on its own.") \
    X(T_GRP_LAST, L"Последняя игра (rotwk_turbo.log)", L"Last game (rotwk_turbo.log)") \
    X(T_L_NOLOG, L"Журнала ещё нет — он появится после запуска игры с патчем.", \
      L"No log yet — it appears once the game runs with the patch.") \
    X(T_L_NOMATCH, L"%s: матча не было — только меню.", L"%s: no match — menus only.") \
    X(T_L_HEAD, L"%s · матч %s · патч %s · %s", L"%s · match %s · patch %s · %s") \
    X(T_L_FPS, L"FPS: средний %s · худшая минута %s · худшие 5 с %s", \
      L"FPS: average %s · worst minute %s · worst 5 s %s") \
    X(T_L_FPS50, L"По 50 мс: медиана %s · p5 %s · p1 %s · минимум %s · ниже 30 FPS — %d %% времени (ниже 25 — %d %%, " \
                 L"ниже 20 — %d %%) · кадров за худшую секунду — %d", \
      L"Per 50 ms: median %s · p5 %s · p1 %s · min %s · below 30 FPS %d %% of the time (below 25: %d %%, " \
      L"below 20: %d %%) · frames in the worst second: %d") \
    X(T_L_NO50, L"Статистики по 50 мс нет: подробный журнал кадров выключен (LogFrames=0 в rotwk_turbo.ini).", \
      L"No 50-ms statistics: the detailed frame log is off (LogFrames=0 in rotwk_turbo.ini).") \
    X(T_L_MATCHES, L" (матчей: %d, показан последний)", L" (%d matches, the last shown)") \
    X(T_L_LIVE, L"Сейчас", L"Now") \
    X(T_DUR_MS, L"%d мин %d с", L"%d min %d s") \
    X(T_DUR_S, L"%d с", L"%d s") \
    X(T_ON, L"вкл", L"on") \
    X(T_OFF, L"выкл", L"off") \
    X(T_R_DXVK, L"DXVK", L"DXVK") \
    X(T_R_D3D9, L"Direct3D 9", L"Direct3D 9") \
    X(T_R_UNKNOWN, L"рендер ?", L"renderer ?") \
    X(T_CHART_EMPTY, L"здесь будет FPS последней игры по 5 секунд", L"FPS of the last game, per 5 seconds") \
    X(T_S_HUD, L"Счётчик FPS в углу экрана (DXVK; со следующего запуска игры)", \
      L"FPS counter in the corner (DXVK; from the next game start)") \
    X(T_LOG_START, L"RotWK Turbo %s. Папка игры: %s", L"RotWK Turbo %s. Game folder: %s") \
    X(T_LOG_WINE, L"Wine %S", L"Wine %S") \
    X(T_LOG_VK, L"Vulkan: %s", L"Vulkan: %s") \
    X(T_LOG_BACKUP, L"Резервная копия: %s (%s)", L"Backup: %s (%s)") \
    X(T_LOG_NOBACKUP, L"Заменять нечего — резервная копия не нужна.", L"Nothing replaced — no backup needed.") \
    X(T_LOG_WROTE, L"Записано в папку игры: %s", L"Written to the game folder: %s") \
    X(T_LOG_SAME, L"Файлы уже на месте — ничего не менялось.", L"The files are in place already — nothing changed.") \
    X(T_LOG_SWAPPED, L"Настройки взяты из rotwk_turbo_off.ini (старый switch.cmd поменял профили местами).", \
      L"Settings taken from rotwk_turbo_off.ini (an old switch.cmd had swapped the profiles).") \
    X(T_LOG_DXVK_REMOVED, L"d3d9.dll (DXVK) убран — игра на родном Direct3D 9.", \
      L"d3d9.dll (DXVK) removed — the game uses native Direct3D 9.") \
    X(T_LOG_NODXVK, L"DXVK не ставится: нет видеокарты с Vulkan 1.3 — игра на родном Direct3D 9.", \
      L"DXVK not installed: no GPU with Vulkan 1.3 — the game uses native Direct3D 9.") \
    X(T_LOG_WINE_OVR, L"Wine: game.dat берёт %s из папки игры (DllOverrides = native,builtin).", \
      L"Wine: game.dat loads %s from the game folder (DllOverrides = native,builtin).") \
    X(T_LOG_MAP, L"Карта «zz bench 80» (проверка FPS) добавлена в %s", L"Map “zz bench 80” (FPS check) added to %s") \
    X(T_LOG_MOVED_HOME, L"Настройки и DXVK теперь в %s (лаунчер BFME стирает чужие файлы папки игры); в папке игры " \
                        L"остался только dinput8.dll.", \
      L"Settings and DXVK now live in %s (the BFME launcher deletes foreign files of the game folder); only " \
      L"dinput8.dll stays in the game folder.") \
    X(T_LOG_GUARD_ON, L"Защита от лаунчера BFME: если лаунчер или Arena сотрёт dinput8.dll, «RotWK_Turbo.exe /guard» " \
                      L"вернёт его (запускается при входе в Windows; в играх Arena работает её собственный " \
                      L"dinput8.dll).", \
      L"Guard against the BFME launcher: if the launcher or the Arena deletes dinput8.dll, “RotWK_Turbo.exe /guard” " \
      L"puts it back (starts at Windows logon; Arena games run the Arena's own dinput8.dll).") \
    X(T_LOG_GUARD_OFF, L"Защита от лаунчера BFME остановлена и убрана из автозапуска.", \
      L"Guard against the BFME launcher stopped and removed from logon.") \
    X(T_LOG_GUARD_ERR, L"Защита от лаунчера BFME не запущена: %s", L"Guard against the BFME launcher not started: %s") \
    X(T_LOG_INSTALLED, L"Готово: RotWK Turbo %s установлен и включён.", L"Done: RotWK Turbo %s installed and on.") \
    X(T_LOG_ROLLBACK, L"Ошибка: %s — возвращаю прежние файлы.", L"Error: %s — putting the previous files back.") \
    X(T_LOG_ROLLED, L"Откат выполнен: в папке игры всё как было.", L"Rolled back: the game folder is as it was.") \
    X(T_LOG_MOVED, L"Убрано из папки игры (лежит в %s): %s", L"Removed from the game folder (kept in %s): %s") \
    X(T_LOG_NOTHING, L"Файлов RotWK Turbo в папке игры нет.", L"No RotWK Turbo files in the game folder.") \
    X(T_LOG_RESTORED, L"Возвращён исходный %s (из %s)", L"Original %s restored (from %s)") \
    X(T_LOG_UNINSTALLED, L"Готово: игра в исходном виде (журналы rotwk_turbo.log и turbo_*.csv оставлены).", \
      L"Done: the game is as it was before (logs rotwk_turbo.log and turbo_*.csv kept).") \
    X(T_LOG_ON, L"Патч включён.", L"Patch on.") \
    X(T_LOG_OFF, L"Патч выключен: ускорения и исправления не работают, замеры FPS идут — для сравнения.", \
      L"Patch off: speed-ups and fixes disabled, FPS still measured — for comparison.") \
    X(T_LOG_SET, L"%S=%d записано.", L"%S=%d written.") \
    X(T_LOG_DEFAULTS, L"Настройки — по умолчанию.", L"Settings reset to defaults.") \
    X(T_LOG_DXVK_ON, L"DXVK включён.", L"DXVK on.") \
    X(T_LOG_DXVK_OFF, L"DXVK выключен — игра на родном Direct3D 9.", L"DXVK off — the game uses native Direct3D 9.") \
    X(T_LOG_HUD, L"Счётчик FPS DXVK: %s.", L"DXVK FPS counter: %s.") \
    X(T_LOG_GPU, L"Windows: game.dat — %s.", L"Windows: game.dat — %s.") \
    X(T_LOG_ERR, L"Ошибка: %s", L"Error: %s") \
    X(T_LOG_ELEVATE, L"Перезапуск с правами администратора…", L"Restarting with administrator rights…") \
    X(T_LOG_ELEVATE_NO, L"Права администратора не получены — ничего не изменено.", \
      L"No administrator rights — nothing changed.") \
    X(T_ASK_UNINSTALL, L"Удалить RotWK Turbo из папки игры?\n\nФайлы патча уйдут в резервную копию " \
                       L"(%LOCALAPPDATA%\\RotWK Turbo\\backup), вернётся то, что было до первой установки.", \
      L"Remove RotWK Turbo from the game folder?\n\nThe patch files go to the backup (%LOCALAPPDATA%\\RotWK " \
      L"Turbo\\backup); what was there before the first install comes back.") \
    X(T_ASK_ELEVATE, L"Папка игры защищена от записи:\n%s\n\nПерезапустить программу с правами администратора?", \
      L"The game folder is write-protected:\n%s\n\nRestart the program with administrator rights?") \
    X(T_E_RUNNING, L"игра запущена — закройте её и повторите", L"the game is running — close it and retry") \
    X(T_E_NOGAME, L"в папке нет game.dat", L"no game.dat in the folder") \
    X(T_E_NOTINST, L"патч не установлен", L"the patch is not installed") \
    X(T_E_UCRT, L"нет Universal C Runtime (KB2999226) — установите обновления Windows", \
      L"Universal C Runtime (KB2999226) missing — install Windows updates") \
    X(T_E_NOFILES, L"рядом с программой нет папки files\\ с файлами патча (dinput8.dll, d3d9.dll). Запускайте " \
                   L"RotWK_Turbo.exe из распакованной папки комплекта, не переносите .exe отдельно", \
      L"the files\\ folder with the patch files (dinput8.dll, d3d9.dll) is missing next to the program. Run " \
      L"RotWK_Turbo.exe from the unpacked kit folder; do not move the .exe out on its own") \
    X(T_ABOUT_TEXT, L"RotWK Turbo %s — ускорение и исправления The Rise of the Witch-king 2.02 (и Ennorath Mod), " \
                    L"файлы игры не меняются. Логика игры бит в бит прежняя: сетевая игра и реплеи совместимы " \
                    L"с обычной игрой.\r\n\r\nРядом с программой (в папке files\\): dinput8.dll — патч (MinHook), " \
                    L"d3d9.dll — DXVK %s (Direct3D 9 через Vulkan), карта «zz bench 80» для проверки FPS.\r\n\r\n" \
                    L"В папке игры — только dinput8.dll; настройки (rotwk_turbo.ini), DXVK и резервные копии лежат в " \
                    L"%%LOCALAPPDATA%%\\RotWK Turbo: лаунчер BFME (All In One / Arena) стирает чужие файлы папки игры, " \
                    L"а защита («/guard», запускается при входе в Windows) возвращает патч.\r\n\r\n" \
                    L"Командная строка: RotWK_Turbo.exe [/dir ПАПКА] [/do install|uninstall|on|off|dxvk-on|" \
                    L"dxvk-off|defaults|set] [/key КЛЮЧ /val 0|1] [/dxvk auto|on|off] [/quit] [/log ФАЙЛ] " \
                    L"[/lang ru|en]\r\n" \
                    L"Коды выхода с /quit: 0 — готово, 1 — ошибка, 2 — отменено, 3 — игра запущена, " \
                    L"4 — нет папки игры.\r\n\r\n", \
      L"RotWK Turbo %s — speed-ups and fixes for The Rise of the Witch-king 2.02 (and Ennorath Mod); the game " \
      L"files are not changed. Game logic is bit-exact: multiplayer and replays work with the normal game." \
      L"\r\n\r\nNext to the program (in files\\): dinput8.dll — the patch (MinHook), d3d9.dll — DXVK %s (Direct3D " \
      L"9 over Vulkan), map “zz bench 80” for an FPS check.\r\n\r\nOnly dinput8.dll goes into the game folder; the " \
      L"settings (rotwk_turbo.ini), DXVK and the backups live in %%LOCALAPPDATA%%\\RotWK Turbo: the BFME launcher " \
      L"(All In One / Arena) deletes foreign files of the game folder, and the guard (“/guard”, started at Windows " \
      L"logon) puts the patch back.\r\n\r\nCommand line: RotWK_Turbo.exe [/dir FOLDER] " \
      L"[/do install|uninstall|on|off|dxvk-on|dxvk-off|defaults|set] [/key KEY /val 0|1] [/dxvk auto|on|off] " \
      L"[/quit] [/log FILE] " \
      L"[/lang ru|en]\r\nExit codes with /quit: 0 done, 1 error, 2 cancelled, 3 game running, " \
      L"4 no game folder.\r\n\r\n")
