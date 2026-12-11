# opentb

A tiny native Windows 10/11 utility that makes the taskbar **clear, blurred, acrylic or a solid colour**, per monitor, depending on what is on screen. It is a from-scratch Win32/C++20 program in the spirit of TranslucentTB, built around three rules:

- **No injection.** Nothing is loaded into `explorer.exe` and no Explorer COM interfaces are hooked. The taskbar is styled from outside with `SetWindowCompositionAttribute` (resolved at runtime) and DWM attributes on `Shell_TrayWnd` / `Shell_SecondaryTrayWnd`.
- **No polling.** No loops and no repeating timers. Out-of-context WinEvent hooks and window messages schedule one short one-shot timer that coalesces bursts of events into one evaluation. Between events the process sits in `GetMessageW`.
- **No runtime.** One static executable: no .NET, Qt, Electron, WebView2 or VC++ redistributable. Static CRT (`/MT`).

## Features

| | |
|---|---|
| Modes | Normal, Opaque (ARGB), Clear, Blur, Acrylic (ARGB tint) |
| States (per monitor) | Desktop, Visible window, Maximized window, Start / Search open |
| Priority | Start/Search > Maximized > Visible > Desktop (disabled states fall through) |
| Tray menu | per-state mode and enable, Start with Windows (HKCU Run key), Open config.ini, Reload config, Exit |
| Config | `config.ini` next to the exe (portable). If the exe folder is read-only and no config exists there, `%LOCALAPPDATA%\opentb\config.ini` is used |
| Recovery | re-acquires taskbars and re-adds the tray icon on `TaskbarCreated` (Explorer restart); refreshes on `WM_DISPLAYCHANGE` / `WM_DPICHANGED` |
| Safety | restores the default taskbar on Exit, `WM_ENDSESSION`, `std::terminate` and unhandled exceptions (`SetUnhandledExceptionFilter`); single instance via a named mutex |

## Layout

```
CMakeLists.txt
config.ini                  template (also embedded in the exe, written on first run)
cmake/mingw-w64-x86_64.cmake  toolchain for cross-compiling from Linux
res/opentb.rc, app.manifest, opentb.ico
src/main.cpp                App: hidden top-level window, message loop, wiring
src/taskbar_manager.*       taskbar handles, accent/DWM application, restore
src/window_monitor.*        WinEvent hooks, coalescing timer, per-monitor state
src/tray_ui.*               Shell_NotifyIconW + on-demand popup menu
src/config.*                appearance model, INI load/save, Run-key autostart
src/win_handles.hpp         RAII wrappers (HANDLE, HWINEVENTHOOK, HMENU, HWND, HICON, HKEY, timers)
src/os_version.hpp          RtlGetVersion-based build detection
tools/                      icon generator, config template embedder
```

## Build

### MSVC (Visual Studio 2022 or newer, x64)

From a "x64 Native Tools Command Prompt" (CMake picks the newest Visual Studio installed):

```
cmake -S . -B build -A x64
cmake --build build --config Release
```

Output: `build\Release\opentb.exe`. Or with Ninja:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Release flags: `/MT /O2 /GL /Gy /Gw /EHsc /GR-`, link `/LTCG /OPT:REF /OPT:ICF /MANIFEST:NO` (the manifest, which declares Per-Monitor V2 DPI awareness and Windows 10/11 support, is embedded through the `.rc`). `clang-cl` works with the same commands.

Check that nothing but system DLLs is imported:

```
dumpbin /dependents build\Release\opentb.exe
```

Expected: `USER32`, `SHELL32`, `ADVAPI32`, `dwmapi`, `KERNEL32` only.

### MinGW-w64 (cross from Linux, or MSYS2)

```
cmake -S . -B build-mingw -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-mingw
```

The MinGW build links libstdc++ statically but uses `msvcrt.dll`, which is part of Windows itself, so it still needs no redistributable. MSVC is the primary target.

`.github/workflows/build.yml` builds both on every push (the MSVC job also fails if the exe is 2 MB or larger).

## Run

Put `opentb.exe` in any folder you can write to and start it. A tray icon appears; right-click (or left-click) it for the menu. `config.ini` is created next to the exe on first run. After editing it, choose **Reload config**.

```ini
[Desktop]
Mode=Clear
Color=#00000000

[MaximizedWindow]
Enabled=true
Mode=Blur
Color=#00000000
```

`Color` is `#AARRGGBB` (alpha first) or `#RRGGBB`. Opaque ignores alpha; for Acrylic the alpha is the tint strength.

## Verify RAM and CPU

1. Start `opentb.exe` and let it sit for 10 seconds.
2. Task Manager → **Details** → right-click a column header → **Select columns** → tick **Working set (memory)**, **Memory (private working set)** and **CPU time**.
3. Find `opentb.exe`:
   - **Memory (private working set)** is what the Processes tab shows. Expect well under 5 MB.
   - **Working set** also counts shared system DLL pages (user32, shell32, ...) that are mapped into every GUI process.
   - **CPU** should read `00` at idle. Watch **CPU time**: it should not tick up while you leave the desktop alone.
