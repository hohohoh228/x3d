<p align="center"><img src="assets/x3d-logo-slash-v2.png" width="420" alt="x3d"></p>

Красно-чёрное меню в терминальном стиле с логотипом **x3d**, кнопками **INJECT** и **UPDATE**, а также установщики для Windows и Linux. Весь проект (меню + `cs2-cheat`) находится в папке `~/Music/x3d` и опубликован в GitHub: <https://github.com/hohohoh228/x3d>.

Версия: **v0.9.6**.

Логотип используется везде в интерфейсе: прозрачный wordmark `assets/x3d-logo-slash.png` — в окне меню и установщика поверх чёрного фона, версия с чёрным фоном `assets/x3d-logo-slash-v2.png` — в README и на странице репозитория, эмблема `assets/x3d-logo-emblem.png` — как маленькая иконка приложения (`assets/x3d.png` / `assets/x3d.ico`, окно, таскбар, `.desktop`, ярлыки и установщик).

## Что умеет

- **Меню x3d** для Linux (GTK3) и Windows (Win32/GDI, без внешних DLL).
- **Строго красно-чёрный стиль на Linux**: палитра и акценты GTK переопределены в CSS, поэтому тема KDE/MaterialYou не влияет на окно; собственный тайтлбар через client-side decorations; иконка x3d встроена в бинарник.
- **Определение платформы прямо в окне**: строка `HOST // ...` показывает ОС и разрядность:
  - Windows: `Windows 11 // 24H2 (build 26100) // x64` (версия по build через `RtlGetVersion`, `DisplayVersion` из реестра);
  - Linux: `Nyarch Linux (arch) // x86_64` (читается `/etc/os-release` и `uname`).
  - В строке статуса справа выводится режим: `INJECT // LINUX` или `INJECT // WINDOWS`.
- **Кнопка INJECT — реальное внедрение чита в CS2** (в фоновом потоке, не блокируя окно):
  - **Windows**: находит процесс `cs2.exe`, проверяет наличие `cheat\cs2-cheat.dll` (при отсутствии скачивает его из последнего релиза), открывает процесс, выделяет память, записывает путь к DLL и запускает `LoadLibraryW` через `CreateRemoteThread`; в лог пишутся цель (`pid`), загрузка модуля и результат, при ошибке — понятная причина (нет `cs2.exe`, нет прав, таймаут, DLL не загрузилась);
  - **Linux (нативная CS2)**: находит процесс `cs2`, реально внедряет библиотеку `cs2-cheat.so` внутрь процесса игры через `ptrace`: находит `dlopen` в libc игры, через одношаговое выполнение `syscall` в целевом потоке выделяет страницу памяти и запускает короткий stub, который вызывает `dlopen("cs2-cheat.so")`; чит после этого работает **внутри процесса CS2** (конструктор библиотеки запускает ядро чита в отдельном потоке игры) и завершается вместе с игрой; в лог пишется `cs2-cheat.so loaded inside cs2` и `ELF injected into cs2`;
  - **Linux (Proton/Wine или если `ptrace` запрещён)**: автоматический fallback — запускает `cs2-cheat --pid <pid>` отдельным фоновым процессом-помощником; чит подключается к памяти игры через `/proc/<pid>/mem` + `process_vm_readv/writev` и рисует оверлей, встроенный в окно игры;
  - `cs2-cheat.dll` — отдельная инжектируемая сборка чита для Windows (DLL с `DllMain`, встроенная в установщик и обновляемая вместе с `cs2-cheat.exe`); `cs2-cheat.so` — инжектируемая сборка для нативной Linux CS2 (конструктор библиотеки, обновляется вместе с `cs2-cheat`).
