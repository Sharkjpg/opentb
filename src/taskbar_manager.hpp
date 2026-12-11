// Owns the taskbar window handles and applies appearances to them from outside
// Explorer (no injection): SetWindowCompositionAttribute first, DWM attributes
// as the fallback.
#pragma once

#include "config.hpp"
#include "os_version.hpp"

#include <windows.h>

#include <cstddef>
#include <vector>

namespace opentb {

class TaskbarManager {
public:
    static constexpr std::size_t kMaxTaskbars = 16;

    explicit TaskbarManager(const OsVersion& os) noexcept;
    ~TaskbarManager();

    TaskbarManager(const TaskbarManager&) = delete;
    TaskbarManager& operator=(const TaskbarManager&) = delete;

    // Re-acquires Shell_TrayWnd and every Shell_SecondaryTrayWnd. Taskbars that
    // vanished are forgotten; new ones start untouched. Returns the count.
    std::size_t refresh();

    [[nodiscard]] bool handlesValid() const noexcept;
    [[nodiscard]] std::size_t count() const noexcept { return taskbars_.size(); }
    [[nodiscard]] HWND window(std::size_t i) const noexcept { return taskbars_[i].hwnd; }
    [[nodiscard]] DWORD explorerPid() const noexcept { return explorerPid_; }
    [[nodiscard]] bool compositionApiAvailable() const noexcept { return swca_ != nullptr; }

    // Applies only when the appearance differs from what was last applied,
    // unless force is set (Explorer may have reset its own accent meanwhile).
    void apply(std::size_t i, const Appearance& a, bool force, bool hideWin11Border) noexcept;

    // Hands every taskbar back to Explorer's default look.
    void restoreAll() noexcept;

    // Async-signal-ish restore for the unhandled exception filter: no
    // allocation, no blocking sends.
    static void emergencyRestore() noexcept;

private:
    struct Taskbar {
        HWND hwnd = nullptr;
        bool hasApplied = false;
        Appearance applied{};
        bool borderHidden = false;
    };

    bool setAccent(HWND hwnd, int accentState, std::uint32_t abgr) const noexcept;
    bool applyDwmFallback(HWND hwnd, Mode mode) const noexcept;
    void setBorderHidden(Taskbar& tb, bool hidden) const noexcept;
    void restoreOne(Taskbar& tb) noexcept;
    void publishForEmergency() const noexcept;

    using SwcaFn = BOOL(WINAPI*)(HWND, void*);

    OsVersion os_;
    SwcaFn swca_ = nullptr;
    DWORD explorerPid_ = 0;
    std::vector<Taskbar> taskbars_;
};

}  // namespace opentb
