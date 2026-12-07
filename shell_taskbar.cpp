#include "shell_taskbar.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cstdint>

namespace {
constexpr wchar_t Property[] = L"Vetra.HiddenTaskbar.v1";
constexpr wchar_t OrigStateProperty[] = L"Vetra.OrigTaskbarState.v1";
constexpr wchar_t SecondaryLayerProperty[] = L"Vetra.LayeredTaskbar.v1";
constexpr wchar_t PrimaryLayerProperty[] = L"Vetra.PrimaryLayer.v1";
constexpr wchar_t PrimaryRgnProperty[] = L"Vetra.PrimaryRgn.v1";
constexpr wchar_t BarTransparentProperty[] = L"Vetra.BarTransparent.v1";
constexpr wchar_t LegacyProperty[] = L"PrismDock.HiddenTaskbar.v1";
constexpr wchar_t RestoreMode[] = L"--restore-taskbar";

UINT taskbarState() {
    APPBARDATA data{sizeof(data)};
    return static_cast<UINT>(SHAppBarMessage(ABM_GETSTATE, &data));
}

void setTaskbarState(UINT state, bool force = false) {
    APPBARDATA data{sizeof(data)};
    data.hWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!data.hWnd || (!force && state == taskbarState())) return;
    data.lParam = state;
    SHAppBarMessage(ABM_SETSTATE, &data);
}

bool isDesktopOrShellClass(const wchar_t* cls) {
    return wcscmp(cls, L"Progman") == 0 ||
        wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"SHELLDLL_DefView") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 ||
        wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0;
}

void refitMaximizedWindows(HMONITOR monitor, const RECT& newWork) {
    if (!monitor || IsRectEmpty(&newWork)) return;
    struct Context {
        HMONITOR monitor;
        RECT work;
        DWORD selfPid;
    } ctx{monitor, newWork, GetCurrentProcessId()};

    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        const auto& c = *reinterpret_cast<const Context*>(lp);
        if (!IsWindowVisible(w) || IsIconic(w) || !IsZoomed(w)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == c.selfPid) return TRUE;
        if (MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST) != c.monitor) return TRUE;

        wchar_t cls[64]{};
        if (GetClassNameW(w, cls, ARRAYSIZE(cls)) && isDesktopOrShellClass(cls)) return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;

        const auto exStyle = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (exStyle & WS_EX_TOOLWINDOW) return TRUE;

        RECT wr{}, fr{};
        if (!GetWindowRect(w, &wr)) return TRUE;
        if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof(fr)))) fr = wr;

        const int leftInset = std::clamp<int>(fr.left - wr.left, 0, 24);
        const int topInset = std::clamp<int>(fr.top - wr.top, 0, 24);
        const int rightInset = std::clamp<int>(wr.right - fr.right, 0, 24);
        const int bottomInset = std::clamp<int>(wr.bottom - fr.bottom, 0, 24);

        const int tx = c.work.left - leftInset;
        const int ty = c.work.top - topInset;
        const int tw = (c.work.right + rightInset) - tx;
        const int th = (c.work.bottom + bottomInset) - ty;
        if (tw <= 100 || th <= 100) return TRUE;

        if (std::abs(wr.left - tx) > 2 || std::abs(wr.top - ty) > 2 ||
            std::abs((wr.right - wr.left) - tw) > 2 || std::abs((wr.bottom - wr.top) - th) > 2) {
            // Resize directly without sending WM_SETTINGCHANGE(SPI_SETWORKAREA), which would
            // wake Explorer's AppBar/work-area manager and cause endless flicker after monitor changes.
            SetWindowPos(w, nullptr, tx, ty, tw, th,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
}

bool shellBar(HWND window) {
    wchar_t name[40]{};
    GetClassNameW(window, name, ARRAYSIZE(name));
    return wcscmp(name, L"Shell_TrayWnd") == 0 || wcscmp(name, L"Shell_SecondaryTrayWnd") == 0;
}

bool ownerExited(HANDLE marker) {
    const DWORD pid = static_cast<DWORD>(reinterpret_cast<uintptr_t>(marker));
    const HANDLE owner = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!owner) return GetLastError() == ERROR_INVALID_PARAMETER;
    const bool exited = WaitForSingleObject(owner, 0) == WAIT_OBJECT_0;
    CloseHandle(owner);
    return exited;
}

