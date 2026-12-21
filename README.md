# x3d — in-game ImGui menu

Чёрно-красное неоновое внутриигровое меню для CS2 на C++17 / ImGui DrawList.

## Файлы
- `menu.h` — публичный API и структура `x3d::ui::Config`.
- `menu.cpp` — отрисовка, кастомные виджеты, анимации, ресайз, JSON-конфиг.

## Зависимости
- ImGui (проверено на 1.91.5)
- nlohmann/json (`nlohmann/json.hpp`, проверено на 3.11.3)
- C++17

## Использование в Present-хуке
```cpp
#include "menu.h"

x3d::ui::Menu menu;

// после создания контекста ImGui:
menu.initialize();                 // загрузит JSON-конфиг, если он есть
menu.set_font(mono_font);          // JetBrains Mono / Consolas / Rajdhani
menu.set_panic_callback([&] {
    // остановить чит / выгрузить DLL
});

// в Present-хуке между ImGui::NewFrame() и ImGui::Render():
menu.render();
```

## Возможности
- Чёрно-красная палитра (`#070709`, акцент `#FF1A3C`, hover `#FF4D6D`), свечение, сканлайны, шум, виньетка.
- Хедер: логотип `x3d`, версия, `STATUS // connected` с пульсирующей точкой, кнопка `PANIC`, свернуть/закрыть.
- Сайдбар: ESP, VISUAL, COMBAT, MISC, CONFIG; карточка профиля.
- Кастомные тёмные виджеты: Toggle, Checkbox, Slider (ручной ввод по двойному клику), Combo, Color Picker, Keybind, кнопки.
- Ресайз за все 8 зон с курсорами и подсветкой краёв; минимум 640×420; перетаскивание за хедер.
- Появление окна fade+scale, fade/slide вкладок, плавные hover/click, пульсация glow.
- Сохранение позиции/размера, темы, прозрачности, glow, радиуса, сканлайнов, скорости анимаций, активной вкладки, настроек и хоткеев в JSON:
  - Windows: `%LOCALAPPDATA%\x3d\menu.json`
  - Linux: `$XDG_CONFIG_HOME/x3d/menu.json` (или `~/.config/x3d/menu.json`)
- Горячие клавиши по умолчанию: `INSERT` — меню, `ESC` — закрыть (переназначаются в COMBAT / MISC).

## Сборка
Добавьте в include-пути ImGui и nlohmann/json, затем соберите `menu.cpp` вместе с вашим проектом:
```bash
g++ -std=c++17 -c menu.cpp -I/path/to/imgui -I/path/to/json/include
```
