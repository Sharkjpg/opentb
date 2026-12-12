#include "config.hpp"

#include "config_template.hpp"
#include "win_handles.hpp"

#include <cwctype>

namespace opentb {
namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"opentb";

bool equalsNoCase(std::wstring_view a, std::wstring_view b) noexcept {
    return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                  static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring_view trim(std::wstring_view s) noexcept {
    while (!s.empty() && std::iswspace(s.front())) s.remove_prefix(1);
    while (!s.empty() && std::iswspace(s.back())) s.remove_suffix(1);
    return s;
}

std::wstring readString(const std::wstring& path, std::wstring_view section, const wchar_t* key) {
    wchar_t buf[128]{};
    ::GetPrivateProfileStringW(std::wstring(section).c_str(), key, L"", buf,
                               static_cast<DWORD>(std::size(buf)), path.c_str());
    return std::wstring(trim(buf));
}

bool parseBool(std::wstring_view s, bool fallback) noexcept {
    if (s.empty()) return fallback;
    for (auto t : {L"true", L"1", L"yes", L"on"})
        if (equalsNoCase(s, t)) return true;
    for (auto f : {L"false", L"0", L"no", L"off"})
        if (equalsNoCase(s, f)) return false;
    return fallback;
}

bool parseMode(std::wstring_view s, Mode& out) noexcept {
    for (std::size_t i = 0; i < kModeNames.size(); ++i) {
        if (equalsNoCase(s, kModeNames[i])) {
            out = static_cast<Mode>(i);
            return true;
        }
    }
    return false;
}

int hexDigit(wchar_t c) noexcept {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

// "#AARRGGBB" or "#RRGGBB" (alpha defaults to FF). '#' optional.
bool parseColor(std::wstring_view s, std::uint32_t& out) noexcept {
    if (!s.empty() && s.front() == L'#') s.remove_prefix(1);
    if (s.size() != 6 && s.size() != 8) return false;
    std::uint32_t v = 0;
    for (wchar_t c : s) {
        const int d = hexDigit(c);
        if (d < 0) return false;
        v = (v << 4) | static_cast<std::uint32_t>(d);
    }
    out = (s.size() == 6) ? (0xFF000000u | v) : v;
    return true;
}

std::wstring formatColor(std::uint32_t argb) {
    constexpr wchar_t kHex[] = L"0123456789ABCDEF";
    std::wstring s(9, L'#');
    for (int i = 0; i < 8; ++i) s[8 - i] = kHex[(argb >> (i * 4)) & 0xF];
    return s;
}

bool fileExists(const std::wstring& p) noexcept {
    const DWORD attr = ::GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

// Creates the file only if it does not exist yet. Writes CRLF line endings.
bool writeTemplate(const std::wstring& p) noexcept {
    UniqueFile f(::CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) return false;
    char buf[512];
    std::size_t n = 0;
    bool ok = true;
    auto flush = [&]() noexcept {
        DWORD written = 0;
        if (n && (!::WriteFile(f.get(), buf, static_cast<DWORD>(n), &written, nullptr) ||
                  written != n))
            ok = false;
        n = 0;
    };
    for (const char* c = kConfigTemplate; *c; ++c) {
        if (n + 2 > sizeof(buf)) flush();
        if (*c == '\n') buf[n++] = '\r';
        buf[n++] = *c;
    }
    flush();
    return ok;
}

std::wstring dirOf(const std::wstring& file) {
    const auto pos = file.find_last_of(L"\\/");
    return pos == std::wstring::npos ? std::wstring() : file.substr(0, pos + 1);
}

std::wstring quotedExePath() { return L"\"" + executablePath() + L"\""; }

}  // namespace

std::wstring executablePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

Config Config::defaults() noexcept {
    Config c;
    c[TaskbarState::Desktop] = {true, {Mode::Clear, 0x00000000u}};
    c[TaskbarState::VisibleWindow] = {false, {Mode::Acrylic, 0x40000000u}};
    c[TaskbarState::MaximizedWindow] = {true, {Mode::Blur, 0x00000000u}};
    c[TaskbarState::StartMenu] = {false, {Mode::Normal, 0x00000000u}};
    return c;
}

Appearance resolve(const Config& cfg, const MonitorState& st) noexcept {
    if (st.startOpen && cfg[TaskbarState::StartMenu].enabled)
        return cfg[TaskbarState::StartMenu].appearance;
    if (st.maximized && cfg[TaskbarState::MaximizedWindow].enabled)
        return cfg[TaskbarState::MaximizedWindow].appearance;
    if (st.visible && cfg[TaskbarState::VisibleWindow].enabled)
        return cfg[TaskbarState::VisibleWindow].appearance;
    return cfg[TaskbarState::Desktop].appearance;
}

ConfigStore::ConfigStore() {
    const std::wstring portable = dirOf(executablePath()) + L"config.ini";
    if (fileExists(portable) || writeTemplate(portable)) {
        path_ = portable;
        return;
    }
    // Exe folder is read-only (e.g. Program Files): use %LOCALAPPDATA%\opentb.
    wchar_t local[MAX_PATH]{};
    const DWORD n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        path_ = portable;  // Reads fall back to defaults; nothing else to do.
        return;
    }
    std::wstring dir = std::wstring(local) + L"\\opentb";
    ::CreateDirectoryW(dir.c_str(), nullptr);
    path_ = dir + L"\\config.ini";
    if (!fileExists(path_)) writeTemplate(path_);
}

Config ConfigStore::load() const {
    Config cfg = Config::defaults();
    if (!fileExists(path_)) return cfg;

    cfg.hideWin11Border =
        parseBool(readString(path_, L"General", L"Win11HideBorder"), cfg.hideWin11Border);
    cfg.trimWorkingSet =
        parseBool(readString(path_, L"General", L"TrimWorkingSet"), cfg.trimWorkingSet);
    cfg.win11XamlMode =
        parseBool(readString(path_, L"General", L"Win11XamlMode"), cfg.win11XamlMode);

    for (std::size_t i = 0; i < kStateCount; ++i) {
        StateConfig& sc = cfg.states[i];
        const auto section = kStateSections[i];
        if (static_cast<TaskbarState>(i) != TaskbarState::Desktop)
            sc.enabled = parseBool(readString(path_, section, L"Enabled"), sc.enabled);
        Mode m{};
        if (parseMode(readString(path_, section, L"Mode"), m)) sc.appearance.mode = m;
        std::uint32_t c = 0;
        if (parseColor(readString(path_, section, L"Color"), c)) sc.appearance.argb = c;
    }
    return cfg;
}

bool ConfigStore::saveState(TaskbarState state, const StateConfig& sc) const {
    const std::wstring section(kStateSections[static_cast<std::size_t>(state)]);
    const std::wstring mode(kModeNames[static_cast<std::size_t>(sc.appearance.mode)]);
    bool ok = ::WritePrivateProfileStringW(section.c_str(), L"Mode", mode.c_str(), path_.c_str());
    ok = ::WritePrivateProfileStringW(section.c_str(), L"Color",
                                      formatColor(sc.appearance.argb).c_str(), path_.c_str()) &&
         ok;
    if (state != TaskbarState::Desktop) {
        ok = ::WritePrivateProfileStringW(section.c_str(), L"Enabled",
                                          sc.enabled ? L"true" : L"false", path_.c_str()) &&
             ok;
    }
    return ok;
}

bool ConfigStore::saveGeneral(const wchar_t* key, bool value) const {
    return ::WritePrivateProfileStringW(L"General", key, value ? L"true" : L"false",
                                       path_.c_str()) != FALSE;
}

namespace autostart {

bool isEnabled() {
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    if (::RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, buf,
                       &size) != ERROR_SUCCESS)
        return false;
    return equalsNoCase(buf, quotedExePath());
}

bool setEnabled(bool enable) {
    HKEY raw = nullptr;
    if (::RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                          KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &raw,
                          nullptr) != ERROR_SUCCESS)
        return false;
    UniqueRegKey key(raw);
    if (!enable) {
        const LSTATUS st = ::RegDeleteValueW(key.get(), kRunValue);
        return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
    }
    const std::wstring value = quotedExePath();
    return ::RegSetValueExW(key.get(), kRunValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(value.c_str()),
                            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) ==
           ERROR_SUCCESS;
}

}  // namespace autostart
}  // namespace opentb
