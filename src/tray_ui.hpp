// Notification-area icon and its native popup menu. The menu is built on
// demand and destroyed right after, so nothing is kept in memory between uses.
#pragma once

#include "config.hpp"
#include "win_handles.hpp"

#include <windows.h>

#include <shellapi.h>

#include <optional>

namespace opentb {

namespace cmd {
inline constexpr UINT kAutostart = 1;
inline constexpr UINT kOpenConfig = 2;
inline constexpr UINT kReload = 3;
inline constexpr UINT kExit = 4;
inline constexpr UINT kXamlMode = 5;

// Per-state commands: kStateBase + state * kStateStride + (mode | kEnableSlot).
inline constexpr UINT kStateBase = 100;
inline constexpr UINT kStateStride = 16;
inline constexpr UINT kEnableSlot = 15;

constexpr UINT mode(TaskbarState s, Mode m) noexcept {
    return kStateBase + static_cast<UINT>(s) * kStateStride + static_cast<UINT>(m);
}
constexpr UINT enable(TaskbarState s) noexcept {
    return kStateBase + static_cast<UINT>(s) * kStateStride + kEnableSlot;
}

struct StateCommand {
    TaskbarState state;
    bool isEnableToggle;
    Mode mode;
};

constexpr std::optional<StateCommand> decode(UINT id) noexcept {
    if (id < kStateBase || id >= kStateBase + kStateCount * kStateStride) return std::nullopt;
    const UINT rel = id - kStateBase;
    const auto state = static_cast<TaskbarState>(rel / kStateStride);
    const UINT slot = rel % kStateStride;
    if (slot == kEnableSlot) return StateCommand{state, true, Mode::Normal};
    if (slot < kModeCount) return StateCommand{state, false, static_cast<Mode>(slot)};
    return std::nullopt;
}
}  // namespace cmd

class TrayUi {
public:
    static constexpr UINT kIconId = 1;

    TrayUi() noexcept = default;
    ~TrayUi() { remove(); }
    TrayUi(const TrayUi&) = delete;
    TrayUi& operator=(const TrayUi&) = delete;

    // Adds (or re-adds after an Explorer restart) the icon.
    bool add(HWND owner, HINSTANCE instance, UINT callbackMessage) noexcept;
    void remove() noexcept;

    // Shows the menu at `anchor` and returns the chosen command (0 = none).
    // xamlMode: the Windows 11 item is hidden when not applicable, greyed out
    // when opentb_xaml.dll is missing.
    enum class XamlItem { Hidden, Unavailable, Available };
    UINT showMenu(HWND owner, POINT anchor, const Config& cfg, bool autostartOn,
                  XamlItem xamlItem) const noexcept;

private:
    UniqueIcon icon_;
    HWND owner_ = nullptr;
    bool added_ = false;
};

}  // namespace opentb
