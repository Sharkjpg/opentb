// opentb_xaml.dll: the opt-in Windows 11 22H2+ helper.
//
// opentb asks Explorer, through the documented XAML Diagnostics API
// (InitializeXamlDiagnosticsEx), to load this DLL as a "TAP". From then on:
//   * Explorer tells us about every element added to or removed from its XAML
//     tree (OnVisualTreeChange). We keep only the taskbar's background
//     rectangles: Taskbar.TaskbarBackground > Grid > Rectangle#BackgroundFill
//     and Rectangle#BackgroundStroke.
//   * When opentb asks for it, those rectangles get Opacity 0, so the window's
//     DWM accent (set by opentb.exe as on Windows 10) shows through. Their
//     original opacity is saved and put back when opentb turns the mode off,
//     exits or dies.
// Nothing here polls. One thread sleeps in WaitForMultipleObjects; XAML work
// happens on Explorer's own UI threads, in a message-only window per thread.
// If a Windows update renames these elements, nothing matches and nothing
// changes: the taskbar keeps its normal look.

#include "../src/xaml_protocol.hpp"

#include <windows.h>

#include <inspectable.h>
#include <ocidl.h>
#include <unknwn.h>
#include <xamlom.h>

// winbase.h defines GetCurrentTime as a macro, which clashes with a WinRT method.
#undef GetCurrentTime
#include <windows.ui.xaml.h>

#include <cwchar>

namespace {

using ABI::Windows::UI::Xaml::IUIElement;
namespace proto = opentb::xaml;

constexpr std::size_t kMaxParents = 32;  // TaskbarBackground controls and their template Grids
constexpr std::size_t kMaxTargets = 64;  // rectangles (2 per taskbar)
constexpr std::size_t kMaxSinks = 16;    // one per Explorer UI thread that owns a taskbar
constexpr wchar_t kSinkClass[] = L"opentb.xaml.Sink";

struct Target {
    InstanceHandle handle;
    IUIElement* element;  // referenced; touched only on `thread`
    DWORD thread;
    bool stroke;
    bool applied;
    double savedOpacity;
};

struct Sink {
    DWORD thread;
    HWND hwnd;
};

SRWLOCK g_lock = SRWLOCK_INIT;  // guards the arrays below
InstanceHandle g_parents[kMaxParents];
std::size_t g_parentCount = 0;
Target g_targets[kMaxTargets];
std::size_t g_targetCount = 0;
Sink g_sinks[kMaxSinks];
std::size_t g_sinkCount = 0;

HMODULE g_module = nullptr;
IXamlDiagnostics* g_diag = nullptr;  // kept for the life of the process
volatile LONG g_siteActive = 0;
volatile LONG g_effective = 0;       // flags the UI threads should apply now
UINT g_applyMsg = 0;

HANDLE g_mapping = nullptr;
proto::Shared* g_shared = nullptr;
HANDLE g_event = nullptr;
HANDLE g_thread = nullptr;

struct Lock {
    Lock() noexcept { ::AcquireSRWLockExclusive(&g_lock); }
    ~Lock() { ::ReleaseSRWLockExclusive(&g_lock); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
};

bool equals(BSTR s, const wchar_t* lit) noexcept { return s && std::wcscmp(s, lit) == 0; }

bool isParent(InstanceHandle h) noexcept {
    for (std::size_t i = 0; i < g_parentCount; ++i)
        if (g_parents[i] == h) return true;
    return false;
}

// Runs on the UI thread that owns the targets. Applies g_effective to them.
// XAML is called without holding g_lock, so a re-entrant tree callback can
// never deadlock on it.
void applyOnThisThread() noexcept {
    const DWORD self = ::GetCurrentThreadId();
    const LONG flags = g_effective;

    Target work[kMaxTargets];
    std::size_t n = 0;
    LONG matched = 0;
    {
        Lock lock;
        matched = static_cast<LONG>(g_targetCount);
        for (std::size_t i = 0; i < g_targetCount; ++i) {
            const Target& t = g_targets[i];
            if (t.thread != self || !t.element) continue;
            work[n] = t;
            work[n].element->AddRef();
            ++n;
        }
    }
    if (g_shared) ::InterlockedExchange(&g_shared->matched, matched);

    for (std::size_t i = 0; i < n; ++i) {
        Target& t = work[i];
        const bool want = (flags & (t.stroke ? proto::kHideStroke : proto::kHideFill)) != 0;
        if (want && !t.applied) {
            double current = 1.0;
            if (SUCCEEDED(t.element->get_Opacity(&current)) &&
                SUCCEEDED(t.element->put_Opacity(0.0))) {
                t.savedOpacity = current;
                t.applied = true;
            }
        } else if (!want && t.applied) {
            if (SUCCEEDED(t.element->put_Opacity(t.savedOpacity))) t.applied = false;
        }
    }

    {
        Lock lock;
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j < g_targetCount; ++j) {
                if (g_targets[j].handle == work[i].handle) {
                    g_targets[j].applied = work[i].applied;
                    g_targets[j].savedOpacity = work[i].savedOpacity;
                    break;
                }
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) work[i].element->Release();
}

LRESULT CALLBACK sinkProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == g_applyMsg && g_applyMsg != 0) {
        applyOnThisThread();
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

// Called with g_lock held, on a UI thread.
void ensureSinkForThisThread() noexcept {
    const DWORD self = ::GetCurrentThreadId();
    for (std::size_t i = 0; i < g_sinkCount; ++i)
        if (g_sinks[i].thread == self) return;
    if (g_sinkCount == kMaxSinks) return;
    HWND hwnd = ::CreateWindowExW(0, kSinkClass, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                  g_module, nullptr);
    if (hwnd) g_sinks[g_sinkCount++] = Sink{self, hwnd};
}

// Called from the watcher thread: tell every UI thread to re-apply.
void broadcast() noexcept {
    Lock lock;
    for (std::size_t i = 0; i < g_sinkCount; ++i)
        ::PostMessageW(g_sinks[i].hwnd, g_applyMsg, 0, 0);
}

void recompute(bool ownerAlive) noexcept {
    LONG flags = 0;
    if (g_siteActive && ownerAlive && g_shared) flags = g_shared->flags;
    ::InterlockedExchange(&g_effective, flags);
    broadcast();
}

// ---------------------------------------------------------------------------
// Visual tree callback

class TreeCallback final : public IVisualTreeServiceCallback2 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IVisualTreeServiceCallback) ||
            riid == __uuidof(IVisualTreeServiceCallback2)) {
            *out = static_cast<IVisualTreeServiceCallback2*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // Static object: the DLL is pinned, so reference counting is not needed.
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    // Element BSTRs are left alone: their ownership is not documented, and
    // freeing memory we do not own would be worse than a small leak.
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation,
                                                 VisualElement element,
                                                 VisualMutationType mutation) override {
        if (mutation == Add) onAdd(relation.Parent, element);
        else if (mutation == Remove) onRemove(element.Handle);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState,
                                                    LPCWSTR) override {
        return S_OK;
    }

