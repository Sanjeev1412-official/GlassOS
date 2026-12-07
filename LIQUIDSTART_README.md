# LiquidStart (overlay for GlassOS)

New target `LiquidStart.exe`: a custom Start menu in the same liquid-glass style as the
LiquidBar taskbar pill. Unzip over your GlassOS folder, then:

    cmake -S . -B build        (your usual generator/toolchain)
    cmake --build build
    build\bin\LiquidBar.exe     (taskbar, as before)
    build\bin\LiquidStart.exe   (new Start menu)

Both read build\bin\settings.json (rim strength, dark mode). Start-only options live in
build\bin\start.json and are re-read every time the menu opens (no restart needed):

    frost   0..0.9   how milky the glass is (0.46 default; raise it if text is hard to read)
    theme   "taskbar" (follow settings.json darkMode) | "auto" (Windows app theme) | "light" | "dark"
    pinned  up to 6 tiles: name, target (exe / URI / path), glyph (Segoe Fluent Icons hex), tint 0..3

Controls: Win key (alone), click on the taskbar Start button, tray icon -> "Open now".
Type to search. Esc clears the search, then closes. Wheel scrolls lists.
Tray icon -> uncheck "Use Liquid Start" to hand the Win key and Start button back to Windows
immediately. Exiting LiquidStart also restores them.

Logs: %TEMP%\SHELLIX_Start.log
