#include "xaml_bridge.hpp"

#include "config.hpp"

#include <objbase.h>

#include <atomic>
#include <cwchar>
#include <string>

namespace opentb {
namespace {

std::atomic<xaml::Shared*> g_emergencyView{nullptr};
std::atomic<HANDLE> g_emergencyEvent{nullptr};

std::wstring dllPath() {
    std::wstring path = executablePath();
    const auto slash = path.find_last_of(L"\\/");
    path.erase(slash == std::wstring::npos ? 0 : slash + 1);
    return path + xaml::kDllName;
}

bool fileExists(const std::wstring& path) noexcept {
    const DWORD attr = ::GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

}  // namespace

XamlBridge::XamlBridge(const OsVersion& os) noexcept {
    // Only needed (and only meaningful) where the taskbar is XAML.
    if (os.isWindows11()) {
        try {
            supported_ = fileExists(dllPath());
        } catch (...) {
            supported_ = false;
        }
    }
}

void XamlBridge::update(DWORD explorerPid, LONG flags) noexcept {
    if (!supported_) return;
    if (explorerPid != pid_) {
        disconnect();
        pid_ = explorerPid;
        helperRuns_ = 0;
    }
    flags_ = flags;
    if (pid_ == 0) return;

    // The DLL clears `attached` if XAML Diagnostics dropped it.
    if (view_ && view_->attached == 0) disconnect();
    if (!view_) {
        if (flags_ == 0) return;  // nothing to hide: do not touch Explorer at all
        if (!connect()) {
            if (!helper_ && helperRuns_ < kMaxHelperRuns) launchHelper();
            return;
        }
    }
    push();
}

void XamlBridge::reset() noexcept {
    disconnect();
    pid_ = 0;
    helperRuns_ = 0;
}

void XamlBridge::onHelperExited() noexcept {
    helper_.reset();
    // The caller re-evaluates, which calls update() and connects.
}

void XamlBridge::shutdown() noexcept {
    if (view_) {
        flags_ = 0;
        pushedFlags_ = -1;
        push();
    }
    disconnect();
    helper_.reset();
}

void XamlBridge::emergencyRestore() noexcept {
    xaml::Shared* view = g_emergencyView.load();
    HANDLE ev = g_emergencyEvent.load();
    if (!view || !ev) return;
    ::InterlockedExchange(&view->flags, 0);
    ::SetEvent(ev);
}

bool XamlBridge::connect() noexcept {
    wchar_t name[xaml::kNameLen];
    xaml::mappingName(name, pid_);
    UniqueKernelHandle mapping(::OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name));
    if (!mapping) return false;
    auto* view = static_cast<xaml::Shared*>(::MapViewOfFile(
        mapping.get(), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(xaml::Shared)));
    if (!view) return false;
    if (view->magic != xaml::kMagic || view->version != xaml::kVersion || view->attached == 0) {
        ::UnmapViewOfFile(view);
        return false;
    }
    xaml::eventName(name, pid_);
    UniqueKernelHandle ev(::OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
    if (!ev) {
        ::UnmapViewOfFile(view);
        return false;
    }
    mapping_ = std::move(mapping);
    event_ = std::move(ev);
    view_ = view;
    pushedFlags_ = -1;
    g_emergencyEvent.store(event_.get());
    g_emergencyView.store(view_);
    return true;
}

void XamlBridge::disconnect() noexcept {
    g_emergencyView.store(nullptr);
    g_emergencyEvent.store(nullptr);
    if (view_) ::UnmapViewOfFile(view_);
    view_ = nullptr;
    event_.reset();
    mapping_.reset();
    pushedFlags_ = -1;
}

void XamlBridge::push() noexcept {
    if (!view_) return;
    const LONG self = static_cast<LONG>(::GetCurrentProcessId());
    if (pushedFlags_ == flags_ && view_->ownerPid == self) return;
    ::InterlockedExchange(&view_->ownerPid, self);
    ::InterlockedExchange(&view_->flags, flags_);
    ::SetEvent(event_.get());
    pushedFlags_ = flags_;
}

void XamlBridge::launchHelper() noexcept {
    ++helperRuns_;
    try {
        const std::wstring exe = executablePath();
        std::wstring cmdLine = L"\"" + exe + L"\" --xaml-inject " + std::to_wstring(pid_);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!::CreateProcessW(exe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE,
                              CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            return;
        ::CloseHandle(pi.hThread);
        helper_.reset(pi.hProcess);
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------
// Helper process

int runXamlInjectHelper(DWORD explorerPid) noexcept {
    if (explorerPid == 0) return 1;
    std::wstring dll;
    try {
        dll = dllPath();
    } catch (...) {
        return 1;
    }
    if (!fileExists(dll)) return 2;

    // COM is loaded only here, never in the long-running process.
    if (HMODULE ole = ::LoadLibraryExW(L"ole32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using CoInit = HRESULT(WINAPI*)(void*, DWORD);
        if (auto init = reinterpret_cast<CoInit>(
                reinterpret_cast<void*>(::GetProcAddress(ole, "CoInitializeEx"))))
            init(nullptr, COINIT_MULTITHREADED);
    }

    HMODULE wux = ::LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) return 3;
    // xamlom.h: the CLSID is passed by value (on x64 that is a pointer to a copy).
    using InitFn = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);
    auto initialize = reinterpret_cast<InitFn>(
        reinterpret_cast<void*>(::GetProcAddress(wux, "InitializeXamlDiagnosticsEx")));
    if (!initialize) return 3;

    // Explorer publishes one endpoint per XAML core: VisualDiagConnection1, 2, ...
    // Right after an Explorer restart it may not exist yet, so retry a few times.
    constexpr HRESULT kNotFound = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    HRESULT hr = kNotFound;
    for (int round = 0; round < 8 && hr == kNotFound; ++round) {
        if (round) ::Sleep(1000);
        for (int i = 1; i <= 256; ++i) {
            wchar_t endpoint[40];
            std::swprintf(endpoint, 40, L"VisualDiagConnection%d", i);
            hr = initialize(endpoint, explorerPid, L"", dll.c_str(), xaml::kTapClsid, nullptr);
            if (hr != kNotFound) break;
        }
    }
    if (FAILED(hr)) return 4;

    // Wait for the DLL to publish its state block (it does so in SetSite).
    wchar_t name[xaml::kNameLen];
    xaml::mappingName(name, explorerPid);
    for (int i = 0; i < 50; ++i) {
        if (HANDLE m = ::OpenFileMappingW(FILE_MAP_READ, FALSE, name)) {
            ::CloseHandle(m);
            return 0;
        }
        ::Sleep(100);
    }
    return 5;
}

}  // namespace opentb