private:
    static void onAdd(InstanceHandle parent, const VisualElement& e) {
        if (equals(e.Type, L"Taskbar.TaskbarBackground")) {
            Lock lock;
            if (g_parentCount < kMaxParents) g_parents[g_parentCount++] = e.Handle;
            return;
        }
        if (equals(e.Type, L"Windows.UI.Xaml.Controls.Grid")) {
            Lock lock;
            if (isParent(parent) && g_parentCount < kMaxParents)
                g_parents[g_parentCount++] = e.Handle;  // the control's template root
            return;
        }
        if (!equals(e.Type, L"Windows.UI.Xaml.Shapes.Rectangle")) return;
        const bool fill = equals(e.Name, L"BackgroundFill");
        const bool stroke = equals(e.Name, L"BackgroundStroke");
        if (!fill && !stroke) return;
        {
            Lock lock;
            if (!isParent(parent) || g_targetCount == kMaxTargets) return;
        }

        IUIElement* ui = nullptr;
        IInspectable* insp = nullptr;
        if (!g_diag || FAILED(g_diag->GetIInspectableFromHandle(e.Handle, &insp)) || !insp)
            return;
        insp->QueryInterface(__uuidof(IUIElement), reinterpret_cast<void**>(&ui));
        insp->Release();
        if (!ui) return;

        {
            Lock lock;
            if (g_targetCount == kMaxTargets) {
                ui->Release();
                return;
            }
            g_targets[g_targetCount++] =
                Target{e.Handle, ui, ::GetCurrentThreadId(), stroke, false, 1.0};
            ensureSinkForThisThread();
        }
        applyOnThisThread();  // a re-created taskbar gets the current state at once
    }

    static void onRemove(InstanceHandle handle) {
        IUIElement* drop = nullptr;
        {
            Lock lock;
            for (std::size_t i = 0; i < g_parentCount; ++i) {
                if (g_parents[i] == handle) {
                    g_parents[i] = g_parents[--g_parentCount];
                    return;
                }
            }
            for (std::size_t i = 0; i < g_targetCount; ++i) {
                if (g_targets[i].handle == handle) {
                    drop = g_targets[i].element;
                    g_targets[i] = g_targets[--g_targetCount];
                    break;
                }
            }
        }
        if (drop) drop->Release();
    }
};

TreeCallback g_callback;

// ---------------------------------------------------------------------------
// Watcher thread: advises the tree service, then sleeps until opentb writes a
// new state or the opentb process ends.

DWORD WINAPI adviseThread(void* param) {
    // AdviseVisualTreeChange walks the existing tree on the UI thread and waits
    // for it, so it must never be called from the UI thread itself.
    auto* tree = static_cast<IVisualTreeService*>(param);
    tree->AdviseVisualTreeChange(&g_callback);
    tree->Release();
    return 0;
}

