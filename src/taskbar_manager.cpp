#include "taskbar_manager.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace opentb {
namespace {

// Undocumented but stable since Windows 10 1507; user32 exports it by name.
enum AccentState : int {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,  // 1803+
};

struct AccentPolicy {
    int accentState;
    DWORD accentFlags;
    DWORD gradientColor;  // 0xAABBGGRR
    DWORD animationId;
};

struct WindowCompositionAttribData {
    DWORD attrib;
    void* data;
    SIZE_T size;
};

constexpr DWORD kWcaAccentPolicy = 19;
// Flag 2 makes DWM honour GradientColor for the transparent/blur states.
constexpr DWORD kAccentFlagUseColor = 2;

// DWM attributes not present in every SDK / MinGW header.
constexpr DWORD kDwmwaBorderColor = 34;           // Windows 11 22000+
constexpr DWORD kDwmwaSystemBackdropType = 38;    // Windows 11 22621+
constexpr DWORD kDwmColorDefault = 0xFFFFFFFF;
constexpr DWORD kDwmColorNone = 0xFFFFFFFE;
constexpr DWORD kBackdropAuto = 0;
constexpr DWORD kBackdropNone = 1;
constexpr DWORD kBackdropTransient = 3;           // acrylic-like

constexpr UINT kSendTimeoutMs = 250;

std::uint32_t argbToAbgr(std::uint32_t argb) noexcept {
    const std::uint32_t a = argb & 0xFF000000u;
    const std::uint32_t r = (argb >> 16) & 0xFFu;
    const std::uint32_t g = argb & 0x0000FF00u;
    const std::uint32_t b = argb & 0xFFu;
    return a | (b << 16) | g | r;
}

// Snapshot for the crash path: plain globals, written on the UI thread only.
HWND g_emergencyHandles[TaskbarManager::kMaxTaskbars]{};
std::atomic<std::size_t> g_emergencyCount{0};
std::atomic<BOOL(WINAPI*)(HWND, void*)> g_emergencySwca{nullptr};

}  // namespace

TaskbarManager::TaskbarManager(const OsVersion& os) noexcept : os_(os) {
    // Resolve dynamically so a future Windows without the export degrades
    // instead of failing to load.
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        swca_ = reinterpret_cast<SwcaFn>(reinterpret_cast<void*>(
            ::GetProcAddress(user32, "SetWindowCompositionAttribute")));
    }
    g_emergencySwca.store(swca_);
    taskbars_.reserve(4);
}

TaskbarManager::~TaskbarManager() { restoreAll(); }

std::size_t TaskbarManager::refresh() {
    std::vector<Taskbar> next;
    next.reserve(4);

    auto adopt = [&](HWND hwnd) {
        if (!hwnd || next.size() >= kMaxTaskbars) return;
        const auto it = std::find_if(taskbars_.begin(), taskbars_.end(),
                                     [hwnd](const Taskbar& t) { return t.hwnd == hwnd; });
        next.push_back(it != taskbars_.end() ? *it : Taskbar{hwnd});
    };

    HWND primary = ::FindWindowW(L"Shell_TrayWnd", nullptr);
    adopt(primary);
    HWND secondary = ::FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr);
    while (secondary != nullptr) {
        adopt(secondary);
        secondary = ::FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr);
    }

    taskbars_ = std::move(next);
    explorerPid_ = 0;
    if (primary) ::GetWindowThreadProcessId(primary, &explorerPid_);
    publishForEmergency();
    return taskbars_.size();
}

bool TaskbarManager::handlesValid() const noexcept {
    return std::all_of(taskbars_.begin(), taskbars_.end(),
                       [](const Taskbar& t) { return ::IsWindow(t.hwnd) != FALSE; });
}

bool TaskbarManager::setAccent(HWND hwnd, int accentState, std::uint32_t abgr) const noexcept {
    if (!swca_) return false;
    AccentPolicy policy{accentState, kAccentFlagUseColor, abgr, 0};
    WindowCompositionAttribData data{kWcaAccentPolicy, &policy, sizeof(policy)};
    return swca_(hwnd, &data) != FALSE;
}

bool TaskbarManager::applyDwmFallback(HWND hwnd, Mode mode) const noexcept {
    // Only Windows 11 22H2+ offers a documented backdrop attribute. DWM may
    // refuse it for a window owned by another process; that is not an error.
    if (!os_.isWindows11_22H2OrLater()) return false;
    DWORD type = kBackdropAuto;
    switch (mode) {
        case Mode::Blur:
        case Mode::Acrylic: type = kBackdropTransient; break;
        case Mode::Clear:
        case Mode::Opaque: type = kBackdropNone; break;
        case Mode::Normal: type = kBackdropAuto; break;
    }
    return SUCCEEDED(::DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &type, sizeof(type)));
}