constexpr LONG_PTR kNoRedirExStyle = 0x00200000L;

bool isPrimaryShellBar(HWND window) {
    wchar_t name[40]{};
    return GetClassNameW(window, name, ARRAYSIZE(name)) > 0 && wcscmp(name, L"Shell_TrayWnd") == 0;
}

bool barNeedsHide(HWND window, HANDLE owner) {
    if (!window || !IsWindow(window)) return false;
    if (!IsWindowVisible(window)) return true;
    if (GetPropW(window, Property) != owner) return true;
    RECT rgnBox{};
    if (GetWindowRgnBox(window, &rgnBox) != NULLREGION) return true;
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((style & WS_EX_TRANSPARENT) == 0) return true;
    const wchar_t* layerProp = isPrimaryShellBar(window) ? PrimaryLayerProperty : SecondaryLayerProperty;
    const bool ownLayer = GetPropW(window, layerProp) != nullptr;
    if ((style & kNoRedirExStyle) == 0 && (!(style & WS_EX_LAYERED) || ownLayer)) {
        if ((style & WS_EX_LAYERED) == 0) return true;
        BYTE alpha = 255;
        DWORD flags = 0;
        if (!GetLayeredWindowAttributes(window, nullptr, &alpha, &flags) || !(flags & LWA_ALPHA) || alpha != 0)
            return true;
    }
    return false;
}

// Visually and interactively hide Shell_TrayWnd / Shell_SecondaryTrayWnd WITHOUT calling SW_HIDE.
// Keeping WS_VISIBLE set ensures IsWindowVisible(FindWindowW(L"Shell_TrayWnd", nullptr)) and
// IsWindowVisible(TrayNotifyWnd) remain TRUE, preventing apps that poll for a visible taskbar at
// startup (e.g. Kaspersky VPN/Security, tray-first utilities) from stalling until Vetra exits.
void hideBarSurface(HWND window, HANDLE owner) {
    if (!shellBar(window)) return;
    RECT rgnBox{};
    if (GetWindowRgnBox(window, &rgnBox) != NULLREGION || !GetPropW(window, PrimaryRgnProperty)) {
        if (HRGN empty = CreateRectRgn(0, 0, 0, 0)) {
            if (SetWindowRgn(window, empty, FALSE)) SetPropW(window, PrimaryRgnProperty, owner);
            else DeleteObject(empty);
        }
    }
    auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!(style & WS_EX_TRANSPARENT)) {
        if (SetPropW(window, BarTransparentProperty, owner)) {
            style |= WS_EX_TRANSPARENT;
            SetWindowLongPtrW(window, GWL_EXSTYLE, style);
        }
    }
    const wchar_t* layerProp = isPrimaryShellBar(window) ? PrimaryLayerProperty : SecondaryLayerProperty;
    const bool ownLayer = GetPropW(window, layerProp) != nullptr;
    if ((style & kNoRedirExStyle) != 0 || ((style & WS_EX_LAYERED) && !ownLayer)) return;
    if (!SetPropW(window, layerProp, owner)) return;
    if (!(style & WS_EX_LAYERED)) {
        style |= WS_EX_LAYERED;
        SetWindowLongPtrW(window, GWL_EXSTYLE, style);
    }
    BYTE alpha{};
    DWORD flags{};
    if (GetLayeredWindowAttributes(window, nullptr, &alpha, &flags) && alpha == 0 && (flags & LWA_ALPHA)) return;
    if (!SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA)) {
        SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        RemovePropW(window, layerProp);
    }
}

