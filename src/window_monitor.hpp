// Event-driven window state tracking. WinEvent hooks (out of context) only
// schedule a coalesced re-evaluation through a one-shot timer; nothing polls.
#pragma once

#include "config.hpp"
#include "win_handles.hpp"

#include <windows.h>

#include <array>
#include <cstddef>
#include <vector>

namespace opentb {

class WindowMonitor {
public:
    static constexpr UINT_PTR kEvalTimerId = 1;    // coalesces bursts of events
    static constexpr UINT_PTR kSettleTimerId = 2;  // re-assert after Explorer repaints
    static constexpr UINT kEvalDelayMs = 40;
    static constexpr UINT kSettleDelayMs = 300;

    WindowMonitor() noexcept = default;
    ~WindowMonitor() { stop(); }
    WindowMonitor(const WindowMonitor&) = delete;
    WindowMonitor& operator=(const WindowMonitor&) = delete;

    // Installs the hooks. Callbacks are delivered through notifyWindow's
    // thread message queue (the caller must pump messages).
    bool start(HWND notifyWindow) noexcept;
    void stop() noexcept;

    void setExplorerPid(DWORD pid) noexcept { explorerPid_ = pid; }

    // Requests an evaluation. force = re-apply even if nothing changed.
    void schedule(bool force) noexcept;
    // Requests a forced re-apply a little later, after Explorer has finished
    // reacting to the same change (theme switch, taskbar click, ...).
    void scheduleSettle() noexcept;

    // Call from WM_TIMER. Returns true if this timer is ours; force receives
    // whether the evaluation must re-apply unconditionally.
    bool onTimer(UINT_PTR id, bool& force) noexcept;

    // Computes the state of each monitor in `monitors`.
    void evaluate(const HMONITOR* monitors, MonitorState* out, std::size_t n);

private:
    static void CALLBACK winEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                      LONG idChild, DWORD thread, DWORD time);
    void onEvent(DWORD event, HWND hwnd) noexcept;
    bool isStartOrSearch(HWND hwnd) noexcept;
    bool wasRelevant(HWND hwnd) const noexcept;
    DWORD pidOf(HWND hwnd) const noexcept;

    static BOOL CALLBACK enumProc(HWND hwnd, LPARAM lParam);

    static WindowMonitor* instance_;

    std::array<UniqueWinEventHook, 6> hooks_{};
    HWND notify_ = nullptr;
    HWND desktop_ = nullptr;
    bool lastForegroundWasShell_ = false;
    DWORD explorerPid_ = 0;

    UniqueTimer evalTimer_;
    UniqueTimer settleTimer_;
    bool pendingForce_ = false;

    // Top-level windows that counted toward the last evaluation, sorted.
    // EVENT_OBJECT_DESTROY only matters for these.
    std::vector<HWND> relevant_;

    // Last process checked for Start/Search, to avoid OpenProcess per event.
    DWORD cachedShellPid_ = 0;
    bool cachedShellIsStart_ = false;
};

}  // namespace opentb
