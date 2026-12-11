#include "window_monitor.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <cwchar>
#include <string_view>

#ifndef EVENT_OBJECT_CLOAKED
#define EVENT_OBJECT_CLOAKED 0x8017
#endif
#ifndef EVENT_OBJECT_UNCLOAKED
#define EVENT_OBJECT_UNCLOAKED 0x8018
#endif

namespace opentb {

WindowMonitor* WindowMonitor::instance_ = nullptr;

namespace {

constexpr DWORD kDwmwaCloaked = 14;

// Shell surfaces that never count as "a window on this monitor". Start and
// Search (CoreWindow) are tracked separately through the foreground window.
constexpr std::wstring_view kShellClasses[] = {
    L"Shell_TrayWnd",
    L"Shell_SecondaryTrayWnd",
    L"Progman",
    L"WorkerW",
    L"Windows.UI.Core.CoreWindow",
    L"TaskListThumbnailWnd",
    L"NotifyIconOverflowWindow",
    L"TopLevelWindowForOverflowXamlIsland",
    L"XamlExplorerHostIslandWindow",
    L"Shell_InputSwitchTopLevelWindow",
    L"MultitaskingViewFrame",
    L"ForegroundStaging",
};

// Processes hosting Start / Search CoreWindows across Windows 10 and 11.
constexpr std::wstring_view kStartProcesses[] = {
    L"StartMenuExperienceHost.exe",  // Start, Win10 1903+ / Win11
    L"SearchApp.exe",                // Search, Win10 2004+
    L"SearchHost.exe",               // Search, Win11
    L"SearchUI.exe",                 // Cortana/Search, older Win10
};

bool equalsNoCase(std::wstring_view a, std::wstring_view b) noexcept {
    return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                  static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring_view classOf(HWND hwnd, wchar_t (&buf)[64]) noexcept {
    const int n = ::GetClassNameW(hwnd, buf, 64);
    return n > 0 ? std::wstring_view(buf, static_cast<std::size_t>(n)) : std::wstring_view{};
}

bool isShellClass(std::wstring_view cls) noexcept {
    return std::any_of(std::begin(kShellClasses), std::end(kShellClasses),
                       [cls](std::wstring_view c) { return c == cls; });
}

bool isCloaked(HWND hwnd) noexcept {
    DWORD cloaked = 0;
    return SUCCEEDED(::DwmGetWindowAttribute(hwnd, kDwmwaCloaked, &cloaked, sizeof(cloaked))) &&
           cloaked != 0;
}

struct EvalContext {
    std::vector<HWND>* relevant;
    const HMONITOR* monitors;
    MonitorState* out;
    std::size_t n;
};

}  // namespace

bool WindowMonitor::start(HWND notifyWindow) noexcept {
    stop();
    instance_ = this;
    notify_ = notifyWindow;
    desktop_ = ::GetDesktopWindow();

    struct Range {
        DWORD min, max;
    };
    // Separate narrow ranges: a single wide range would also subscribe us to
    // focus/selection/state-change floods we have no use for.
    constexpr Range kRanges[] = {
        {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
        {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
        {EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY},
        {EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE},
        {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE},
        {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED},
    };
    static_assert(std::size(kRanges) == std::tuple_size_v<decltype(hooks_)>);

    for (std::size_t i = 0; i < hooks_.size(); ++i) {
        hooks_[i].reset(::SetWinEventHook(kRanges[i].min, kRanges[i].max, nullptr,
                                          &WindowMonitor::winEventProc, 0, 0,
                                          WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS));
    }
    // Foreground tracking is the minimum needed to be useful.
    return static_cast<bool>(hooks_[0]);
}

void WindowMonitor::stop() noexcept {
    for (auto& h : hooks_) h.reset();
    evalTimer_.kill();
    settleTimer_.kill();
    pendingForce_ = false;
    if (instance_ == this) instance_ = nullptr;
}

void CALLBACK WindowMonitor::winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
                                          LONG idChild, DWORD, DWORD) {
    // Cheapest possible rejection first: LOCATIONCHANGE also fires for the
    // cursor and caret (OBJID_CURSOR / OBJID_CARET) on every move.
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (instance_) instance_->onEvent(event, hwnd);
}

void WindowMonitor::onEvent(DWORD event, HWND hwnd) noexcept {
    const auto isVisibleTopLevel = [this](HWND h) noexcept {
        return ::GetAncestor(h, GA_PARENT) == desktop_ && ::IsWindowVisible(h);
    };

    switch (event) {
        case EVENT_SYSTEM_FOREGROUND: {
            schedule(true);
            const bool shell =
                (explorerPid_ != 0 && pidOf(hwnd) == explorerPid_) || isStartOrSearch(hwnd);
            // Explorer repaints its own accent when the taskbar or Start gains
            // or loses activation; re-assert once it has done so.
            if (shell || lastForegroundWasShell_) scheduleSettle();
            lastForegroundWasShell_ = shell;
            break;
        }
        case EVENT_SYSTEM_MINIMIZESTART:
        case EVENT_SYSTEM_MINIMIZEEND:
            schedule(false);
            break;
        case EVENT_OBJECT_LOCATIONCHANGE:
            if (isVisibleTopLevel(hwnd)) schedule(false);
            break;
        case EVENT_OBJECT_DESTROY:
            // The handle is already dead; only windows we counted can change state.
            if (wasRelevant(hwnd)) schedule(false);
            break;
        case EVENT_OBJECT_SHOW:
        case EVENT_OBJECT_HIDE:
        case EVENT_OBJECT_CLOAKED:
        case EVENT_OBJECT_UNCLOAKED:
            if (::GetAncestor(hwnd, GA_PARENT) == desktop_) {
                // Explorer flyouts/thumbnails may reset the accent: force then.
                schedule(explorerPid_ != 0 && pidOf(hwnd) == explorerPid_);
            }
            break;
        default:
            break;
    }
}

void WindowMonitor::schedule(bool force) noexcept {
    pendingForce_ = pendingForce_ || force;
    // One pending timer at most: bursts of events collapse into one evaluation
    // and latency stays bounded at kEvalDelayMs.
    if (!evalTimer_.armed() && notify_) evalTimer_.set(notify_, kEvalTimerId, kEvalDelayMs);
}

void WindowMonitor::scheduleSettle() noexcept {
    if (notify_) settleTimer_.set(notify_, kSettleTimerId, kSettleDelayMs);
}

bool WindowMonitor::onTimer(UINT_PTR id, bool& force) noexcept {
    if (id == kEvalTimerId) {
        evalTimer_.kill();
        force = pendingForce_;
        pendingForce_ = false;
        return true;
    }
    if (id == kSettleTimerId) {
        settleTimer_.kill();
        force = true;
        return true;
    }
    return false;
}

DWORD WindowMonitor::pidOf(HWND hwnd) const noexcept {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    return pid;
}

bool WindowMonitor::wasRelevant(HWND hwnd) const noexcept {
    return std::binary_search(relevant_.begin(), relevant_.end(), hwnd);
}

bool WindowMonitor::isStartOrSearch(HWND hwnd) noexcept {
    wchar_t buf[64];
    if (classOf(hwnd, buf) != L"Windows.UI.Core.CoreWindow") return false;

    const DWORD pid = pidOf(hwnd);
    if (pid == 0) return false;
    if (pid == cachedShellPid_) return cachedShellIsStart_;

    UniqueKernelHandle proc(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!proc) return false;
    wchar_t path[MAX_PATH];
    DWORD len = MAX_PATH;
    if (!::QueryFullProcessImageNameW(proc.get(), 0, path, &len)) return false;

    std::wstring_view full(path, len);
    const auto slash = full.find_last_of(L'\\');
    const std::wstring_view exe = slash == std::wstring_view::npos ? full : full.substr(slash + 1);

    cachedShellPid_ = pid;
    cachedShellIsStart_ =
        std::any_of(std::begin(kStartProcesses), std::end(kStartProcesses),
                    [exe](std::wstring_view name) { return equalsNoCase(exe, name); });
    return cachedShellIsStart_;
}

BOOL CALLBACK WindowMonitor::enumProc(HWND hwnd, LPARAM lParam) {
    auto& ctx = *reinterpret_cast<EvalContext*>(lParam);

    // Cheap checks first; EnumWindows visits every top-level window.
    if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) return TRUE;
    const LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!(ex & WS_EX_APPWINDOW) && (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return TRUE;

    RECT r{};
    if (!::GetWindowRect(hwnd, &r) || r.right <= r.left || r.bottom <= r.top) return TRUE;

    wchar_t buf[64];
    if (isShellClass(classOf(hwnd, buf))) return TRUE;
    if (isCloaked(hwnd)) return TRUE;  // other virtual desktop, suspended UWP, ...

    const HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (!mon) return TRUE;
    for (std::size_t i = 0; i < ctx.n; ++i) {
        if (ctx.monitors[i] != mon) continue;
        ctx.out[i].visible = true;
        if (::IsZoomed(hwnd)) ctx.out[i].maximized = true;
        ctx.relevant->push_back(hwnd);
        break;
    }
    return TRUE;
}

void WindowMonitor::evaluate(const HMONITOR* monitors, MonitorState* out, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) out[i] = MonitorState{};
    relevant_.clear();

    EvalContext ctx{&relevant_, monitors, out, n};
    ::EnumWindows(&WindowMonitor::enumProc, reinterpret_cast<LPARAM>(&ctx));
    std::sort(relevant_.begin(), relevant_.end());

    if (HWND fg = ::GetForegroundWindow(); fg && isStartOrSearch(fg)) {
        const HMONITOR mon = ::MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
        for (std::size_t i = 0; i < n; ++i)
            if (monitors[i] == mon) out[i].startOpen = true;
    }
}

}  // namespace opentb