- **Автообновление только файлов чита (v0.9.6)**: при запуске `x3d` обновляет оффсеты из `cs2-dumper` и читает манифест из **двух источников**: `raw.githubusercontent.com/.../main/release/version.json` (файл в папке `release` репозитория) и `releases/latest/download/version.json` (ассет релиза), выбирая более новую версию. Если `cheat_version` отличается от локального `cheat_version.txt`, инжектор автоматически скачивает и заменяет **только файлы чита**: `cs2-cheat`, `cs2-cheat.so` (Linux) / `cs2-cheat.dll` (Windows) и `cheat_version.txt`. Сам `x3d`, установщики, иконки, инъекция и проверка дампера автоматически не меняются. Кнопка **UPDATE** обновляет и чит, и сам инжектор.
- **Кнопка UPDATE — обновление всего чита с перезапуском (без дампера)**:
  - проверяет последний релиз в GitHub (`releases/latest/download/version.json`) и сравнивает версии самого приложения `x3d` (`version`) и чита (`cheat_version`);
  - если доступна новая версия `x3d`, скачивает новый бинарник приложения (`x3d-linux` / `x3d.exe`) — актуальное меню, визуал и функции, — заменяет им установленный файл и **полностью перезапускает приложение**: на Linux запускается новый отдельный процесс `x3d` (новый PID), а старый полностью завершается; на Windows запускается новый `x3d.exe`, старый процесс закрывается;
  - если доступна новая версия чита, скачивает и заменяет `cs2-cheat` / `cs2-cheat.exe` (а также `cs2-cheat.so` на Linux и `cheat\cs2-cheat.dll` на Windows), записывая новую версию в `cheat_version.txt`;
  - обновляет иконки приложения из релиза и применяет их сразу: на Linux — `$XDG_DATA_HOME/icons/hicolor/256x256/apps/x3d.png` (по умолчанию `~/.local/share/...`), обновляет иконку окна и сбрасывает кэши иконок рабочего стола/меню (`gtk-update-icon-cache`, `update-desktop-database`, `kbuildsycoca`); на Windows — `x3d.ico` рядом с `x3d.exe`, переписывает иконку во всех ярлыках `x3d.lnk` (рабочий стол, меню Пуск, панель задач), обновляет иконку окна и сбрасывает кэш иконок проводника (`SHChangeNotify` + `ie4uinit.exe -show`); новый wordmark и иконка также встроены в новый бинарник `x3d`;
  - **дампер (`cs2-dumper`) кнопка UPDATE не трогает**: офсеты проверяются и обновляются автоматически при каждом запуске инжектора `x3d` и чита `cs2-cheat` (см. ниже);
  - после любого обновления (приложение, чит или иконки) инжектор сам полностью перезапускается;
  - работает в фоновом потоке, не блокируя окно.
