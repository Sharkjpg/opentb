// Opt-in Windows 11 22H2+ mode ([General] Win11XamlMode).
//
// On those builds Explorer draws the taskbar background with XAML on top of the
// window, so the DWM accent opentb sets is hidden behind it. This class asks
// opentb_xaml.dll, loaded into Explorer through the XAML Diagnostics API, to
// hide that background. The injection itself runs in a short-lived child
// process (opentb.exe --xaml-inject <pid>) so Windows.UI.Xaml.dll is never
// loaded into opentb's own process.
#pragma once

#include "os_version.hpp"
#include "win_handles.hpp"
#include "xaml_protocol.hpp"

#include <windows.h>

namespace opentb {

class XamlBridge {
public:
    explicit XamlBridge(const OsVersion& os) noexcept;
    ~XamlBridge() { shutdown(); }
    XamlBridge(const XamlBridge&) = delete;
    XamlBridge& operator=(const XamlBridge&) = delete;

    // True on Windows 11 with opentb_xaml.dll next to opentb.exe.
    [[nodiscard]] bool supported() const noexcept { return supported_; }

    // Desired state for Explorer `explorerPid`; flags are xaml::kHide* bits
    // (0 = leave Explorer's background alone). Cheap when nothing changed.
    void update(DWORD explorerPid, LONG flags) noexcept;

    // Explorer restarted: forget the old connection without writing to it.
    void reset() noexcept;

    // Handle of the running injection helper, or nullptr. The message loop
    // waits on it and calls onHelperExited() when it is signalled.
    [[nodiscard]] HANDLE helperHandle() const noexcept { return helper_.get(); }
    void onHelperExited() noexcept;

    // Turn the mode off and put Explorer's background back.
    void shutdown() noexcept;

    // Crash path: no allocation, no locks.
    static void emergencyRestore() noexcept;

private:
    bool connect() noexcept;
    void disconnect() noexcept;
    void push() noexcept;
    void launchHelper() noexcept;

    static constexpr int kMaxHelperRuns = 3;  // per Explorer instance

    bool supported_ = false;
    DWORD pid_ = 0;
    LONG flags_ = 0;
    LONG pushedFlags_ = -1;
    int helperRuns_ = 0;
    UniqueKernelHandle mapping_;
    UniqueKernelHandle event_;
    UniqueKernelHandle helper_;
    xaml::Shared* view_ = nullptr;
};

// Entry point of `opentb.exe --xaml-inject <pid>`; returns the process exit code.
int runXamlInjectHelper(DWORD explorerPid) noexcept;

}  // namespace opentb
