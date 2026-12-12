#include "tray_ui.hpp"

#include "resource.h"

#include <string>

namespace opentb {

bool TrayUi::add(HWND owner, HINSTANCE instance, UINT callbackMessage) noexcept {
    if (!icon_) {
        icon_.reset(static_cast<HICON>(::LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, ::GetSystemMetrics(SM_CXSMICON),
            ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR)));
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner;
    nid.uID = kIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = callbackMessage;
    nid.hIcon = icon_ ? icon_.get() : ::LoadIconW(nullptr, IDI_APPLICATION);
    ::lstrcpynW(nid.szTip, L"opentb", static_cast<int>(std::size(nid.szTip)));

    // After an Explorer restart the old registration is gone; delete is a
    // harmless no-op otherwise.
    if (added_) ::Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = ::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (!added_) return false;

    owner_ = owner;
    nid.uVersion = NOTIFYICON_VERSION_4;
    ::Shell_NotifyIconW(NIM_SETVERSION, &nid);
    return true;
}

void TrayUi::remove() noexcept {
    if (!added_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_;
    nid.uID = kIconId;
    ::Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = false;
}

UINT TrayUi::showMenu(HWND owner, POINT anchor, const Config& cfg, bool autostartOn,
                      XamlItem xamlItem) const noexcept {
    UniqueMenu root(::CreatePopupMenu());
    if (!root) return 0;

    for (std::size_t s = 0; s < kStateCount; ++s) {
        const auto state = static_cast<TaskbarState>(s);
        const StateConfig& sc = cfg[state];
        UniqueMenu sub(::CreatePopupMenu());
        if (!sub) return 0;

        if (state != TaskbarState::Desktop) {
            ::AppendMenuW(sub.get(), MF_STRING | (sc.enabled ? MF_CHECKED : MF_UNCHECKED),
                          cmd::enable(state), L"Enabled");
            ::AppendMenuW(sub.get(), MF_SEPARATOR, 0, nullptr);
        }
        for (std::size_t m = 0; m < kModeCount; ++m) {
            const std::wstring label(kModeNames[m]);
            ::AppendMenuW(sub.get(), MF_STRING, cmd::mode(state, static_cast<Mode>(m)),
                          label.c_str());
        }
        ::CheckMenuRadioItem(sub.get(), cmd::mode(state, Mode::Normal),
                             cmd::mode(state, Mode::Acrylic),
                             cmd::mode(state, sc.appearance.mode), MF_BYCOMMAND);

        const std::wstring label(kStateLabels[s]);
        // On success the root menu owns (and later destroys) the submenu.
        if (::AppendMenuW(root.get(), MF_POPUP,
                          reinterpret_cast<UINT_PTR>(sub.get()), label.c_str()))
            (void)sub.release();
    }

    ::AppendMenuW(root.get(), MF_SEPARATOR, 0, nullptr);
    if (xamlItem == XamlItem::Available) {
        ::AppendMenuW(root.get(), MF_STRING | (cfg.win11XamlMode ? MF_CHECKED : MF_UNCHECKED),
                      cmd::kXamlMode, L"Windows 11 XAML mode");
    } else if (xamlItem == XamlItem::Unavailable) {
        ::AppendMenuW(root.get(), MF_STRING | MF_GRAYED, cmd::kXamlMode,
                      L"Windows 11 XAML mode (opentb_xaml.dll missing)");
    }
    ::AppendMenuW(root.get(), MF_STRING | (autostartOn ? MF_CHECKED : MF_UNCHECKED),
                  cmd::kAutostart, L"Start with Windows");
    ::AppendMenuW(root.get(), MF_STRING, cmd::kOpenConfig, L"Open config.ini");
    ::AppendMenuW(root.get(), MF_STRING, cmd::kReload, L"Reload config");
    ::AppendMenuW(root.get(), MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(root.get(), MF_STRING, cmd::kExit, L"Exit");

    // Required so the menu closes when the user clicks elsewhere.
    ::SetForegroundWindow(owner);
    UINT flags = TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON;
    flags |= ::GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const UINT chosen = static_cast<UINT>(
        ::TrackPopupMenuEx(root.get(), flags, anchor.x, anchor.y, owner, nullptr));
    ::PostMessageW(owner, WM_NULL, 0, 0);
    return chosen;
}

}  // namespace opentb