- **Проверка при каждом запуске инжектора `x3d`** (в фоновом потоке, без нажатия кнопок):
  - **дампер**: скачивает актуальные `offsets.hpp` + `client_dll.hpp` из [`a2x/cs2-dumper`](https://github.com/a2x/cs2-dumper); если дамп изменился — обновляет `offsets.ini` и пишет в лог `offsets updated: <dump_time>`, если нет — `offsets up to date: <dump_time>`; при ошибке сети использует сохранённый `offsets.ini`;
  - **релиз GitHub**: если опубликован релиз новее установленного `x3d` или чита, справа в строке статуса появляется предупреждение `OUTDATED // update: vX.Y.Z`, а в лог пишутся строки `x3d outdated: ...` / `cheat outdated: ... (update recommended)`. Нужно нажать **UPDATE** — приложение обновится и перезапустится.
- **Оверлей в CS2 после INJECT** (в том же красно-чёрном терминальном стиле `x3d`): меню теперь полностью посвящено ESP — слева восстановлена колонка разделов (`ESP`, `VISUAL`, `MOVEMENT`, `COMBAT`, `RAGE`, `HUD`, `SKINS`, `CUSTOM`, `MISC`); новый раздел **ESP** в том же стиле содержит все настройки ESP (прокрутка колесом), панель с моделькой справа убрана; FOV circle убран.
  - сразу после внедрения в игре автоматически открывается окно меню `x3d://cs2 // menu` с брендом `x3d`, статусом подключения и переключателями;
  - `INSERT` — показать/скрыть меню, `ESC` — закрыть, `END` или кнопка **PANIC** (в шапке и в разделе MISC, с подтверждением вторым кликом) — кнопка тревоги: мгновенно останавливает чит, убирает оверлей и выгружает DLL/завершает helper; окно перетаскивается за заголовок, масштаб меняется в HUD (`MENU SCALE`), размер — за любой из 8 краёв/углов (курсор меняет форму, подсветка края, минимум 640×420, clamp по границам экрана); позиция и размер сохраняются в JSON (`~/.local/share/x3d/overlay.json` / `%LOCALAPPDATA%\x3d\overlay.json`) вместе со всеми настройками; активный раздел сворачивается повторным кликом по вкладке (`▼`/`▶`), `↑`/`↓` переключают разделы, `Enter` активирует строку под курсором;
  - **поиск по настройкам** в строке над списком, **пресеты** `LEGIT` / `RAGE` / `HVH` и `RESET // DEFAULTS` (с подтверждением) в разделе MISC;
  - **ESP** (проекция OBB из Osiris; границы читаются из `C_BaseEntity::m_pCollision` → `CCollisionProperty::m_vecMins/m_vecMaxs` по `cs2-dumper`): рамки игроков (`FULL`, `CORNER`, `DASHED`, `GRADIENT`, `3D`, `3D CORNERS`), полоса здоровья и число HP, дистанция в метрах, маркер головы, скелет, оружие, имена, опциональные линии от низа экрана (`SNAPLINES`), толстые рамки (`THICK FRAMES`), прицел (`CROSSHAIR`) и отображение союзников (`TEAMMATES`); цвета — красный для врагов и приглушённый красный для союзников;
  - **AIMBOT** (вкладка COMBAT): удержание `ALT` (настраивается на `SHIFT`/`CTRL`), выбор ближайшей к прицелу цели в FOV (`AIM FOV`), сглаживание `SMOOTHING` 1–20 (1 = snap), кость `HEAD`/`NECK`/`CHEST`, `TEAM CHECK`, `VISIBLE ONLY` и `SHOW FOV CIRCLE`; запись QAngle в `dwViewAngles` выполняется только при включённом `AIMBOT` и удержании клавиши, по умолчанию модуль выключен; настройки `aim_*` сохраняются в `overlay.json`;
  - **HUD**: компактный watermark (`x3d://cs2 // FPS // ping // время // версия`, положение/цвет/прозрачность в HUD, по умолчанию `WM ONLY IN MENU` — скрыт при закрытом меню, чтобы не перекрывать HUD CS2); FPS берётся только из счётчика кадров CS2 (окно усреднения 0.5 с, при недоступности — `N/A fps`, без FPS оверлея), ping — из `CCSPlayerController::m_iPing` (значение 0/недоступно показывается как `N/A ping`); строка активных функций (`ESP: ON | WATERMARK: ON | ...`), список горячих клавиш (`SHOW KEYBINDS`), индикатор `STREAM-PROOF`; в шапке — статус `CONNECTED/DISCONNECTED`, FPS и пинг; в футере — версия, дата офсетов, статус API, uptime, число сущностей и лог последних событий;
  - **меню** с вкладками `ESP`, `VISUAL`, `MOVEMENT`, `COMBAT`, `RAGE`, `HUD`, `SKINS`, `CUSTOM`, `MISC`: внутри каждой вкладки параметры сгруппированы в компактные сворачиваемые группы (`// ESP BOX`, `// GLOW`, `// HEALTH`, `// ARMOR`, `// NAME`, `// WEAPON`, `// DISTANCE`, `// SKELETON`, `// HEAD CIRCLE`, `// SNAPLINES`, `// ARROWS & VIEW`, `// FILTERS` и т.д.) — строка `[тумблер] название ..... [шестерёнка]`, настройки скрыты до нажатия на заголовок/шестерёнку, группа плавно раскрывается за ~0.2 с с обрезкой по ClipRect, шестерёнка поворачивается на 90° и светится при наведении, выключенная функция приглушает свои настройки; состояние групп сохраняется в JSON (`group_open_*`), `SECTION COLLAPSE` включает режим аккордеона (одна открытая группа на вкладку); поиск по настройкам и `↑/↓/Enter` работают по группам;
  - **окно чита — часть окна игры**:
    - **Linux**: после инжекта оверлей через `XReparentWindow` становится **дочерним окном X11-окна CS2** (поиск по `_NET_WM_PID`/`WM_CLASS`/заголовку, в том числе внутри WM-фрейма), автоматически следует за размером игрового окна и не является отдельным окном на рабочем столе; `XShape` задаёт и input-регион (клики вне меню проходят в игру), и bounding-форму только под реально нарисованные панели/рамки/текст, поэтому фон прозрачный даже **без композитора**; `XQueryKeymap` для `INSERT`/`ESC`; работает для нативной CS2 и CS2 под Proton/Wine;
    - **Windows**: оверлей и окно меню создаются как **дочерние окна окна CS2** (`WS_CHILD` + `SetParent` = HWND игры), то есть буквально часть окна игры: обрезаются его клиентской областью, двигаются/сворачиваются вместе с ним и не появляются отдельной кнопкой на панели задач; если окно игры ещё не создано, используются owned-popup окна, которые автоматически превращаются в дочерние, как только игра появляется; клиентская область CS2 отслеживается (позиция/размер), полупрозрачный ESP/watermark — `UpdateLayeredWindow` + `WS_EX_TRANSPARENT` (click-through), меню — обычное GDI-окно поверх игры, глобальные `INSERT`/`ESC` через `GetAsyncKeyState`; если окно игры закрыто/свернуто, оверлей не остаётся висеть на рабочем столе.
- **Чит `cs2-cheat` при каждом запуске сам проверяет дампер**: скачивает актуальные `offsets.hpp` + `client_dll.hpp`, при изменениях обновляет `offsets.ini` и применяет офсеты; если сети нет — использует сохранённый `offsets.ini`. Флаг `--update` обновляет офсеты принудительно. Чит подключается к процессу `cs2` (или к `--pid <pid>`; внедрённая библиотека сама подключается к своему процессу через `/proc/self/mem`), определяет базу `client.dll` через список модулей/`/proc/<pid>/maps`, читает и пишет память (`ReadProcessMemory`/`WriteProcessMemory` на Windows, `process_vm_readv/writev` + `/proc/<pid>/mem` на Linux), ждёт появления локального игрока и рисует оверлей/ESP (см. выше). Сам чит собирается в четырёх видах: консольный `cs2-cheat`, инжектируемая `cs2-cheat.dll` (Windows), инжектируемая `cs2-cheat.so` (Linux) и Linux-бинарник-помощник.
- **Установщик Windows** `~/Music/x3d-setup.exe` (копия — `dist/x3d-setup.exe`, GUI в том же стиле):
  - сначала показывает небольшое окно **соглашения с правилами** (чекбокс «Я принимаю правила и условия» и кнопка `ACCEPT & INSTALL x3d + CHEAT`, без согласия установка недоступна);
  - после принятия правил открывает основное окно установки и ставит `x3d.exe`, `cheat\cs2-cheat.exe`, `cheat\cs2-cheat.dll`, `x3d.ico`, `config.ini`, `cheat_version.txt` в `%LOCALAPPDATA%\x3d`;
  - определяет ОС (Windows 10/11, сборку, разрядность), находит Steam (реестр, `Program Files`, диски `C:`–`H:`), читает `steamapps\libraryfolders.vdf` и ищет CS2 (app 730) во всех библиотеках;
  - определяет цели для инжекта (`cs2.exe`, `client.dll`, папка CS2) и сохраняет их в `%LOCALAPPDATA%\x3d\config.ini` (`steam_dir`, `cs2_dir`, `cs2_exe`, `client_dll`, `process=cs2.exe`, `inject_module=client.dll`, `cheat_exe`, `cheat_version`, `offsets_file`);
  - создаёт ярлыки на рабочем столе и в меню «Пуск», после установки предлагает запустить приложение;
  - `cs2-cheat.exe` и `cs2-cheat.dll` встраиваются в установщик при каждой сборке.
- **Готовые установщики** лежат в отдельной папке `~/Music/release`: только два актуальных файла — `x3d-installer-linux.sh` (Linux) и `x3d-setup.exe` (Windows); скрипты сборки обновляют их автоматически.
- **Установщик Linux** `dist/x3d-installer-linux.sh` (self-extracting): ставит `x3d`, `cs2-cheat` и `cs2-cheat.so` в `~/.local/bin`, иконку, `.desktop`-ярлык в меню приложений и ярлык на рабочем столе, создаёт `~/.local/share/x3d/cheat_version.txt`, обновляет кэши KDE/GTK. Поддерживает `--run` и `--uninstall` (удаляет в том числе `cs2-cheat.so`).

## Где хранятся офсеты и версия чита

- **Linux**: `$XDG_DATA_HOME/x3d/offsets.ini` (по умолчанию `~/.local/share/x3d/offsets.ini`), версия чита — `~/.local/share/x3d/cheat_version.txt`, бинарник чита — `~/.local/bin/cs2-cheat`, инжектируемая библиотека — `~/.local/bin/cs2-cheat.so`, журнал внедрённого чита — `~/.local/share/x3d/cheat.log`.
- **Windows**: `%LOCALAPPDATA%\x3d\offsets.ini` (рядом с `x3d.exe`, на уровень выше `cheat\cs2-cheat.exe`), версия чита — `%LOCALAPPDATA%\x3d\cheat_version.txt`, бинарник чита — `%LOCALAPPDATA%\x3d\cheat\cs2-cheat.exe`, инжектируемая DLL — `%LOCALAPPDATA%\x3d\cheat\cs2-cheat.dll`.

Формат `offsets.ini`:

```ini
version=1
updated_at=2026-12-20 01:46:56 UTC
dump_time=2026-12-08 19:37:53 UTC
source=https://github.com/a2x/cs2-dumper
dwEntityList=0x27145B0
dwLocalPlayerController=0x2536300
dwLocalPlayerPawn=0x255EAB8
dwViewMatrix=0x25643D0
m_iHealth=0x34C
m_iTeamNum=0x3E7
m_hPlayerPawn=0x92C
m_pGameSceneNode=0x330
m_vecAbsOrigin=0xC8
m_bDormant=0x103
m_lifeState=0x354
m_vecAbsVelocity=0x430
m_iPing=0x838
```

## Структура

```
~/Music/x3d/
├── README.md
├── ../release/
│   ├── x3d-installer-linux.sh     # актуальный установщик Linux
│   └── x3d-setup.exe              # актуальный установщик Windows
├── dist/
│   ├── x3d-setup.exe              # установщик для Windows (x3d + cs2-cheat + dll)
│   ├── x3d-installer-linux.sh     # установщик для Linux
│   ├── windows/x3d.exe            # портативное приложение для Windows
│   ├── windows/cs2-cheat.exe      # Windows-консоль чита
│   ├── windows/cs2-cheat.dll      # инжектируемая DLL чита (Windows)
│   ├── linux/x3d                  # приложение для Linux (нужен GTK3)
│   ├── linux/cs2-cheat            # Linux-бинарник чита (helper/fallback)
│   └── linux/cs2-cheat.so         # инжектируемая библиотека для нативной CS2
├── src/
│   ├── app_common.h               # общее состояние: лог, прогресс, INJECT/UPDATE
│   ├── async_job.h                # фоновый поток + опрос результата из UI
│   ├── inject_flow.h              # результат INJECT + логирование
│   ├── inject_win32.cpp           # Windows-инжектор (LoadLibraryW remote thread)
│   ├── inject_linux.cpp           # Linux-инжектор (ELF dlopen + helper fallback)
│   ├── inject_elf_linux.cpp       # ptrace-инжектор cs2-cheat.so в процесс cs2
│   ├── inject_elf_linux.h
│   ├── update_flow.h              # применение результата UPDATE/проверки версии
│   ├── main_linux.cpp             # GTK3-интерфейс
│   └── main_win32.cpp             # Win32/GDI-интерфейс
├── installer/
│   ├── installer_win32.cpp        # GUI-установщик Windows (правила + установка)
│   ├── embedded_x3d.S             # встраивание x3d.exe в установщик (.incbin)
│   ├── embedded_cheat.S           # встраивание cs2-cheat.exe в установщик
│   ├── embedded_dll.S             # встраивание cs2-cheat.dll в установщик
│   ├── embedded_icon.S            # встраивание x3d.ico в установщик
│   └── installer_linux.sh.in      # шаблон self-extracting установщика Linux
├── assets/
│   ├── x3d-logo-emblem.png        # эмблема (иконка приложения)
│   ├── x3d-logo-slash.png         # прозрачный wordmark для чёрного фона
│   ├── x3d-logo-slash-v2.png      # wordmark с чёрным фоном (README)
│   ├── x3d.png / x3d.ico          # иконки приложения из эмблемы
│   └── x3d.rc                     # ресурс иконки для Windows
├── release/
│   └── version.json               # манифест последнего релиза для автообновления
├── scripts/
│   ├── gen_assets.py              # иконка приложения из эмблемы (PNG + ICO)
│   ├── gen_ui_logo.py             # встраиваемый wordmark для меню/установщика
│   ├── build_linux.sh             # сборка Linux-приложения и чита (GTK3 + libcurl)
│   ├── build_windows.sh           # кросс-сборка Windows (Zig, WinHTTP)
│   ├── package_linux.sh           # упаковка Linux-установщика
│   └── build_all.sh               # собрать всё
└── cs2-cheat/                     # чит (CMake + offsets codec/updater)
    ├── CMakeLists.txt
    └── src/
        ├── main.cpp               # консольный вход cs2-cheat
        ├── cheat_core.cpp         # общее ядро (attach + offsets + оверлей/ESP)
        ├── config.h               # переключатели меню оверлея (общие Win/Linux)
        ├── dllmain.cpp            # точка входа cs2-cheat.dll
        ├── library_linux.cpp      # конструктор cs2-cheat.so (запуск чита в CS2)
        ├── features/              # ESP (чтение сущностей + проекция), aimbot (held-key), misc
        ├── render/                # оверлей и меню: overlay_win32.cpp / overlay_linux.cpp
        ├── memory/                # чтение/запись памяти + модули (Win/Linux)
        └── offsets/               # общий код офсетов для меню и чита
```

## Запуск

### Linux

```bash
~/Music/x3d/dist/x3d-installer-linux.sh
```

Установит `x3d`, `cs2-cheat` и `cs2-cheat.so` как приложения: `~/.local/bin/x3d`, `~/.local/bin/cs2-cheat`, `~/.local/bin/cs2-cheat.so`, пункт в меню приложений и ярлык на рабочем столе. После установки запускайте **x3d** из меню приложений или с рабочего стола. Запуск без установки: `~/Music/x3d/dist/linux/x3d` (требуется GTK 3 и libcurl).

Проверка чита вручную:

```bash
~/.local/bin/cs2-cheat --update   # принудительно обновить offsets.ini с cs2-dumper
~/.local/bin/cs2-cheat            # helper: автопроверка дампера + офсеты + attach
                                  # (нативная инъекция идёт через x3d -> cs2-cheat.so)
```

Удаление:

```bash
~/Music/x3d/dist/x3d-installer-linux.sh --uninstall
```

### Windows

Запустить `~/Music/x3d-setup.exe` (или `dist\x3d-setup.exe`). Сначала откроется окно соглашения с правилами: отметьте чекбокс и нажмите `ACCEPT & INSTALL x3d + CHEAT`. Затем установщик поставит `x3d.exe`, `cheat\cs2-cheat.exe`, `config.ini`, `cheat_version.txt` в `%LOCALAPPDATA%\x3d`, создаст ярлыки `x3d` на рабочем столе и в меню «Пуск», определит систему, Steam, папку CS2 и цели инжекта. Портативные варианты — `dist\windows\x3d.exe` и `dist\windows\cs2-cheat.exe`.

## Сборка

Из корня `~/Music/x3d`:

```bash
# Linux (нужны g++, pkg-config, libgtk-3-dev, libcurl4-openssl-dev, libcairo2-dev, libx11-dev, libxext-dev)
scripts/build_linux.sh
scripts/package_linux.sh

# Windows (кросс-компиляция через Zig; нужен zig в PATH или ZIG=/путь/к/zig)
ZIG=/path/to/zig scripts/build_windows.sh

# Всё сразу (Linux + Windows + свежий cs2-cheat внутри обоих установщиков)
ZIG=/path/to/zig scripts/build_all.sh
```

`cs2-cheat/CMakeLists.txt` также поддерживает обычную сборку через CMake (на Linux линкуются `CURL::libcurl`, `cairo`, `X11`/`Xext`, на Windows — `winhttp`, `gdi32`, `user32`).

## Обновления через GitHub Releases

Меню обращается к публичному репозиторию `hohohoh228/x3d`:

- `releases/latest/download/version.json` — манифест (`version`, `cheat_version`, `windows_url`, `windows_dll_url`, `linux_url`, `linux_so_url`, `windows_app_url`, `linux_app_url`, `windows_icon_url`, `linux_icon_url`, `notes`);
- `releases/latest/download/x3d-linux` и `x3d.exe` — бинарники приложения для самообновления;
- `releases/latest/download/cs2-cheat` и `cs2-cheat.exe` — бинарники чита;
- `releases/latest/download/cs2-cheat.so` — инжектируемая библиотека чита для нативной Linux CS2;
- `releases/latest/download/cs2-cheat.dll` — инжектируемая DLL чита для Windows;
- `releases/latest/download/x3d.png` и `x3d.ico` — иконки приложения.

Чтобы выпустить новую версию: поднимите версии в `src/app_common.h` (`kVersion`, `kCheatVersion`), `installer/installer_linux.sh.in`, `installer/installer_win32.cpp` и `release/version.json`, пересоберите всё (`scripts/build_all.sh`), закоммитьте и создайте GitHub Release с тегом версии, прикрепив `version.json`, `x3d-linux`, `x3d.exe`, `cs2-cheat`, `cs2-cheat.exe`, `cs2-cheat.so`, `cs2-cheat.dll`, `x3d.png`, `x3d.ico`, `x3d-installer-linux.sh` и `x3d-setup.exe`. После этого установленные `x3d` при запуске покажут `OUTDATED // update: ...`, а **UPDATE** скачает новую версию, заменит приложение, чит, `.so`/DLL и иконки и перезапустит `x3d`.

## Что пока заглушки

- Инжектор, подключение к процессу, чтение/запись памяти, поиск модулей, автообновление офсетов, оверлей, ESP и aimbot (held-key, `dwViewAngles`) реализованы. `misc` пока остаётся каркасом с `TODO`: дополнительные функции ещё не подключены.
- **SKIN_CHANGER (v0.9.2, LOADOUT, Linux + Windows)**: логика портирована из FemboyChanger — `CPlayer_WeaponServices::m_hMyWeapons` → `C_EconItemView`/`C_EconEntity` fallback paint kit, seed, wear, StatTrak, обновление существующих атрибутов item view, смена определения ножа с ре-ассертом `m_iItemDefinitionIndex`, перчатки через `C_CSPlayerPawn::m_EconGloves`/`m_bNeedToReApplyGloves`; полный порт FemboyChanger (`AttributeManager.Create`/`UpdateInPlace`, патч `RegenerateWeaponSkins`, `SetModel` для ножей, ConVar `weapon_skin_force_legacy`); встроенный каталог **63 оружия / 2106 скинов** (AK-47, M4A4, M4A1-S, AWP, пистолеты, SMG, снайперки, ножи, перчатки), в меню — выбор оружия, скина, износа, seed и StatTrak; настройки `skin_*` сохраняются в `overlay.json`.
- **Компактное меню X3D (v0.9.1, Linux + Windows)**: тёмный красно-чёрный терминал без правой колонки и без `COST/OVERHEAD`: слева узкая панель секций (`01 VISION` … `06 CUSTOM`), справа один столбец функций — `[ ON ]/[OFF]`, название, `+`/`−`; настройки раскрываются под строкой плавно за ~0.2 с (аккордеон: открыта максимум одна функция), внутри — чекбоксы, слайдеры и выбор значений; сверху одна строка `x3d://cs2 | CONNECTED | FPS: … | PING: … | BUILD …` + `PANIC` + `[X]` (реальный FPS CS2, реальный ping или `—`); снизу только `[INSERT] menu`, `[ESC] close`, `[END] panic`; позиция/размер и раскрытая карточка сохраняются в `overlay.json`.
- На Linux основная инъекция — реальная загрузка `cs2-cheat.so` внутрь процесса `cs2` через `ptrace` + `dlopen` (библиотека выполняется в самом процессе игры). Для неё нужно разрешение `ptrace` (например, `kernel.yama.ptrace_scope=0` или запуск с `CAP_SYS_PTRACE`); если `ptrace` запрещён, а также для CS2 под Proton/Wine автоматически используется fallback — отдельный процесс-помощник `cs2-cheat --pid <pid>`, подключённый к памяти игры; подробности пишутся в лог. Оверлей на Linux встраивается в X11-окно игры через `XReparentWindow` и `XShape` (нужен X11-дисплей с 32-битным ARGB visual и расширением XShape); если дисплея нет, чит продолжает работать без окна. На Windows оверлей и меню — дочерние окна (`WS_CHILD`) окна CS2, поэтому отображаются как часть игры, а не отдельным окном на рабочем столе.

## Дополнительные ImGui-модули

В репозитории также лежат отдельные модули с новым интерфейсом (требуют ImGui и nlohmann/json, в текущую сборку `x3d` не подключены):
- `cs2-cheat/src/features/imgui_menu/menu.h` и `menu.cpp` — чёрно-красное неоновое ImGui-меню с кастомными виджетами, ресайзом за 8 зон, анимациями и JSON-конфигом;
- `cs2-cheat/src/features/imgui_esp/esp.h` и `esp.cpp` — внутренний ImGui ESP в стиле **neon silhouette overlay**: компактные строки функций с тумблером и шестерёнкой, плавно раскрывающиеся блоки настроек (ClipRect, ~0.2 с), кастомные неоновые чекбоксы/слайдеры/color picker/комбобоксы, заливка силуэта (враги `#FF0040`, свои `#00FF00`, alpha 50–70%), multi-layer неоновая обводка `#B026FF`, тонкий бокс, здоровье, имя, иконка оружия, дистанция, скелет, фильтры и stream-proof; полный JSON-конфиг (`nlohmann/json`).
