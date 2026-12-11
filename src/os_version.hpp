// OS build detection through RtlGetVersion (not subject to manifest-based lying
// like GetVersionEx).
#pragma once

#include <windows.h>

namespace opentb {

struct OsVersion {
    DWORD major = 0;
    DWORD minor = 0;
    DWORD build = 0;

    // Windows 10 1803 (17134) added ACCENT_ENABLE_ACRYLICBLURBEHIND.
    [[nodiscard]] bool hasAcrylicAccent() const noexcept { return build >= 17134; }
    // Windows 11 is NT 10.0 with build >= 22000.
    [[nodiscard]] bool isWindows11() const noexcept { return build >= 22000; }
    // 22H2 (22621) moved more of the taskbar into XAML and added DWMWA_SYSTEMBACKDROP_TYPE.
    [[nodiscard]] bool isWindows11_22H2OrLater() const noexcept { return build >= 22621; }

    static OsVersion query() noexcept {
        OsVersion v;
        using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
        if (HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll")) {
            auto fn = reinterpret_cast<RtlGetVersionFn>(
                reinterpret_cast<void*>(::GetProcAddress(ntdll, "RtlGetVersion")));
            if (fn) {
                RTL_OSVERSIONINFOW info{};
                info.dwOSVersionInfoSize = sizeof(info);
                if (fn(&info) == 0) {  // STATUS_SUCCESS
                    v.major = info.dwMajorVersion;
                    v.minor = info.dwMinorVersion;
                    v.build = info.dwBuildNumber;
                }
            }
        }
        return v;
    }
};

}  // namespace opentb