void restoreBarSurface(HWND window) {
    bool changed = false;
    if (RemovePropW(window, PrimaryRgnProperty)) {
        SetWindowRgn(window, nullptr, TRUE);
        changed = true;
    } else {
        RECT rgnBox{};
        if (GetWindowRgnBox(window, &rgnBox) == NULLREGION) {
            SetWindowRgn(window, nullptr, TRUE);
            changed = true;
        }
    }
    if (RemovePropW(window, BarTransparentProperty)) {
        const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        if (style & WS_EX_TRANSPARENT) {
            SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~WS_EX_TRANSPARENT);
            changed = true;
        }
    }
    const bool removedPrimary = RemovePropW(window, PrimaryLayerProperty) != nullptr;
    const bool removedSecondary = RemovePropW(window, SecondaryLayerProperty) != nullptr;
    if (removedPrimary || removedSecondary) {
        SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA);
        const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        SetWindowLongPtrW(window, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
        changed = true;
    }
    if (changed) {
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }
}

BOOL CALLBACK hideBar(HWND window, LPARAM owner) {
    if (!shellBar(window)) return TRUE;
    auto marker = reinterpret_cast<HANDLE>(owner);
    if (GetPropW(window, LegacyProperty)) RemovePropW(window, LegacyProperty);
    const HANDLE current = GetPropW(window, Property);
    const bool unowned = !current || (current != marker && ownerExited(current));
    if (current != marker && (!unowned || !SetPropW(window, Property, marker))) return TRUE;
    hideBarSurface(window, marker);
    if (!IsWindowVisible(window)) ShowWindowAsync(window, SW_SHOWNOACTIVATE);
    return TRUE;
}

BOOL CALLBACK restoreBar(HWND window, LPARAM owner) {
    if (!shellBar(window)) return TRUE;
    const HANDLE current = GetPropW(window, Property);
    const HANDLE legacy = GetPropW(window, LegacyProperty);
    if (!owner || current == reinterpret_cast<HANDLE>(owner) || !current || ownerExited(current) || legacy) {
        if (current) RemovePropW(window, Property);
        if (legacy) RemovePropW(window, LegacyProperty);
        restoreBarSurface(window);
        ShowWindow(window, SW_SHOW);
        ShowWindowAsync(window, SW_SHOW);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }
    return TRUE;
}
struct WorkAreaExpandResult {
    bool attempted = false;
    bool rejected = false;
};

WorkAreaExpandResult expandAllMonitorWorkAreas() {
    WorkAreaExpandResult result{};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto& res = *reinterpret_cast<WorkAreaExpandResult*>(lp);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(mon, &info) || IsRectEmpty(&info.rcMonitor)) return TRUE;
        if (!EqualRect(&info.rcWork, &info.rcMonitor)) {
            res.attempted = true;
            RECT full = info.rcMonitor;
            if (SystemParametersInfoW(SPI_SETWORKAREA, 0, &full, 0)) {
                MONITORINFO after{sizeof(after)};
                if (GetMonitorInfoW(mon, &after) && EqualRect(&after.rcWork, &info.rcMonitor)) {
                    refitMaximizedWindows(mon, info.rcMonitor);
                } else {
                    res.rejected = true;
                }
            } else {
                res.rejected = true;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    return result;
}

void restoreMonitorWorkAreas(UINT targetState) {
    if (targetState & ABS_AUTOHIDE) return;
    EnumWindows([](HWND bar, LPARAM) -> BOOL {
        if (!shellBar(bar)) return TRUE;
        RECT tr{};
        if (!GetWindowRect(bar, &tr) || IsRectEmpty(&tr)) return TRUE;
        const HMONITOR mon = MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST);
        if (!mon) return TRUE;
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(mon, &info) || IsRectEmpty(&info.rcMonitor)) return TRUE;
        RECT work = info.rcMonitor;
        const int bw = tr.right - tr.left;
        const int bh = tr.bottom - tr.top;
        if (bw >= bh) {
            if (tr.top >= info.rcMonitor.bottom - 140) work.bottom = std::min(work.bottom, tr.top);
            else if (tr.bottom <= info.rcMonitor.top + 140) work.top = std::max(work.top, tr.bottom);
        } else {
            if (tr.left >= info.rcMonitor.right - 160) work.right = std::min(work.right, tr.left);
            else if (tr.right <= info.rcMonitor.left + 160) work.left = std::max(work.left, tr.right);
        }
        if (!EqualRect(&info.rcWork, &work)) {
            RECT apply = work;
            if (SystemParametersInfoW(SPI_SETWORKAREA, 0, &apply, 0)) {
                refitMaximizedWindows(mon, work);
            }
        }
        return TRUE;
    }, 0);
}
}

