// Appearance model, config.ini persistence and the "Start with Windows" Run key.
#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace opentb {

enum class Mode : std::uint8_t { Normal, Opaque, Clear, Blur, Acrylic };
inline constexpr std::size_t kModeCount = 5;
inline constexpr std::array<std::wstring_view, kModeCount> kModeNames{
    L"Normal", L"Opaque", L"Clear", L"Blur", L"Acrylic"};

// Ordered by priority, lowest first. Desktop is always enabled.
enum class TaskbarState : std::uint8_t { Desktop, VisibleWindow, MaximizedWindow, StartMenu };
inline constexpr std::size_t kStateCount = 4;
inline constexpr std::array<std::wstring_view, kStateCount> kStateSections{
    L"Desktop", L"VisibleWindow", L"MaximizedWindow", L"StartMenu"};
inline constexpr std::array<std::wstring_view, kStateCount> kStateLabels{
    L"Desktop", L"Visible window", L"Maximized window", L"Start / Search open"};

struct Appearance {
    Mode mode = Mode::Normal;
    std::uint32_t argb = 0;  // 0xAARRGGBB
    bool operator==(const Appearance&) const = default;
};

struct StateConfig {
    bool enabled = true;
    Appearance appearance;
};

struct Config {
    std::array<StateConfig, kStateCount> states{};
    bool hideWin11Border = true;  // [General] Win11HideBorder
    bool trimWorkingSet = true;   // [General] TrimWorkingSet
    bool win11XamlMode = false;   // [General] Win11XamlMode (opt-in, Windows 11 22H2+)

    [[nodiscard]] StateConfig& operator[](TaskbarState s) noexcept {
        return states[static_cast<std::size_t>(s)];
    }
    [[nodiscard]] const StateConfig& operator[](TaskbarState s) const noexcept {
        return states[static_cast<std::size_t>(s)];
    }

    [[nodiscard]] static Config defaults() noexcept;
};

// What the window monitor observed on one taskbar's monitor.
struct MonitorState {
    bool visible = false;
    bool maximized = false;
    bool startOpen = false;
};

// Highest-priority enabled state wins; Desktop is the fallback.
[[nodiscard]] Appearance resolve(const Config& cfg, const MonitorState& st) noexcept;

class ConfigStore {
public:
    // Portable by default: config.ini next to the executable. If that folder is
    // not writable and no config exists there yet, falls back to
    // %LOCALAPPDATA%\opentb\config.ini.
    ConfigStore();

    [[nodiscard]] const std::wstring& path() const noexcept { return path_; }

    // Reads config.ini, creating it from the template when missing.
    [[nodiscard]] Config load() const;

    // Persists one state's Enabled/Mode/Color keys (used by the tray menu).
    bool saveState(TaskbarState state, const StateConfig& sc) const;

    // Persists one true/false key in [General].
    bool saveGeneral(const wchar_t* key, bool value) const;

private:
    std::wstring path_;
};

namespace autostart {
[[nodiscard]] bool isEnabled();
bool setEnabled(bool enable);
}  // namespace autostart

[[nodiscard]] std::wstring executablePath();

}  // namespace opentb