DWORD WINAPI watcherThread(void*) {
    HANDLE owner = nullptr;
    LONG ownerPid = 0;
    for (;;) {
        // Follow whichever opentb process wrote last.
        const LONG pid = g_shared ? g_shared->ownerPid : 0;
        if (pid != ownerPid) {
            if (owner) ::CloseHandle(owner);
            owner = pid ? ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid)) : nullptr;
            ownerPid = pid;
        }
        // If the owner cannot be opened (e.g. it runs elevated) we still honour
        // its requests; opentb restores on exit and on crash by itself.
        recompute(pid != 0);

        HANDLE handles[2] = {g_event, owner};
        const DWORD count = owner ? 2 : 1;
        const DWORD r = ::WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0 + 1) {
            // opentb exited or crashed: put the taskbar back.
            ::CloseHandle(owner);
            owner = nullptr;
            ownerPid = 0;
            if (g_shared) {
                ::InterlockedCompareExchange(&g_shared->ownerPid, 0, pid);
                ::InterlockedExchange(&g_shared->flags, 0);
            }
        } else if (r != WAIT_OBJECT_0) {
            ::Sleep(1000);  // should not happen; avoid a busy loop if it does
        }
    }
}

bool createSharedObjects() noexcept {
    if (g_shared) return true;
    const DWORD pid = ::GetCurrentProcessId();
    wchar_t name[proto::kNameLen];
    proto::mappingName(name, pid);
    g_mapping = ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(proto::Shared), name);
    if (!g_mapping) return false;
    g_shared = static_cast<proto::Shared*>(
        ::MapViewOfFile(g_mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(proto::Shared)));
    if (!g_shared) return false;
    g_shared->magic = proto::kMagic;
    g_shared->version = proto::kVersion;

    proto::eventName(name, pid);
    g_event = ::CreateEventW(nullptr, FALSE, FALSE, name);
    return g_event != nullptr;
}

// ---------------------------------------------------------------------------
// The TAP object Explorer creates.

class Tap final : public IObjectWithSite {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) {
            *out = static_cast<IObjectWithSite*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override {
        if (!site) {
            // Diagnostics detached: restore everything we changed.
            ::InterlockedExchange(&g_siteActive, 0);
            if (g_shared) ::InterlockedExchange(&g_shared->attached, 0);
            recompute(false);
            return S_OK;
        }
        if (g_siteActive) return S_OK;  // already connected; ignore a second injection

        IXamlDiagnostics* diag = nullptr;
        if (FAILED(site->QueryInterface(__uuidof(IXamlDiagnostics),
                                        reinterpret_cast<void**>(&diag))) || !diag)
            return E_NOINTERFACE;
        IVisualTreeService* tree = nullptr;
        if (FAILED(diag->QueryInterface(__uuidof(IVisualTreeService),
                                        reinterpret_cast<void**>(&tree))) || !tree) {
            diag->Release();
            return E_NOINTERFACE;
        }

        // Keep the DLL mapped for the life of Explorer: our window procedure
        // and callback objects must never be unloaded under it.
        HMODULE pinned = nullptr;
        ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(&sinkProc), &pinned);

        if (!g_applyMsg) g_applyMsg = ::RegisterWindowMessageW(L"opentb.xaml.apply");
        static bool classRegistered = false;
        if (!classRegistered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &sinkProc;
            wc.hInstance = g_module;
            wc.lpszClassName = kSinkClass;
            classRegistered = ::RegisterClassExW(&wc) != 0;
        }
        if (!createSharedObjects() || !classRegistered || !g_applyMsg) {
            tree->Release();
            diag->Release();
            return E_FAIL;
        }

        if (g_diag) g_diag->Release();
        g_diag = diag;
        ::InterlockedExchange(&g_siteActive, 1);
        ::InterlockedExchange(&g_shared->attached, 1);

        HANDLE advise = ::CreateThread(nullptr, 64 * 1024, &adviseThread, tree,
                                       STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!advise) {
            tree->Release();
            ::InterlockedExchange(&g_siteActive, 0);
            ::InterlockedExchange(&g_shared->attached, 0);
            return E_FAIL;
        }
        ::CloseHandle(advise);

        if (!g_thread)
            g_thread = ::CreateThread(nullptr, 64 * 1024, &watcherThread, nullptr,
                                      STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        ::SetEvent(g_event);  // pick up whatever opentb has written already
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!g_diag) return E_FAIL;
        return g_diag->QueryInterface(riid, out);
    }
};

Tap g_tap;

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *out = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        return g_tap.QueryInterface(riid, out);
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

Factory g_factory;

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        ::DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (clsid != opentb::xaml::kTapClsid) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, out);
}

HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }

}  // extern "C"