ShellTaskbar::~ShellTaskbar() { restore(); }

bool ShellTaskbar::start(bool deferAutohide) {
    if (guarded) {
        if (!deferAutohide) applyAutohide();
        else EnumWindows(hideBar, GetCurrentProcessId());
        return true;
    }
    const HWND primaryBar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const HANDLE savedProp = primaryBar ? GetPropW(primaryBar, OrigStateProperty) : nullptr;
    if (savedProp) {
        originalState = static_cast<UINT>(reinterpret_cast<uintptr_t>(savedProp) - 1);
    } else {
        const bool wasHiddenByDock = primaryBar && (!IsWindowVisible(primaryBar) ||
            GetPropW(primaryBar, Property) != nullptr || GetPropW(primaryBar, LegacyProperty) != nullptr ||
            GetPropW(primaryBar, PrimaryRgnProperty) != nullptr ||
            GetPropW(primaryBar, PrimaryLayerProperty) != nullptr ||
            GetPropW(primaryBar, BarTransparentProperty) != nullptr);
        originalState = taskbarState();
        if (wasHiddenByDock) originalState &= ~ABS_AUTOHIDE;
        if (primaryBar) SetPropW(primaryBar, OrigStateProperty,
            reinterpret_cast<HANDLE>(static_cast<uintptr_t>(originalState) + 1));
    }
    wchar_t image[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, image, ARRAYSIZE(image))) return false;
    HANDLE parent{};
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &parent,
        SYNCHRONIZE, TRUE, 0)) return false;

    SECURITY_ATTRIBUTES inheritSa{sizeof(inheritSa), nullptr, TRUE};
    if (cancelWatchdog) { CloseHandle(cancelWatchdog); cancelWatchdog = nullptr; }
    cancelWatchdog = CreateEventW(&inheritSa, TRUE, FALSE, nullptr);
    HANDLE inheritList[2]{parent, cancelWatchdog};
    const DWORD inheritCount = cancelWatchdog ? 2u : 1u;

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    auto* attributes = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, bytes));
    if (attributes && InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
        if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritList,
            inheritCount * sizeof(HANDLE), nullptr, nullptr)) {
            wchar_t command[MAX_PATH + 140]{};
            swprintf_s(command, L"\"%s\" %s %lu %llu %llu %u", image, RestoreMode, GetCurrentProcessId(),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(parent)),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cancelWatchdog)),
                originalState);
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
            startup.StartupInfo.wShowWindow = SW_HIDE;
            startup.lpAttributeList = attributes;
            PROCESS_INFORMATION process{};
            guarded = CreateProcessW(image, command, nullptr, nullptr, TRUE,
                EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &process);
            if (guarded) {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
            }
        }
        DeleteProcThreadAttributeList(attributes);
    }
    if (attributes) HeapFree(GetProcessHeap(), 0, attributes);
    CloseHandle(parent);
    if (!guarded && cancelWatchdog) { CloseHandle(cancelWatchdog); cancelWatchdog = nullptr; }
    if (guarded) {
        EnumWindows(hideBar, GetCurrentProcessId());
        if (!deferAutohide) applyAutohide();
    }
    return guarded;
}

void ShellTaskbar::applyAutohide(bool expandWorkArea) {
    if (!guarded) return;
    // Never turn on ABS_AUTOHIDE (Windows & Chromium reserve a 1-2px auto-hide strip at monitor.bottom,
    // leaving a visible desktop-wallpaper line under every maximized window and waking Explorer on edge hover).
    // Instead restore non-autohide if left over from an earlier run, hide the bar surface with WS_VISIBLE kept,
    // and silently expand rcWork to full rcMonitor so maximized windows span 100% edge-to-edge.
    if (!(originalState & ABS_AUTOHIDE) && (taskbarState() & ABS_AUTOHIDE)) {
        setTaskbarState(originalState, true);
    }
    EnumWindows(hideBar, GetCurrentProcessId());
    resetWorkAreaGuard();
    if (expandWorkArea) verifyWorkArea(true);
}