void TaskbarManager::setBorderHidden(Taskbar& tb, bool hidden) const noexcept {
    if (!os_.isWindows11() || tb.borderHidden == hidden) return;
    const DWORD color = hidden ? kDwmColorNone : kDwmColorDefault;
    if (SUCCEEDED(::DwmSetWindowAttribute(tb.hwnd, kDwmwaBorderColor, &color, sizeof(color))))
        tb.borderHidden = hidden;
}

void TaskbarManager::apply(std::size_t i, const Appearance& a, bool force,
                           bool hideWin11Border) noexcept {
    if (i >= taskbars_.size()) return;
    Taskbar& tb = taskbars_[i];
    if (!force && tb.hasApplied && tb.applied == a) return;

    if (a.mode == Mode::Normal) {
        // Never touch a taskbar we have not modified.
        if (tb.hasApplied && tb.applied.mode != Mode::Normal) restoreOne(tb);
        tb.hasApplied = true;
        tb.applied = a;
        return;
    }

    std::uint32_t abgr = argbToAbgr(a.argb);
    int state = ACCENT_DISABLED;
    switch (a.mode) {
        case Mode::Opaque:
            state = ACCENT_ENABLE_GRADIENT;
            abgr |= 0xFF000000u;
            break;
        case Mode::Clear: state = ACCENT_ENABLE_TRANSPARENTGRADIENT; break;
        case Mode::Blur: state = ACCENT_ENABLE_BLURBEHIND; break;
        case Mode::Acrylic:
            if (os_.hasAcrylicAccent()) {
                state = ACCENT_ENABLE_ACRYLICBLURBEHIND;
                // Zero alpha makes acrylic render opaque/black on several builds.
                if ((abgr >> 24) == 0) abgr |= 0x01000000u;
            } else {
                state = ACCENT_ENABLE_BLURBEHIND;
            }
            break;
        case Mode::Normal: break;
    }

    if (!setAccent(tb.hwnd, state, abgr)) applyDwmFallback(tb.hwnd, a.mode);
    setBorderHidden(tb, hideWin11Border);
    tb.hasApplied = true;
    tb.applied = a;
}

void TaskbarManager::restoreOne(Taskbar& tb) noexcept {
    if (!::IsWindow(tb.hwnd)) return;
    setAccent(tb.hwnd, ACCENT_DISABLED, 0);
    if (os_.isWindows11_22H2OrLater()) applyDwmFallback(tb.hwnd, Mode::Normal);
    setBorderHidden(tb, false);
    // Explorer re-applies its own accent when told composition changed.
    DWORD_PTR result = 0;
    ::SendMessageTimeoutW(tb.hwnd, WM_DWMCOMPOSITIONCHANGED, 1, 0,
                          SMTO_ABORTIFHUNG | SMTO_NORMAL, kSendTimeoutMs, &result);
}

void TaskbarManager::restoreAll() noexcept {
    for (Taskbar& tb : taskbars_) {
        if (tb.hasApplied && tb.applied.mode != Mode::Normal) restoreOne(tb);
        tb.hasApplied = false;
    }
}

void TaskbarManager::publishForEmergency() const noexcept {
    const std::size_t n = std::min(taskbars_.size(), kMaxTaskbars);
    g_emergencyCount.store(0);
    for (std::size_t i = 0; i < n; ++i) g_emergencyHandles[i] = taskbars_[i].hwnd;
    g_emergencyCount.store(n);
}

void TaskbarManager::emergencyRestore() noexcept {
    const auto swca = g_emergencySwca.load();
    const std::size_t n = g_emergencyCount.load();
    for (std::size_t i = 0; i < n; ++i) {
        HWND hwnd = g_emergencyHandles[i];
        if (!::IsWindow(hwnd)) continue;
        if (swca) {
            AccentPolicy policy{ACCENT_DISABLED, 0, 0, 0};
            WindowCompositionAttribData data{kWcaAccentPolicy, &policy, sizeof(policy)};
            swca(hwnd, &data);
        }
        const DWORD color = kDwmColorDefault;
        ::DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &color, sizeof(color));
        ::PostMessageW(hwnd, WM_DWMCOMPOSITIONCHANGED, 1, 0);
    }
}

}  // namespace opentb
