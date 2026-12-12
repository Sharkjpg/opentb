// opentb: makes the Windows 10/11 taskbar clear, blurred or acrylic from an
// external process. No injection, no polling: everything below reacts to
// WinEvents, window messages and one-shot timers.

#include "config.hpp"
#include "os_version.hpp"
#include "taskbar_manager.hpp"
#include "tray_ui.hpp"
#include "win_handles.hpp"
#include "window_monitor.hpp"
#include "xaml_bridge.hpp"

#include <windows.h>

#include <shellapi.h>
#include <windowsx.h>

#include <array>
#include <cstdlib>
#include <cwchar>
#include <exception>

namespace opentb {
namespace {

constexpr wchar_t kWindowClass[] = L"opentb.MessageWindow";
constexpr wchar_t kMutexName[] = L"Local\\opentb.SingleInstance.{5B0E2B5C-3E44-4F0B-9C3E-8E1A2F6D7C41}";
constexpr UINT kTrayCallback = WM_APP + 1;

class App {
public:
    App() : os_(OsVersion::query()), taskbars_(os_), xaml_(os_) {}

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    bool init(HINSTANCE instance);
    int run();

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handle(UINT msg, WPARAM wParam, LPARAM lParam);

    void evaluate(bool force);
    void reacquireTaskbars();
    void onCommand(UINT id);
    void showTrayMenu(POINT anchor);
    void shutdown() noexcept;
    void trimWorkingSet() const noexcept;

    OsVersion os_;
    HINSTANCE instance_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    // Declared before the members that use its HWND so it is destroyed after them.
    UniqueWindow window_;
    ConfigStore store_;
    Config config_;
    TaskbarManager taskbars_;
    WindowMonitor monitor_;
    XamlBridge xaml_;
    TrayUi tray_;
    bool shutDown_ = false;
};

bool App::init(HINSTANCE instance) {
    instance_ = instance;
    config_ = store_.load();

    taskbarCreatedMsg_ = ::RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &App::wndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    if (!::RegisterClassExW(&wc)) return false;

    // A hidden top-level window (not HWND_MESSAGE): only top-level windows
    // receive the TaskbarCreated / WM_DISPLAYCHANGE / WM_SETTINGCHANGE broadcasts.
    window_.reset(::CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"opentb", WS_POPUP, 0, 0, 0,
                                    0, nullptr, nullptr, instance, this));
    if (!window_) return false;

    // If we run elevated, UIPI would otherwise drop Explorer's broadcast.
    ::ChangeWindowMessageFilterEx(window_.get(), taskbarCreatedMsg_, MSGFLT_ALLOW, nullptr);

    taskbars_.refresh();
    monitor_.setExplorerPid(taskbars_.explorerPid());
    monitor_.start(window_.get());
    tray_.add(window_.get(), instance_, kTrayCallback);  // retried on TaskbarCreated