void ShellTaskbar::resetWorkAreaGuard() const {
    lastWorkExpandAt = 0;
    workRevertCount = 0;
    workAreaPaused = false;
    workPausedUntil = 0;
    workBackoffMs = 0;
}

void ShellTaskbar::verifyWorkArea(bool force) const {
    if (!guarded) return;
    const ULONGLONG nowTick = GetTickCount64();
    if (workAreaPaused) {
        // Timed backoff: retry once Explorer has settled, never a tight fight loop.
        if (nowTick < workPausedUntil) return;
        workAreaPaused = false;
        workRevertCount = 0;
        lastWorkExpandAt = 0;
    }
    if (!force && lastWorkExpandAt && nowTick - lastWorkExpandAt < 2000ULL) return;
    const auto res = expandAllMonitorWorkAreas();
    const auto pause = [&] {
        workBackoffMs = workBackoffMs ? std::min<ULONGLONG>(workBackoffMs * 2, 300000ULL) : 30000ULL;
        workAreaPaused = true;
        workPausedUntil = nowTick + workBackoffMs;
        lastWorkExpandAt = nowTick;
    };
    if (!res.attempted) {
        if (lastWorkExpandAt && nowTick - lastWorkExpandAt >= 15000ULL) {
            workRevertCount = 0;
            if (nowTick - lastWorkExpandAt >= 120000ULL) workBackoffMs = 0;
        }
        return;
    }
    if (res.rejected) { pause(); return; }
    if (lastWorkExpandAt && nowTick - lastWorkExpandAt < 15000ULL) {
        if (++workRevertCount >= 2) {
            // Explorer is actively reverting SPI_SETWORKAREA (e.g. after monitor disconnect).
            // Back off to prevent any desktop/window flicker loop.
            pause();
            return;
        }
    } else {
        workRevertCount = 0;
    }
    lastWorkExpandAt = nowTick;
}

void ShellTaskbar::hide(bool force) const {
    if (!guarded) return;
    if (!force) {
        const HANDLE selfMarker = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId()));
        bool needsApply = false;
        if (const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr); primary && barNeedsHide(primary, selfMarker))
            needsApply = true;
        if (!needsApply) {
            HWND secondary = nullptr;
            while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
                if (barNeedsHide(secondary, selfMarker)) { needsApply = true; break; }
            }
        }
        if (!needsApply) return;
    }
    EnumWindows(hideBar, GetCurrentProcessId());
}

void ShellTaskbar::revealPrimary(bool silent) const {
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const HANDLE selfMarker = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId()));
    if (guarded && taskbar && GetPropW(taskbar, Property) == selfMarker) {
        if (silent) hideBarSurface(taskbar, selfMarker);
        else restoreBarSurface(taskbar);
        ShowWindowAsync(taskbar, SW_SHOWNOACTIVATE);
    }
}

void ShellTaskbar::restore() {
    if (!guarded) return;
    guarded = false;
    const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    const HANDLE marker = primary ? GetPropW(primary, Property) : nullptr;
    const HANDLE selfMarker = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId()));
    const bool stillOwner = !marker || marker == selfMarker || ownerExited(marker);
    if (stillOwner) {
        if (primary) RemovePropW(primary, OrigStateProperty);
        EnumWindows(restoreBar, 0);
        setTaskbarState(originalState, true);
        EnumWindows(restoreBar, 0);
        restoreMonitorWorkAreas(originalState);
        SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
    }
    if (cancelWatchdog) {
        SetEvent(cancelWatchdog);
        CloseHandle(cancelWatchdog);
        cancelWatchdog = nullptr;
    }
}

