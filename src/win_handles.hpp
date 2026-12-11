// RAII wrappers for every Win32 resource opentb owns.
#pragma once

#include <windows.h>

#include <utility>

namespace opentb {

// Generic unique owner. Traits supply: type, invalid(), valid(h), close(h).
template <typename Traits>
class UniqueHandle {
public:
    using value_type = typename Traits::type;

    UniqueHandle() noexcept = default;
    explicit UniqueHandle(value_type h) noexcept : h_(h) {}
    ~UniqueHandle() { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : h_(other.release()) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }

    [[nodiscard]] value_type get() const noexcept { return h_; }
    [[nodiscard]] explicit operator bool() const noexcept { return Traits::valid(h_); }

    [[nodiscard]] value_type release() noexcept {
        return std::exchange(h_, Traits::invalid());
    }

    void reset(value_type h = Traits::invalid()) noexcept {
        if (Traits::valid(h_)) Traits::close(h_);
        h_ = h;
    }

private:
    value_type h_ = Traits::invalid();
};

namespace traits {

struct KernelHandle {  // CreateMutexW, OpenProcess, ... (null on failure)
    using type = HANDLE;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    static void close(type h) noexcept { ::CloseHandle(h); }
};

struct FileHandle {  // CreateFileW (INVALID_HANDLE_VALUE on failure)
    using type = HANDLE;
    static type invalid() noexcept { return INVALID_HANDLE_VALUE; }
    static bool valid(type h) noexcept { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    static void close(type h) noexcept { ::CloseHandle(h); }
};

struct WinEventHook {
    using type = HWINEVENTHOOK;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept { ::UnhookWinEvent(h); }
};

struct Menu {
    using type = HMENU;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept { ::DestroyMenu(h); }
};

struct Window {
    using type = HWND;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept {
        if (::IsWindow(h)) ::DestroyWindow(h);
    }
};

struct Icon {
    using type = HICON;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept { ::DestroyIcon(h); }
};

struct RegKey {
    using type = HKEY;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept { ::RegCloseKey(h); }
};

struct Module {  // LoadLibraryW
    using type = HMODULE;
    static constexpr type invalid() noexcept { return nullptr; }
    static bool valid(type h) noexcept { return h != nullptr; }
    static void close(type h) noexcept { ::FreeLibrary(h); }
};

}  // namespace traits

using UniqueKernelHandle = UniqueHandle<traits::KernelHandle>;
using UniqueFile = UniqueHandle<traits::FileHandle>;
using UniqueWinEventHook = UniqueHandle<traits::WinEventHook>;
using UniqueMenu = UniqueHandle<traits::Menu>;
using UniqueWindow = UniqueHandle<traits::Window>;
using UniqueIcon = UniqueHandle<traits::Icon>;
using UniqueRegKey = UniqueHandle<traits::RegKey>;
using UniqueModule = UniqueHandle<traits::Module>;

// Runs a callable on scope exit unless dismissed.
template <typename F>
class ScopeExit {
public:
    explicit ScopeExit(F f) noexcept : f_(std::move(f)) {}
    ~ScopeExit() {
        if (active_) f_();
    }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    void dismiss() noexcept { active_ = false; }

private:
    F f_;
    bool active_ = true;
};

// A one-shot SetTimer timer bound to a window; killed on destruction.
class UniqueTimer {
public:
    UniqueTimer() noexcept = default;
    ~UniqueTimer() { kill(); }
    UniqueTimer(const UniqueTimer&) = delete;
    UniqueTimer& operator=(const UniqueTimer&) = delete;

    bool set(HWND hwnd, UINT_PTR id, UINT ms) noexcept {
        // Re-setting an existing id simply replaces its due time.
        if (::SetTimer(hwnd, id, ms, nullptr) == 0) return false;
        hwnd_ = hwnd;
        id_ = id;
        armed_ = true;
        return true;
    }
    void kill() noexcept {
        if (armed_) ::KillTimer(hwnd_, id_);
        armed_ = false;
    }
    [[nodiscard]] bool armed() const noexcept { return armed_; }

private:
    HWND hwnd_ = nullptr;
    UINT_PTR id_ = 0;
    bool armed_ = false;
};

}  // namespace opentb