4. Maximize, minimize and drag a window, open Start: CPU may blip, then returns to 0.

From PowerShell:

```powershell
Get-Process opentb | Select-Object Name, @{n='WS(MB)';e={[math]::Round($_.WorkingSet64/1MB,2)}}, @{n='Private(MB)';e={[math]::Round($_.PrivateMemorySize64/1MB,2)}}, CPU
# sample CPU % every second for 30 s
typeperf "\Process(opentb)\% Processor Time" -si 1 -sc 30
```

With `TrimWorkingSet=true` (default) the process hands its startup pages back to Windows once after start-up and after the tray menu closes. That only lowers the reported working set; set it to `false` if you prefer the untouched number.

## How it decides

Events that schedule an evaluation (via a 40 ms one-shot timer; extra events while it is pending are merged):

- `EVENT_SYSTEM_FOREGROUND`, `EVENT_SYSTEM_MINIMIZESTART/END`
- `EVENT_OBJECT_LOCATIONCHANGE` for visible top-level windows only (`OBJID_WINDOW`, `CHILDID_SELF`)
- `EVENT_OBJECT_SHOW/HIDE` and `EVENT_OBJECT_CLOAKED/UNCLOAKED` for top-level windows (UWP apps and virtual desktop switches cloak rather than hide)
- `EVENT_OBJECT_DESTROY` only for windows that counted in the last evaluation

Each hook covers a narrow event range, so the process is not subscribed to focus, selection or state-change traffic. An evaluation is one `EnumWindows` pass: visible, non-minimized, non-cloaked, non-tool windows are bucketed by `MonitorFromWindow`, and `IsZoomed` marks maximized. Start/Search is detected from the foreground window: class `Windows.UI.Core.CoreWindow` owned by `StartMenuExperienceHost.exe`, `SearchHost.exe`, `SearchApp.exe` or `SearchUI.exe` (the process name lookup is cached per PID). The accent is only re-sent when a taskbar's target appearance changes, or when the event suggests Explorer repainted its own accent.

## Limitations (read this)

- **Windows 11 22H2 and later.** The taskbar is drawn by a XAML island that paints its own background over the window. Accent policies set from outside are often partly or completely hidden by that layer. This is why TranslucentTB itself moved to injecting into Explorer. opentb stays injection-free, so on 22H2/23H2/24H2 expect anything from a working effect to no visible change, depending on build. It then tries `DWMWA_SYSTEMBACKDROP_TYPE`, which DWM may refuse for another process's window. On Windows 11 it also hides the 1 px DWM border (`DWMWA_BORDER_COLOR`) when a mode is active (`Win11HideBorder`). Windows 10 (1803+) is where this approach works fully; Acrylic falls back to Blur before 1803.
- **Explorer resets its own accent** on some interactions (clicking the taskbar, opening Start or a flyout, theme or accent colour changes). Without injection there is no notification for that, so opentb re-asserts on the events it can see, plus one delayed (300 ms) re-apply after activation changes involving Explorer or Start and after theme/settings broadcasts. A brief flash of the default style is possible, and in rare cases the default style stays until the next window event.
- **`EVENT_OBJECT_LOCATIONCHANGE` is noisy by design.** Windows also raises it for the mouse cursor and text caret. Those are rejected in the first line of the callback, but each still costs a tiny wake-up, so CPU time can creep up very slowly while you move the mouse. It stays at 0% in Task Manager in practice; measure it on your machine.
- **Fallback when `SetWindowCompositionAttribute` is missing or fails:** DWM backdrop attributes on Windows 11 22H2+, otherwise nothing. The spec's "standard opacity" fallback (`WS_EX_LAYERED` + `SetLayeredWindowAttributes` on Explorer's window) is deliberately not used: changing styles on a window owned by another process can leave the taskbar unclickable or undrawn, which breaks the "never leave a glitched taskbar" rule.
- `SetWindowCompositionAttribute` is undocumented. It has been stable since Windows 10 1507, and it is resolved with `GetProcAddress`, so its removal would degrade the app, not crash it.

## Verified so far

Built in a Linux container, without access to a Windows machine:

- Cross-compiled with MinGW-w64 GCC 13 (`-std=c++20 -Wall -Wextra -Wpedantic`, Release, LTO) with no warnings. Output: 265,728 bytes, importing only ADVAPI32, dwmapi, KERNEL32, msvcrt, SHELL32 and USER32.
- Syntax-checked with Clang 18 for the same target with `-Wshadow -Wconversion -Wimplicit-fallthrough` on top, with no warnings.

Not verified yet: the MSVC build (no Windows SDK in the container; the GitHub Actions job covers it), runtime behaviour, and the RAM/CPU numbers above. Those need a real Windows 10/11 machine.