    evaluate(true);
    trimWorkingSet();
    return true;
}

int App::run() {
    // Blocks until a message arrives (WinEvent callbacks and timers come as
    // messages) or, while one is running, the XAML injection helper exits.
    for (;;) {
        HANDLE helper = xaml_.helperHandle();
        const DWORD count = helper ? 1 : 0;
        const DWORD r = ::MsgWaitForMultipleObjectsEx(count, helper ? &helper : nullptr, INFINITE,
                                                      QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (count && r == WAIT_OBJECT_0) {
            xaml_.onHelperExited();
            evaluate(false);
        }
        MSG msg;
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                shutdown();
                return static_cast<int>(msg.wParam);
            }
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }
}

void App::shutdown() noexcept {
    if (shutDown_) return;
    shutDown_ = true;
    monitor_.stop();          // no more events
    xaml_.shutdown();         // Explorer's XAML background back first
    taskbars_.restoreAll();   // never leave a modified taskbar behind
    tray_.remove();
}

void App::trimWorkingSet() const noexcept {
    // Returns pages touched during startup / menu display to the OS. They are
    // paged back in on demand; this only lowers the idle working set.
    if (config_.trimWorkingSet)
        ::SetProcessWorkingSetSize(::GetCurrentProcess(), static_cast<SIZE_T>(-1),
                                   static_cast<SIZE_T>(-1));
}

void App::reacquireTaskbars() {
    taskbars_.refresh();
    monitor_.setExplorerPid(taskbars_.explorerPid());
}

void App::evaluate(bool force) {
    if (shutDown_) return;
    if (!taskbars_.handlesValid()) {
        reacquireTaskbars();
        force = true;
    }
    const std::size_t n = taskbars_.count();
    if (n == 0) return;  // Explorer not running yet: TaskbarCreated will wake us.

    std::array<HMONITOR, TaskbarManager::kMaxTaskbars> monitors{};
    std::array<MonitorState, TaskbarManager::kMaxTaskbars> states{};
    for (std::size_t i = 0; i < n; ++i)
        monitors[i] = ::MonitorFromWindow(taskbars_.window(i), MONITOR_DEFAULTTOPRIMARY);

    monitor_.evaluate(monitors.data(), states.data(), n);

    bool anyStyled = false;
    for (std::size_t i = 0; i < n; ++i) {
        const Appearance a = resolve(config_, states[i]);
        anyStyled = anyStyled || a.mode != Mode::Normal;
        taskbars_.apply(i, a, force, config_.hideWin11Border);
    }

    // Opt-in Windows 11 mode: Explorer's XAML background hides one switch for
    // all taskbars, so it is hidden while any taskbar shows a non-Normal mode.
    LONG xamlFlags = 0;
    if (config_.win11XamlMode && anyStyled)
        xamlFlags = xaml::kHideFill | (config_.hideWin11Border ? xaml::kHideStroke : 0);
    xaml_.update(taskbars_.explorerPid(), xamlFlags);
}

void App::showTrayMenu(POINT anchor) {
    auto item = TrayUi::XamlItem::Hidden;
    if (xaml_.supported()) item = TrayUi::XamlItem::Available;
    else if (os_.isWindows11()) item = TrayUi::XamlItem::Unavailable;
    const UINT id = tray_.showMenu(window_.get(), anchor, config_, autostart::isEnabled(), item);
    if (id) onCommand(id);
    trimWorkingSet();
}

void App::onCommand(UINT id) {
    if (const auto sc = cmd::decode(id)) {
        StateConfig& state = config_[sc->state];
        if (sc->isEnableToggle)
            state.enabled = !state.enabled;
        else
            state.appearance.mode = sc->mode;
        store_.saveState(sc->state, state);
        evaluate(true);
        return;
    }
    switch (id) {
        case cmd::kAutostart:
            autostart::setEnabled(!autostart::isEnabled());
            break;
        case cmd::kOpenConfig:
            ::ShellExecuteW(window_.get(), L"open", store_.path().c_str(), nullptr, nullptr,
                            SW_SHOWNORMAL);
            break;
        case cmd::kXamlMode:
            config_.win11XamlMode = !config_.win11XamlMode;
            store_.saveGeneral(L"Win11XamlMode", config_.win11XamlMode);
            evaluate(true);
            break;
        case cmd::kReload:
            config_ = store_.load();
            evaluate(true);
            break;
        case cmd::kExit:
            ::DestroyWindow(window_.get());
            break;
        default:
            break;
    }
}

LRESULT CALLBACK App::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* app = reinterpret_cast<App*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (app && app->window_.get() == hwnd) return app->handle(msg, wParam, lParam);
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT App::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    HWND hwnd = window_.get();

    if (msg == taskbarCreatedMsg_ && msg != 0) {
        // Explorer (re)started: new taskbar handles, tray icon must be re-added.
        reacquireTaskbars();
        tray_.add(hwnd, instance_, kTrayCallback);
        evaluate(true);
        monitor_.scheduleSettle();
        return 0;
    }

    switch (msg) {
        case WM_TIMER: {
            bool force = false;
            if (monitor_.onTimer(wParam, force)) evaluate(force);
            return 0;
        }
        case kTrayCallback:
            switch (LOWORD(lParam)) {
                case WM_CONTEXTMENU:
                case NIN_SELECT:
                case NIN_KEYSELECT:
                    showTrayMenu(POINT{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)});
                    break;
                default:
                    break;
            }
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            // Monitors added/removed/rescaled: secondary taskbars come and go.
            reacquireTaskbars();
            monitor_.schedule(true);
            monitor_.scheduleSettle();
            return 0;
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
        case WM_DWMCOLORIZATIONCOLORCHANGED:
        case WM_DWMCOMPOSITIONCHANGED:
            // Explorer resets its accent on theme/colour/work-area changes.
            monitor_.scheduleSettle();
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam) shutdown();
            return 0;
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            shutdown();
            ::PostQuitMessage(0);
            return 0;
        default:
            return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS*) {
    XamlBridge::emergencyRestore();
    TaskbarManager::emergencyRestore();
    return EXCEPTION_CONTINUE_SEARCH;  // let Windows Error Reporting do its job
}

[[noreturn]] void onTerminate() noexcept {
    XamlBridge::emergencyRestore();
    TaskbarManager::emergencyRestore();
    std::abort();
}

}  // namespace
}  // namespace opentb

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    using namespace opentb;

    // `opentb.exe --xaml-inject <pid>`: the short-lived helper started by the
    // Windows 11 XAML mode. It never touches the taskbar or the tray.
    int argc = 0;
    if (LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc)) {
        const bool helper = argc == 3 && std::wcscmp(argv[1], L"--xaml-inject") == 0;
        const DWORD pid = helper ? static_cast<DWORD>(std::wcstoul(argv[2], nullptr, 10)) : 0;
        ::LocalFree(argv);
        if (helper) return runXamlInjectHelper(pid);
    }

    ::SetUnhandledExceptionFilter(&crashFilter);
    std::set_terminate(&onTerminate);

    UniqueKernelHandle mutex(::CreateMutexW(nullptr, FALSE, kMutexName));
    if (mutex && ::GetLastError() == ERROR_ALREADY_EXISTS) return 0;  // already running

    App app;
    if (!app.init(instance)) return 1;
    return app.run();
}
