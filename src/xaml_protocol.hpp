// Shared between opentb.exe and opentb_xaml.dll (the opt-in Windows 11 mode).
//
// The DLL runs inside explorer.exe and owns two named objects, keyed by
// Explorer's process id:
//   Local\opentb.xaml.<pid>         a small file mapping holding `Shared`
//   Local\opentb.xaml.<pid>.signal  an auto-reset event opentb sets after a write
// opentb writes `flags` and `ownerPid`; the DLL watches the owner process and
// restores the taskbar by itself if opentb exits or crashes.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cwchar>

namespace opentb::xaml {

inline constexpr std::uint32_t kMagic = 0x58544E4Fu;  // "ONTX"
inline constexpr std::uint32_t kVersion = 1;

// Bits of Shared::flags.
inline constexpr LONG kHideFill = 0x1;    // Rectangle#BackgroundFill
inline constexpr LONG kHideStroke = 0x2;  // Rectangle#BackgroundStroke (top line)

struct Shared {
    std::uint32_t magic;
    std::uint32_t version;
    volatile LONG flags;     // written by opentb
    volatile LONG ownerPid;  // written by opentb; the DLL clears it when that process dies
    volatile LONG attached;  // written by the DLL: 1 while connected to the XAML tree
    volatile LONG matched;   // written by the DLL: background elements currently tracked
};

// {BA11352A-CE09-42CB-91AF-7CDB21E09A5B}
inline constexpr CLSID kTapClsid = {
    0xba11352a, 0xce09, 0x42cb, {0x91, 0xaf, 0x7c, 0xdb, 0x21, 0xe0, 0x9a, 0x5b}};

inline constexpr wchar_t kDllName[] = L"opentb_xaml.dll";
inline constexpr std::size_t kNameLen = 64;

inline void mappingName(wchar_t (&buf)[kNameLen], DWORD explorerPid) noexcept {
    std::swprintf(buf, kNameLen, L"Local\\opentb.xaml.%lu", static_cast<unsigned long>(explorerPid));
}
inline void eventName(wchar_t (&buf)[kNameLen], DWORD explorerPid) noexcept {
    std::swprintf(buf, kNameLen, L"Local\\opentb.xaml.%lu.signal",
                  static_cast<unsigned long>(explorerPid));
}

}  // namespace opentb::xaml
