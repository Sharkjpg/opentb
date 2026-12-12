// Generated from config.ini by tools/embed_config.py. Do not edit by hand.
#pragma once

namespace opentb {
inline constexpr char kConfigTemplate[] = R"INI(; opentb configuration
; opentb creates this file next to opentb.exe on first run (portable mode).
; Edit it, then pick "Reload config" from the tray menu.
;
; Mode   = Normal | Opaque | Clear | Blur | Acrylic
;          Normal  : leave the taskbar to Windows
;          Opaque  : solid Color (alpha is ignored)
;          Clear   : fully transparent; a non-zero alpha in Color tints it
;          Blur    : classic DWM blur, tinted by Color
;          Acrylic : frosted glass, tinted by Color (alpha = tint strength)
; Color  = #AARRGGBB or #RRGGBB (hex, alpha first)
; Enabled: true | false  (Desktop is always used as the fallback)
;
; The highest-priority enabled state on each monitor wins:
;   StartMenu > MaximizedWindow > VisibleWindow > Desktop

[General]
; Windows 11 only: hide the 1px DWM border line on the taskbar when not Normal
Win11HideBorder=true
; Trim the working set once after startup and after the tray menu closes
TrimWorkingSet=true
; Windows 11 22H2 and later draw the taskbar background with XAML, which hides
; the effect. true = load opentb_xaml.dll into Explorer (through the XAML
; Diagnostics API) to hide that background while a non-Normal mode is active.
; Off by default. Needs opentb_xaml.dll next to opentb.exe. See README.
Win11XamlMode=false

[Desktop]
Mode=Clear
Color=#00000000

[VisibleWindow]
Enabled=false
Mode=Acrylic
Color=#40000000

[MaximizedWindow]
Enabled=true
Mode=Blur
Color=#00000000

[StartMenu]
Enabled=false
Mode=Normal
Color=#00000000
)INI";
}  // namespace opentb