void ShellTaskbar::restoreIfOrphaned() {
    if (guarded) return;
    const HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool orphaned = primary && (!IsWindowVisible(primary) ||
        GetPropW(primary, Property) != nullptr || GetPropW(primary, LegacyProperty) != nullptr ||
        GetPropW(primary, OrigStateProperty) != nullptr ||
        GetPropW(primary, PrimaryRgnProperty) != nullptr ||
        GetPropW(primary, PrimaryLayerProperty) != nullptr ||
        GetPropW(primary, BarTransparentProperty) != nullptr);
    if (!orphaned) return;
    UINT targetState = taskbarState() & ~ABS_AUTOHIDE;
    if (const HANDLE savedProp = GetPropW(primary, OrigStateProperty)) {
        targetState = static_cast<UINT>(reinterpret_cast<uintptr_t>(savedProp) - 1);
        RemovePropW(primary, OrigStateProperty);
    }
    EnumWindows(restoreBar, 0);
    setTaskbarState(targetState, true);
    EnumWindows(restoreBar, 0);
    restoreMonitorWorkAreas(targetState);
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
}

bool ShellTaskbar::runRestoreMode(const wchar_t* command) {
    DWORD owner = 0;
    unsigned long long handle = 0;
    unsigned long long cancelRaw = 0;
    unsigned state = 0;
    const int parsed4 = swscanf_s(command, L"--restore-taskbar %lu %llu %llu %u", &owner, &handle, &cancelRaw, &state);
    if (parsed4 != 4) {
        cancelRaw = 0;
        if (swscanf_s(command, L"--restore-taskbar %lu %llu %u", &owner, &handle, &state) != 3) return false;
    }
    HANDLE parent = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle));
    HANDLE cancel = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(cancelRaw));
    HANDLE waitHandles[2]{parent, cancel};
    const DWORD waitCount = cancel ? 2u : 1u;
    const DWORD waitRes = WaitForMultipleObjects(waitCount, waitHandles, FALSE, INFINITE);
    if (waitRes == WAIT_OBJECT_0) {
        const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
        const HANDLE marker = taskbar ? GetPropW(taskbar, Property) : nullptr;
        const bool stillOwner = !marker || marker == reinterpret_cast<HANDLE>(static_cast<uintptr_t>(owner)) || ownerExited(marker);
        if (stillOwner) {
            if (taskbar) {
                if (const HANDLE savedProp = GetPropW(taskbar, OrigStateProperty)) {
                    state = static_cast<UINT>(reinterpret_cast<uintptr_t>(savedProp) - 1);
                    RemovePropW(taskbar, OrigStateProperty);
                }
            }
            EnumWindows(restoreBar, owner);
            setTaskbarState(state, true);
            EnumWindows(restoreBar, owner);
            restoreMonitorWorkAreas(state);
            SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
        }
    }
    if (cancel) CloseHandle(cancel);
    CloseHandle(parent);
    return true;
}

void ShellTaskbar::expandWorkArea(HMONITOR monitor, RECT& work) const {
    if (!guarded) return;
    struct Area { HMONITOR monitor; RECT* work; } area{monitor, &work};
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        auto& area = *reinterpret_cast<Area*>(value);
        if (!shellBar(window) || GetPropW(window, Property) !=
            reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId())) ||
            MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) != area.monitor) return TRUE;
        RECT bar{};
        if (!GetWindowRect(window, &bar)) return TRUE;
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(area.monitor, &info)) return TRUE;
        auto& r = *area.work;
        if (bar.right - bar.left >= bar.bottom - bar.top) {
            if (bar.top <= r.bottom + 4 && bar.bottom >= info.rcMonitor.bottom - 4) r.bottom = info.rcMonitor.bottom;
            if (bar.bottom >= r.top - 4 && bar.top <= info.rcMonitor.top + 4) r.top = info.rcMonitor.top;
        } else {
            if (bar.left <= r.right + 4 && bar.right >= info.rcMonitor.right - 4) r.right = info.rcMonitor.right;
            if (bar.right >= r.left - 4 && bar.left <= info.rcMonitor.left + 4) r.left = info.rcMonitor.left;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&area));
}

ScreenReservation::~ScreenReservation() { release(); }

void ScreenReservation::release() {
    if (!active) return;
    active = false;
    RECT restore = monitorBounds;
    const HMONITOR mon = monitorHandle;
    monitorHandle = nullptr;
    monitorBounds = appliedWork = stripRect = {};
    lastVerifyAt = 0;
    revertCount = 0;
    verifyPaused = false;
    pausedUntil = 0;
    backoffMs = 0;
    MONITORINFO info{sizeof(info)};
    // Never apply a disconnected monitor's stale bounds to SPI_SETWORKAREA (which would corrupt the primary display).
    if (mon && !IsRectEmpty(&restore) && GetMonitorInfoW(mon, &info) && EqualRect(&info.rcMonitor, &restore)) {
        if (!EqualRect(&info.rcWork, &restore)) {
            SystemParametersInfoW(SPI_SETWORKAREA, 0, &restore, 0);
            refitMaximizedWindows(mon, restore);
        }
    }
}

bool ScreenReservation::place(HWND, const RECT& monitor, bool bottom, int thickness, RECT& strip) {
    if (IsRectEmpty(&monitor) || thickness <= 0 || thickness >= (monitor.bottom - monitor.top) / 2)
        return false;

    const HMONITOR mon = MonitorFromRect(&monitor, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;

    RECT newWork = monitor;
    RECT newStrip = monitor;
    if (bottom) {
        newWork.bottom = monitor.bottom - thickness;
        newStrip.top = monitor.bottom - thickness;
    } else {
        newWork.top = monitor.top + thickness;
        newStrip.bottom = monitor.top + thickness;
    }

    MONITORINFO info{sizeof(info)};
    const bool hasInfo = GetMonitorInfoW(mon, &info) != FALSE;
    const bool workMismatch = !hasInfo || !EqualRect(&info.rcWork, &newWork);
    if (!active || mon != monitorHandle || !EqualRect(&appliedWork, &newWork) || (workMismatch && !verifyPaused)) {
        // Use silent SPI_SETWORKAREA (fWinIni = 0, no SPIF_SENDCHANGE) instead of SHAppBarMessage.
        // Maximized windows read the updated rcWork natively, while Explorer's desktop IconLayouts
        // never receives a work-area shrink broadcast and desktop icons stay completely untouched.
        RECT apply = newWork;
        if (!SystemParametersInfoW(SPI_SETWORKAREA, 0, &apply, 0)) return false;
        monitorHandle = mon;
        monitorBounds = monitor;
        appliedWork = newWork;
        stripRect = newStrip;
        active = true;
        lastVerifyAt = GetTickCount64();
        revertCount = 0;
        verifyPaused = false;
        refitMaximizedWindows(mon, newWork);
    }

    strip = stripRect;
    return !IsRectEmpty(&strip);
}

void ScreenReservation::verify() const {
    if (!active || !monitorHandle || IsRectEmpty(&appliedWork)) return;
    const ULONGLONG nowTick = GetTickCount64();
    if (verifyPaused) {
        if (nowTick < pausedUntil) return;
        verifyPaused = false;
        revertCount = 0;
        lastVerifyAt = 0;
    }
    if (lastVerifyAt && nowTick - lastVerifyAt < 2000ULL) return;
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitorHandle, &info) || !EqualRect(&info.rcMonitor, &monitorBounds)) return;
    if (!EqualRect(&info.rcWork, &appliedWork)) {
        if (lastVerifyAt && nowTick - lastVerifyAt < 15000ULL) {
            if (++revertCount >= 2) {
                backoffMs = backoffMs ? std::min<ULONGLONG>(backoffMs * 2, 300000ULL) : 30000ULL;
                verifyPaused = true;
                pausedUntil = nowTick + backoffMs;
                lastVerifyAt = nowTick;
                return;
            }
        } else {
            revertCount = 0;
            if (lastVerifyAt && nowTick - lastVerifyAt >= 120000ULL) backoffMs = 0;
        }
        lastVerifyAt = nowTick;
        RECT apply = appliedWork;
        if (SystemParametersInfoW(SPI_SETWORKAREA, 0, &apply, 0))
            refitMaximizedWindows(monitorHandle, appliedWork);
    }
}
