#include "dock.h"
#include <UIAutomation.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <oleacc.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <string_view>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cwctype>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "oleacc.lib")

namespace {
using Microsoft::WRL::ComPtr;

struct ScopedHighResTimer {
    bool active = false;
    ScopedHighResTimer() noexcept { active = (timeBeginPeriod(1) == TIMERR_NOERROR); }
    ~ScopedHighResTimer() { if (active) timeEndPeriod(1); }
    ScopedHighResTimer(const ScopedHighResTimer&) = delete;
    ScopedHighResTimer& operator=(const ScopedHighResTimer&) = delete;
};

struct ScopedBackgroundPriority {
    int prev = THREAD_PRIORITY_NORMAL;
    bool active = false;
    ScopedBackgroundPriority() noexcept {
        // Use THREAD_PRIORITY_BELOW_NORMAL instead of THREAD_MODE_BACKGROUND_BEGIN:
        // background I/O/memory throttling while holding Process Heap, Loader, or GDI+ locks
        // causes multi-second priority inversion freezes on the UI thread!
        prev = GetThreadPriority(GetCurrentThread());
        active = (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) != FALSE);
    }
    ~ScopedBackgroundPriority() {
        if (active && prev != THREAD_PRIORITY_ERROR_RETURN) SetThreadPriority(GetCurrentThread(), prev);
    }
    ScopedBackgroundPriority(const ScopedBackgroundPriority&) = delete;
    ScopedBackgroundPriority& operator=(const ScopedBackgroundPriority&) = delete;
};

struct CloakedMenuRecord {
    HWND hwnd{};
    RECT origRect{};
    ULONGLONG cloakedAt = 0;
    bool executed = false;
    ULONGLONG dismissStartedAt = 0;
    int dismissRetries = 0;
};

std::mutex gCloakMutex;
HWND gOverflowPlacementHwnd = nullptr;
RECT gOverflowPlacement{};
std::vector<CloakedMenuRecord> gCloakedMenus;
std::vector<CloakedMenuRecord> gDeferredUncloakMenus;
std::mutex gOverflowEventMutex;
HANDLE gOverflowReadyEvent = nullptr;
HANDLE gPopupReadyEvent = nullptr;

// Laser-focused WinEvent guard thread:
//  - Overflow containment hooks ONLY explorerPid (zero global EVENT_OBJECT_LOCATIONCHANGE storm!)
//  - Popup menu cloaking hooks ONLY CREATE/SHOW/MENUPOPUPSTART/FOREGROUND during the tiny active trigger window.
constexpr UINT kGuardMsgSetMode = WM_APP + 41;
std::mutex gGuardLifecycleMutex;
std::thread gGuardThread;
DWORD gGuardTid = 0;
HANDLE gGuardReadyEv = nullptr;
HANDLE gGuardSyncEv = nullptr;
std::atomic<bool> gGuardOverflowActive{false};
std::atomic<bool> gGuardPopupActive{false};
std::atomic<bool> gGuardHideTaskbar{false};
std::atomic<HWND> gGuardNotifyHwnd{nullptr};
std::atomic<HWND> gGuardPanelHwnd{nullptr};
std::atomic<HWND> gGuardDetectedMenu{nullptr};
std::atomic<ULONGLONG> gOverflowWatchUntil{0};
std::mutex gGuardFilterMutex;
std::unordered_set<HWND> gGuardPreVisible;
std::unordered_set<HWND> gGuardIgnored;
Text gGuardExpectedStem;
DWORD gGuardOwnerPid = 0;

void signalOverflowReadyEvent() {
    std::lock_guard lock(gOverflowEventMutex);
    if (gOverflowReadyEvent) SetEvent(gOverflowReadyEvent);
}

void signalPopupReadyEvent() {
    std::lock_guard lock(gOverflowEventMutex);
    if (gPopupReadyEvent) SetEvent(gPopupReadyEvent);
}

Text toLowerText(const wchar_t* text) {
    if (!text || !*text) return {};
    Text lower;
    for (const wchar_t* p = text; *p; ++p) lower.push_back(static_cast<wchar_t>(std::towlower(*p)));
    return lower;
}

bool containsCI(const wchar_t* text, const wchar_t* needle) {
    if (!text || !*text || !needle || !*needle) return false;
    return toLowerText(text).find(toLowerText(needle)) != Text::npos;
}

bool isChevronText(const wchar_t* text) {
    return containsCI(text, L"gizli simge") || containsCI(text, L"hidden icon") ||
        containsCI(text, L"overflow") || containsCI(text, L"chevron");
}

bool isOverflowWindow(HWND w) {
    if (!w) return false;
    wchar_t cls[64]{};
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls))) return false;
    return wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
        wcscmp(cls, L"NotifyIconOverflowWindow") == 0;
}

HWND findAnyOverflow() {
    for (const wchar_t* cls : {L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow"}) {
        if (const HWND w = FindWindowW(cls, nullptr)) return w;
    }
    return nullptr;
}

HWND findVisibleOverflow() {
    for (const wchar_t* cls : {L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow"}) {
        if (const HWND w = FindWindowW(cls, nullptr); w && IsWindowVisible(w)) return w;
    }
    return nullptr;
}

bool isWin32MenuClass(HWND w) {
    if (!w || !IsWindow(w)) return false;
    wchar_t cls[32]{};
    return GetClassNameW(w, cls, ARRAYSIZE(cls)) > 0 && wcscmp(cls, L"#32768") == 0;
}

HMENU nativePopupHandle(HWND window) {
    for (const LONG object : {OBJID_CLIENT, OBJID_MENU}) {
        MENUBARINFO info{sizeof(info)};
        if (GetMenuBarInfo(window, object, 0, &info) && IsMenu(info.hMenu)) return info.hMenu;
    }
    DWORD_PTR handle{};
    if (SendMessageTimeoutW(window, 0x01E1 /*MN_GETHMENU*/, 0, 0, SMTO_ABORTIFHUNG, 120, &handle) &&
        IsMenu(reinterpret_cast<HMENU>(handle))) return reinterpret_cast<HMENU>(handle);
    return nullptr;
}

HWND findWin32MenuForHandle(HMENU target, HWND exclude = nullptr) {
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, L"#32768", nullptr)) != nullptr) {
        if (w == exclude || !IsWindowVisible(w)) continue;
        if (!target || nativePopupHandle(w) == target) return w;
    }
    return nullptr;
}

bool isOnAnyMonitor(const RECT& rc);

void moveOverflowOffscreen(HWND overflow) {
    if (!overflow || !IsWindow(overflow)) return;
    const int offX = GetSystemMetrics(SM_XVIRTUALSCREEN) - 4000;
    const int offY = GetSystemMetrics(SM_YVIRTUALSCREEN) - 4000;
    RECT rect{};
    if (!GetWindowRect(overflow, &rect) || (rect.left == offX && rect.top == offY)) return;
    if (IsWindowVisible(overflow) && MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) {
        std::lock_guard lock(gCloakMutex);
        gOverflowPlacementHwnd = overflow;
        gOverflowPlacement = rect;
    }
    SetWindowPos(overflow, nullptr, offX, offY, 0, 0, SWP_ASYNCWINDOWPOS |
        SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
}

void restoreWindowsOverflowPosition(HWND overflow, HWND taskbar) {
    RECT rect{};
    if (!GetWindowRect(overflow, &rect) || MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) return;

    RECT original{};
    {
        std::lock_guard lock(gCloakMutex);
        if (gOverflowPlacementHwnd == overflow) original = gOverflowPlacement;
    }
    if (!MonitorFromRect(&original, MONITOR_DEFAULTTONULL)) {
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromWindow(taskbar, MONITOR_DEFAULTTOPRIMARY), &monitor)) return;
        const int width = rect.right - rect.left;
        const int height = rect.bottom - rect.top;
        original.left = std::max(monitor.rcWork.left, monitor.rcWork.right - width - 12);
        original.top = std::max(monitor.rcWork.top, monitor.rcWork.bottom - height - 52);
    }
    SetWindowPos(overflow, HWND_TOP, original.left, original.top, 0, 0, SWP_ASYNCWINDOWPOS |
        SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
}

void safeSetForeground(HWND target) {
    if (!target || !IsWindowVisible(target) || GetForegroundWindow() == target) return;
    SetForegroundWindow(target);
}

bool tryInvoke(IUIAutomationElement* element);
bool invokeTrayOverflowWithUia(IUIAutomation* automation, HWND taskbar, bool requireVisibleBounds,
                               ComPtr<IUIAutomationElement>* outChevron = nullptr);

void dismissOverflowWindow(HWND overflow, HWND foregroundRestore = nullptr,
                           IUIAutomation* uia = nullptr, HWND taskbar = nullptr,
                           bool preserveForeground = false,
                           IUIAutomationElement* cachedChevron = nullptr) {
    if (!overflow || !IsWindow(overflow)) return;
    moveOverflowOffscreen(overflow);
    if (!IsWindowVisible(overflow)) return;

    wchar_t cls[64]{};
    GetClassNameW(overflow, cls, ARRAYSIZE(cls));
    const bool isXamlIsland = (wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0);

    if (!isXamlIsland) {
        PostMessageW(overflow, WM_CLOSE, 0, 0);
        ShowWindowAsync(overflow, SW_HIDE);
        return;
    }

    // Windows 11's TopLevelWindowForOverflowXamlIsland maintains an internal XAML IsOpen state.
    // NEVER force ShowWindowAsync(SW_HIDE) on it (doing so desyncs Explorer's open/close toggle!).
    // Instead trigger native light-dismiss so Explorer itself flips IsOpen = false cleanly.
    if (!preserveForeground && foregroundRestore && IsWindow(foregroundRestore) &&
        IsWindowVisible(foregroundRestore) && foregroundRestore != overflow) {
        safeSetForeground(foregroundRestore);
    }
    PostMessageW(overflow, WM_ACTIVATE, WA_INACTIVE, 0);

    ScopedHighResTimer hiRes;
    for (int w = 0; w < 18 && IsWindow(overflow) && IsWindowVisible(overflow); ++w) {
        moveOverflowOffscreen(overflow);
        Sleep(2);
    }

    // Target VK_ESCAPE directly to the overflow HWND (never global SendInput, which can race
    // with SetForegroundWindow(panel) and accidentally close Vetra's own panel!).
    if (IsWindow(overflow) && IsWindowVisible(overflow) && GetForegroundWindow() == overflow) {
        PostMessageW(overflow, WM_KEYDOWN, VK_ESCAPE, 0x00010001);
        PostMessageW(overflow, WM_KEYUP, VK_ESCAPE, 0xC0010001);
        if (const HWND bridge = FindWindowExW(overflow, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr)) {
            PostMessageW(bridge, WM_KEYDOWN, VK_ESCAPE, 0x00010001);
            PostMessageW(bridge, WM_KEYUP, VK_ESCAPE, 0xC0010001);
        }
        for (int w = 0; w < 16 && IsWindow(overflow) && IsWindowVisible(overflow); ++w) {
            moveOverflowOffscreen(overflow);
            Sleep(2);
        }
    }

    // Final clean fallback: toggle chevron via UIA ONCE so Explorer flips its own IsOpen state to false.
    if (IsWindow(overflow) && IsWindowVisible(overflow)) {
        moveOverflowOffscreen(overflow);
        bool toggled = cachedChevron && tryInvoke(cachedChevron);
        if (!toggled && uia && taskbar && IsWindow(taskbar)) {
            toggled = invokeTrayOverflowWithUia(uia, taskbar, false, nullptr);
        }
        if (toggled) {
            for (int w = 0; w < 18 && IsWindow(overflow) && IsWindowVisible(overflow); ++w) {
                moveOverflowOffscreen(overflow);
                Sleep(2);
            }
        }
    }
}

bool isCloakedMenu(HWND w) {
    if (!w) return false;
    std::lock_guard lock(gCloakMutex);
    return std::any_of(gCloakedMenus.begin(), gCloakedMenus.end(),
        [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
}

bool cloakedOrigRect(HWND w, RECT& out) {
    std::lock_guard lock(gCloakMutex);
    const auto it = std::find_if(gCloakedMenus.begin(), gCloakedMenus.end(),
        [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
    if (it == gCloakedMenus.end()) return false;
    if ((it->origRect.right - it->origRect.left) < 16 || (it->origRect.bottom - it->origRect.top) < 12)
        return false;
    out = it->origRect;
    return true;
}

void cloakMenuWindow(HWND w, bool = true) {
    if (!w || !IsWindowVisible(w)) return;
    RECT rc{};
    if (!GetWindowRect(w, &rc) || rc.right - rc.left < 16 || rc.bottom - rc.top < 12) return;
    const int offX = GetSystemMetrics(SM_XVIRTUALSCREEN) - 4000;
    const int offY = GetSystemMetrics(SM_YVIRTUALSCREEN) - 4000;
    if (rc.left == offX && rc.top == offY) return;

    std::lock_guard lock(gCloakMutex);
    auto active = std::find_if(gCloakedMenus.begin(), gCloakedMenus.end(),
        [w](const CloakedMenuRecord& record) { return record.hwnd == w; });
    if (active == gCloakedMenus.end()) {
        std::erase_if(gDeferredUncloakMenus, [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
        gCloakedMenus.push_back({w, rc, GetTickCount64()});
    }
    SetWindowPos(w, nullptr, offX, offY, 0, 0, SWP_ASYNCWINDOWPOS | SWP_NOSIZE |
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
}

void applyRestoreCloakedRecord(const CloakedMenuRecord& rec) {
    if (!IsWindow(rec.hwnd)) return;
    if (isOnAnyMonitor(rec.origRect)) {
        SetWindowPos(rec.hwnd, nullptr, rec.origRect.left, rec.origRect.top, 0, 0,
            SWP_ASYNCWINDOWPOS | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
            SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
        return;
    }
    RECT curRc{};
    if (GetWindowRect(rec.hwnd, &curRc) && !isOnAnyMonitor(curRc)) {
        MONITORINFO mi{sizeof(mi)};
        const HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            const int w = std::max(100, static_cast<int>(curRc.right - curRc.left));
            const int h = std::max(80, static_cast<int>(curRc.bottom - curRc.top));
            const int x = mi.rcWork.left + std::max(0, static_cast<int>(mi.rcWork.right - mi.rcWork.left - w) / 2);
            const int y = mi.rcWork.top + std::max(0, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top - h) / 2);
            SetWindowPos(rec.hwnd, nullptr, x, y, 0, 0,
                SWP_ASYNCWINDOWPOS | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
        }
    }
}

void uncloakMenuWindow(HWND w, bool force = false, bool executed = false) {
    CloakedMenuRecord rec{};
    {
        std::lock_guard lock(gCloakMutex);
        const auto it = std::find_if(gCloakedMenus.begin(), gCloakedMenus.end(),
            [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
        if (it == gCloakedMenus.end()) return;
        rec = *it;
        gCloakedMenus.erase(it);
    }
    if (!w || !IsWindow(w)) return;
    // Never uncloak a menu window while it is still visible on-screen (causes a flash right before Vetra's UI).
    if (!force && IsWindowVisible(w)) {
        rec.executed = executed;
        rec.dismissStartedAt = GetTickCount64();
        rec.dismissRetries = 0;
        std::lock_guard lock(gCloakMutex);
        std::erase_if(gDeferredUncloakMenus, [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
        gDeferredUncloakMenus.push_back(rec);
        return;
    }
    applyRestoreCloakedRecord(rec);
}

void clearDeferredUncloakFor(HWND w) {
    if (!w) return;
    std::lock_guard lock(gCloakMutex);
    std::erase_if(gDeferredUncloakMenus, [w](const CloakedMenuRecord& r) { return r.hwnd == w; });
}

ComPtr<IUIAutomation> createUiaClient() {
    ComPtr<IUIAutomation> instance;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&instance))))
        CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&instance));
    ComPtr<IUIAutomation2> bounded;
    if (instance && SUCCEEDED(instance.As(&bounded))) {
        bounded->put_ConnectionTimeout(200);
        bounded->put_TransactionTimeout(300);
    }
    return instance;
}

ComPtr<IUIAutomationCacheRequest> createOverflowButtonCacheReq(IUIAutomation* uia) {
    ComPtr<IUIAutomationCacheRequest> req;
    if (uia && SUCCEEDED(uia->CreateCacheRequest(&req)) && req) {
        req->AddProperty(UIA_NamePropertyId);
        req->AddProperty(UIA_LegacyIAccessibleNamePropertyId);
        req->AddProperty(UIA_HelpTextPropertyId);
        req->AddProperty(UIA_AutomationIdPropertyId);
        req->AddProperty(UIA_ClassNamePropertyId);
        req->AddProperty(UIA_BoundingRectanglePropertyId);
        req->AddProperty(UIA_RuntimeIdPropertyId);
        req->AddProperty(UIA_IsOffscreenPropertyId);
        req->put_TreeScope(TreeScope_Element);
    }
    return req;
}

ComPtr<IUIAutomationCacheRequest> createChevronButtonCacheReq(IUIAutomation* uia) {
    ComPtr<IUIAutomationCacheRequest> req;
    if (uia && SUCCEEDED(uia->CreateCacheRequest(&req)) && req) {
        req->AddProperty(UIA_NamePropertyId);
        req->AddProperty(UIA_AutomationIdPropertyId);
        req->AddProperty(UIA_ClassNamePropertyId);
        req->AddProperty(UIA_BoundingRectanglePropertyId);
        req->put_TreeScope(TreeScope_Element);
    }
    return req;
}

ComPtr<IUIAutomationCacheRequest> createPopupMenuCacheReq(IUIAutomation* uia) {
    ComPtr<IUIAutomationCacheRequest> req;
    if (uia && SUCCEEDED(uia->CreateCacheRequest(&req)) && req) {
        req->AddProperty(UIA_ControlTypePropertyId);
        req->AddProperty(UIA_NamePropertyId);
        req->AddProperty(UIA_BoundingRectanglePropertyId);
        req->AddProperty(UIA_IsEnabledPropertyId);
        req->AddProperty(UIA_IsOffscreenPropertyId);
        req->AddProperty(UIA_LegacyIAccessibleNamePropertyId);
        req->AddProperty(UIA_LegacyIAccessibleStatePropertyId);
        req->AddProperty(UIA_ToggleToggleStatePropertyId);
        req->AddProperty(UIA_SelectionItemIsSelectedPropertyId);
        req->AddProperty(UIA_ExpandCollapseExpandCollapseStatePropertyId);
        req->AddProperty(UIA_IsInvokePatternAvailablePropertyId);
        req->AddProperty(UIA_IsTogglePatternAvailablePropertyId);
        req->put_TreeScope(TreeScope_Element);
    }
    return req;
}

bool isWindowCloakedByDwm(HWND w) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

bool isWindowTransparentAlpha(HWND w) {
    if ((GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_LAYERED) == 0) return false;
    BYTE alpha = 255;
    DWORD flags = 0;
    return GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) != 0 && alpha == 0;
}

bool isOnAnyMonitor(const RECT& rc) {
    return !IsRectEmpty(&rc) && MonitorFromRect(&rc, MONITOR_DEFAULTTONULL) != nullptr;
}

bool isNearOffscreenAnchor(const RECT& rc) {
    if (IsRectEmpty(&rc)) return false;
    const int offX = GetSystemMetrics(SM_XVIRTUALSCREEN) - 4000;
    const int offY = GetSystemMetrics(SM_YVIRTUALSCREEN) - 4000;
    return rc.left >= offX - 1200 && rc.left <= offX + 1600 &&
        rc.top >= offY - 1200 && rc.top <= offY + 1600;
}

struct PopupDetectContext {
    HWND dockHwnd{};
    HWND panelHwnd{};
    HWND preForeground{};
    HWND lastPopupHwnd{};
    HWND capturedMenuHwnd{};
    DWORD ownerPid = 0;
    Text expectedStem;
    POINT actionPoint{};
    POINT nativeClick{};
    bool executeMode = false;
    bool sawPopup = false;
    std::vector<Dock::TrayWindowSnap> preWindows;
    std::vector<HWND> ignoredPopups;
};

void snapshotPreWindows(PopupDetectContext& ctx) {
    ctx.preWindows.clear();
    ctx.ignoredPopups.clear();
    ctx.preForeground = GetForegroundWindow();
    std::unordered_set<HWND> preVis;
    std::pair<std::vector<Dock::TrayWindowSnap>*, std::unordered_set<HWND>*> snapCtx{&ctx.preWindows, &preVis};
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(w)) return TRUE;
        auto* pair = reinterpret_cast<std::pair<std::vector<Dock::TrayWindowSnap>*, std::unordered_set<HWND>*>*>(lp);
        if (isWindowCloakedByDwm(w) || isWindowTransparentAlpha(w)) return TRUE;
        RECT rc{};
        GetWindowRect(w, &rc);
        pair->first->push_back({w, true, rc});
        pair->second->insert(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&snapCtx));
    {
        std::lock_guard lock(gGuardFilterMutex);
        gGuardPreVisible = std::move(preVis);
        gGuardIgnored.clear();
        gGuardExpectedStem = ctx.expectedStem;
        gGuardOwnerPid = ctx.ownerPid;
    }
    gGuardDetectedMenu.store(nullptr, std::memory_order_release);
}

bool isExcludedSystemWindow(HWND w, HWND dockHwnd, HWND panelHwnd, wchar_t (&cls)[96], DWORD& outPid) {
    if (!w || !IsWindow(w)) return true;
    if (w == dockHwnd || w == panelHwnd || isOverflowWindow(w)) return true;
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls))) return true;

    GetWindowThreadProcessId(w, &outPid);
    if (!outPid || outPid == GetCurrentProcessId()) return true;

    if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"tooltips_class32") == 0 || wcscmp(cls, L"SysShadow") == 0 ||
        wcscmp(cls, L"IME") == 0 || wcscmp(cls, L"MSCTFIME UI") == 0 ||
        wcscmp(cls, L"TaskListThumbnailWnd") == 0 || wcscmp(cls, L"MultitaskingViewFrame") == 0 ||
        wcscmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0 || wcscmp(cls, L"EdgeUiInputTopWndClass") == 0)
        return true;

    if (wcscmp(cls, L"#32768") == 0) return false;

    if (const HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        DWORD explorerPid = 0;
        GetWindowThreadProcessId(tb, &explorerPid);
        if (explorerPid && outPid == explorerPid) {
            if (wcsstr(cls, L"Menu") == nullptr && wcsstr(cls, L"Popup") == nullptr &&
                wcsstr(cls, L"Flyout") == nullptr && wcsstr(cls, L"Xaml_WindowedPopup") == nullptr)
                return true;
        }
    }
    return false;
}

bool isKnownPopupClass(const wchar_t* cls) {
    return wcsncmp(cls, L"WindowsForms10.", 15) == 0 ||
        wcsncmp(cls, L"HwndWrapper[", 12) == 0 || wcsncmp(cls, L"Qt", 2) == 0 ||
        wcsncmp(cls, L"Chrome_WidgetWin_", 17) == 0 || wcsncmp(cls, L"WinUIDesktop", 12) == 0 ||
        wcsncmp(cls, L"Xaml_WindowedPopup", 18) == 0 || wcsncmp(cls, L"vguiPopupWindow", 15) == 0 ||
        wcsncmp(cls, L"SDL_app", 7) == 0 || wcsstr(cls, L"Popup") != nullptr ||
        wcsstr(cls, L"Menu") != nullptr || wcsstr(cls, L"Flyout") != nullptr || wcsstr(cls, L"Tray") != nullptr;
}

// Real top-level application windows (captioned, resizable, min/max box, or taskbar app-window)
// must NEVER be mistaken for a tray context menu or cloaked offscreen.
bool isAppMainWindow(HWND w, const wchar_t* cls) {
    if (!w) return false;
    if (cls && wcscmp(cls, L"#32768") == 0) return false;
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if ((style & WS_CAPTION) == WS_CAPTION) return true;
    if ((style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME)) != 0) return true;
    if ((ex & WS_EX_APPWINDOW) != 0) return true;
    return false;
}

Text cachedProcessStemLower(DWORD pid) {
    if (!pid) return {};
    static std::mutex pidMutex;
    static std::unordered_map<DWORD, Text> pidCache;
    {
        std::lock_guard lock(pidMutex);
        if (const auto it = pidCache.find(pid); it != pidCache.end()) return it->second;
    }
    Text stem;
    if (const HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[1024]{};
        DWORD len = ARRAYSIZE(path);
        if (QueryFullProcessImageNameW(proc, 0, path, &len) && len > 0) {
            const Text full(path, len);
            const size_t slash = full.find_last_of(L"\\/");
            const size_t start = (slash == Text::npos) ? 0 : slash + 1;
            const size_t dot = full.find_last_of(L'.');
            const size_t end = (dot != Text::npos && dot > start) ? dot : full.size();
            stem = toLowerText(full.substr(start, end - start).c_str());
        }
        CloseHandle(proc);
    }
    if (!stem.empty()) {
        std::lock_guard lock(pidMutex);
        if (pidCache.size() > 192) pidCache.clear();
        pidCache[pid] = stem;
    }
    return stem;
}

bool stemMatchesExpected(const Text& winStem, const Text& expectedStem) {
    if (winStem.empty() || expectedStem.empty()) return false;
    if (winStem == expectedStem) return true;
    auto basePrefix = [](const Text& s) {
        size_t cut = s.find_first_of(L"._- ");
        return (cut != Text::npos && cut >= 4) ? s.substr(0, cut) : s;
    };
    const Text wb = basePrefix(winStem);
    const Text eb = basePrefix(expectedStem);
    if (wb.size() >= 4 && wb == eb) return true;
    if (expectedStem.size() >= 5 && winStem.find(expectedStem) != Text::npos) return true;
    if (winStem.size() >= 5 && expectedStem.find(winStem) != Text::npos) return true;
    return false;
}

int scoreTrayPopup(const PopupDetectContext& ctx, HWND w) {
    if (!w || !IsWindow(w) || !IsWindowVisible(w) || isWindowCloakedByDwm(w)) return -1;
    if (std::find(ctx.ignoredPopups.begin(), ctx.ignoredPopups.end(), w) != ctx.ignoredPopups.end())
        return -1;
    wchar_t cls[96]{};
    DWORD winPid = 0;
    if (isExcludedSystemWindow(w, ctx.dockHwnd, ctx.panelHwnd, cls, winPid)) return -1;
    if (isAppMainWindow(w, cls)) return -1;
    if (ctx.ownerPid && ctx.ownerPid != winPid) return -1;

    RECT rc{};
    if (!GetWindowRect(w, &rc)) return -1;
    const bool cloaked = isCloakedMenu(w);
    RECT logicalRc = rc;
    const bool hasOrigRect = cloaked && cloakedOrigRect(w, logicalRc);
    const bool validGeo = cloaked || isOnAnyMonitor(rc) || isNearOffscreenAnchor(rc);
    if (!validGeo) return -1;
    const int rw = logicalRc.right - logicalRc.left, rh = logicalRc.bottom - logicalRc.top;
    if (rw < 32 || rh < 14 || rw > 1280 || rh > 1120) return -1;

    const bool win32Menu = wcscmp(cls, L"#32768") == 0;
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    const HWND fg = GetForegroundWindow();
    const bool isFg = (w == fg || (fg && GetAncestor(fg, GA_ROOT) == w));

    const Text winStem = (!ctx.expectedStem.empty() && winPid) ? cachedProcessStemLower(winPid) : Text{};
    const bool stemMatch = !ctx.expectedStem.empty() && stemMatchesExpected(winStem, ctx.expectedStem);
    if (!ctx.expectedStem.empty() && !ctx.ownerPid && !stemMatch) return -1;

    const auto snap = std::find_if(ctx.preWindows.begin(), ctx.preWindows.end(),
        [w](const Dock::TrayWindowSnap& s) { return s.hwnd == w; });
    const bool newlyVisible = cloaked ||
        (ctx.executeMode && w == ctx.lastPopupHwnd) ||
        (snap == ctx.preWindows.end() || !snap->visible);
    bool movedOnScreen = false;
    if (!newlyVisible && snap != ctx.preWindows.end()) {
        const int sw = snap->rect.right - snap->rect.left;
        const int sh = snap->rect.bottom - snap->rect.top;
        const bool wasHiddenGeo = (sw <= 4 || sh <= 4 || !isOnAnyMonitor(snap->rect));
        movedOnScreen = wasHiddenGeo || (!EqualRect(&snap->rect, &logicalRc) && (isFg || stemMatch));
    }
    const bool popupLikeClass = isKnownPopupClass(cls);
    const bool newlyFg = isFg && w != ctx.preForeground &&
        (win32Menu || stemMatch || (style & WS_POPUP) != 0 || (ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) != 0 || popupLikeClass);

    if (!newlyVisible && !movedOnScreen && !newlyFg) return -1;

    if (!win32Menu && !stemMatch && !ctx.ownerPid &&
        (style & WS_POPUP) == 0 && (ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) == 0 && !popupLikeClass)
        return -1;

    int score = 10;
    if (win32Menu) score += 150;
    if (stemMatch) score += 135;
    if (ctx.ownerPid && ctx.ownerPid == winPid) score += 100;
    if (isFg) score += 45;
    if ((style & WS_POPUP) != 0) score += 35;
    if ((ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) != 0) score += 20;
    if (popupLikeClass) score += 25;

    if (cloaked && !hasOrigRect) {
        score += 28;
    } else {
        const auto distTo = [&](POINT pt) {
            const int dx = pt.x < logicalRc.left ? logicalRc.left - pt.x : (pt.x > logicalRc.right ? pt.x - logicalRc.right : 0);
            const int dy = pt.y < logicalRc.top ? logicalRc.top - pt.y : (pt.y > logicalRc.bottom ? pt.y - logicalRc.bottom : 0);
            return std::max(dx, dy);
        };
        const int dist = std::min(distTo(ctx.nativeClick), distTo(ctx.actionPoint));
        const int dpi = std::max<int>(96, ctx.dockHwnd ? static_cast<int>(GetDpiForWindow(ctx.dockHwnd)) : 96);
        if (dist <= MulDiv(80, dpi, 96)) score += 30;
        else if (dist <= MulDiv(320, dpi, 96)) score += 15;
        else score += 5;
    }
    return score;
}

bool looksLikeImmediatePopup(const PopupDetectContext& ctx, HWND w) {
    if (!w || !IsWindow(w)) return false;
    if (std::find(ctx.ignoredPopups.begin(), ctx.ignoredPopups.end(), w) != ctx.ignoredPopups.end())
        return false;
    wchar_t cls[96]{};
    DWORD winPid = 0;
    if (isExcludedSystemWindow(w, ctx.dockHwnd, ctx.panelHwnd, cls, winPid)) return false;
    if (isAppMainWindow(w, cls)) return false;
    if (ctx.ownerPid && ctx.ownerPid != winPid) return false;
    const auto snap = std::find_if(ctx.preWindows.begin(), ctx.preWindows.end(),
        [w](const Dock::TrayWindowSnap& s) { return s.hwnd == w; });
    if (snap != ctx.preWindows.end() && snap->visible) return false;
    if (!ctx.expectedStem.empty() && !ctx.ownerPid &&
        !stemMatchesExpected(cachedProcessStemLower(winPid), ctx.expectedStem)) return false;
    if (wcscmp(cls, L"#32768") == 0) return true;

    const bool popupClass = isKnownPopupClass(cls);
    const Text winStem = (!ctx.expectedStem.empty() && winPid) ? cachedProcessStemLower(winPid) : Text{};
    const bool stemMatch = !ctx.expectedStem.empty() && stemMatchesExpected(winStem, ctx.expectedStem);
    if (!stemMatch && !ctx.ownerPid && !popupClass) return false;

    RECT rc{};
    if (GetWindowRect(w, &rc)) {
        const int rw = rc.right - rc.left, rh = rc.bottom - rc.top;
        if (rw > 950 || rh > 1050) return false;
    }
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    return popupClass || ((style & WS_POPUP) != 0) || ((ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) != 0);
}

HWND findTriggeredTrayPopup(const PopupDetectContext& ctx) {
    struct Search {
        const PopupDetectContext* ctx{};
        HWND best{};
        int bestScore = -1;
    } state{&ctx};
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        auto* s = reinterpret_cast<Search*>(lp);
        const int score = scoreTrayPopup(*s->ctx, w);
        if (score > s->bestScore) {
            s->bestScore = score;
            s->best = w;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&state));
    return state.best;
}

void scanAndCloakNewPopups(PopupDetectContext& ctx) {
    if (!ctx.capturedMenuHwnd || !IsWindowVisible(ctx.capturedMenuHwnd) ||
        !isWin32MenuClass(ctx.capturedMenuHwnd)) {
        if (HWND found = findTriggeredTrayPopup(ctx)) {
            if (!ctx.capturedMenuHwnd || !IsWindowVisible(ctx.capturedMenuHwnd) ||
                (isWin32MenuClass(found) && !isWin32MenuClass(ctx.capturedMenuHwnd))) {
                ctx.capturedMenuHwnd = found;
                cloakMenuWindow(found, true);
            }
        }
    }
}

void fastScanAndCloakPopups(PopupDetectContext& ctx, bool fullEnum) {
    HWND window = nullptr;
    int score = ctx.capturedMenuHwnd ? scoreTrayPopup(ctx, ctx.capturedMenuHwnd) : -1;
    while ((window = FindWindowExW(nullptr, window, L"#32768", nullptr)) != nullptr) {
        if (!looksLikeImmediatePopup(ctx, window)) continue;
        const int candidate = scoreTrayPopup(ctx, window);
        if (candidate > score) {
            ctx.capturedMenuHwnd = window;
            score = candidate;
        }
    }
    if (ctx.capturedMenuHwnd && score >= 0) cloakMenuWindow(ctx.capturedMenuHwnd);
    if (fullEnum) scanAndCloakNewPopups(ctx);
}

void adoptGuardDetectedMenu(PopupDetectContext& ctx) {
    const HWND detected = gGuardDetectedMenu.exchange(nullptr, std::memory_order_acq_rel);
    if (!detected || !IsWindow(detected) || !IsWindowVisible(detected)) return;
    const int sc = scoreTrayPopup(ctx, detected);
    if (sc < 0) return;
    const int curSc = (ctx.capturedMenuHwnd && IsWindowVisible(ctx.capturedMenuHwnd))
        ? scoreTrayPopup(ctx, ctx.capturedMenuHwnd) : -1;
    if (!ctx.capturedMenuHwnd || !IsWindowVisible(ctx.capturedMenuHwnd) || sc > curSc + 15) {
        ctx.capturedMenuHwnd = detected;
        cloakMenuWindow(detected, true);
    }
}

// Hook A: Scoped STRICTLY to explorerPid — pins TopLevelWindowForOverflowXamlIsland offscreen in <0.2ms
// with zero global EVENT_OBJECT_LOCATIONCHANGE noise!
void CALLBACK guardOverflowProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    if (!hwnd || idObject != OBJID_WINDOW || !gGuardOverflowActive.load(std::memory_order_acquire)) return;
    if (!isOverflowWindow(hwnd)) return;
    moveOverflowOffscreen(hwnd);
    signalOverflowReadyEvent();
}

// Hook B: Armed ONLY during the brief RightClickMenu/ExecuteMenu trigger window (NEVER EVENT_OBJECT_LOCATIONCHANGE!).
void CALLBACK guardPopupProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    if (!hwnd || !gGuardPopupActive.load(std::memory_order_acquire)) return;
    if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_SHOW &&
        event != EVENT_SYSTEM_MENUPOPUPSTART && event != EVENT_SYSTEM_FOREGROUND)
        return;
    if (idObject != OBJID_WINDOW && event != EVENT_SYSTEM_MENUPOPUPSTART && event != EVENT_SYSTEM_FOREGROUND)
        return;

    wchar_t cls[96]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) <= 0) return;

    const HWND root = GetAncestor(hwnd, GA_ROOT);
    const HWND target = (wcscmp(cls, L"#32768") == 0) ? hwnd : (root ? root : hwnd);
    DWORD winPid = 0;
    if (isExcludedSystemWindow(target,
            gGuardNotifyHwnd.load(std::memory_order_relaxed),
            gGuardPanelHwnd.load(std::memory_order_relaxed), cls, winPid))
        return;
    if (isAppMainWindow(target, cls)) return;

    const bool win32Menu = (wcscmp(cls, L"#32768") == 0);
    {
        bool wasPreVisible = false;
        bool ignored = false;
        DWORD expectedOwner = 0;
        Text expectedStem;
        {
            std::lock_guard lock(gGuardFilterMutex);
            wasPreVisible = gGuardPreVisible.contains(target);
            ignored = gGuardIgnored.contains(target);
            expectedOwner = gGuardOwnerPid;
            expectedStem = gGuardExpectedStem;
        }
        if (ignored || wasPreVisible) return;
        if (expectedOwner && expectedOwner != winPid) return;

        const bool popupClass = win32Menu || isKnownPopupClass(cls);
        const bool stemMatch = !expectedStem.empty() && stemMatchesExpected(cachedProcessStemLower(winPid), expectedStem);
        if (!expectedStem.empty() && !expectedOwner && !stemMatch) return;
        if (!popupClass && !stemMatch && !expectedOwner) return;

        // Never cloak full-size application windows!
        RECT rc{};
        if (GetWindowRect(target, &rc)) {
            const int rw = rc.right - rc.left, rh = rc.bottom - rc.top;
            if (rw > 950 || rh > 1050) return;
        }
        const LONG_PTR style = GetWindowLongPtrW(target, GWL_STYLE);
        const LONG_PTR ex = GetWindowLongPtrW(target, GWL_EXSTYLE);
        const bool popupStyle = (style & WS_POPUP) != 0 || (ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) != 0;
        if (!popupClass && !popupStyle) return;
    }

    cloakMenuWindow(target, true);
    if (event == EVENT_OBJECT_SHOW || event == EVENT_SYSTEM_MENUPOPUPSTART ||
        event == EVENT_SYSTEM_FOREGROUND || IsWindowVisible(target)) {
        const HWND prev = gGuardDetectedMenu.load(std::memory_order_acquire);
        if (!prev || !IsWindowVisible(prev) || (win32Menu && !isWin32MenuClass(prev))) {
            gGuardDetectedMenu.store(target, std::memory_order_release);
        }
        signalPopupReadyEvent();
    }
}

void ensureTrayGuardStarted() {
    std::lock_guard lock(gGuardLifecycleMutex);
    if (gGuardThread.joinable()) return;
    gGuardReadyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    gGuardSyncEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    gGuardThread = std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        MSG msg{};
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        gGuardTid = GetCurrentThreadId();
        if (gGuardReadyEv) SetEvent(gGuardReadyEv);

        HWINEVENTHOOK ovShowHook = nullptr, ovMoveHook = nullptr;
        HWINEVENTHOOK popSysHook = nullptr, popObjHook = nullptr;
        DWORD currentExplorerPid = 0;
        bool currentPopArmed = false;

        const auto unhookOverflow = [&]() {
            if (ovShowHook) { UnhookWinEvent(ovShowHook); ovShowHook = nullptr; }
            if (ovMoveHook) { UnhookWinEvent(ovMoveHook); ovMoveHook = nullptr; }
            currentExplorerPid = 0;
        };
        const auto unhookPopup = [&]() {
            if (popSysHook) { UnhookWinEvent(popSysHook); popSysHook = nullptr; }
            if (popObjHook) { UnhookWinEvent(popObjHook); popObjHook = nullptr; }
            currentPopArmed = false;
        };

        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == kGuardMsgSetMode) {
                const DWORD wantExplorerPid = static_cast<DWORD>(msg.wParam);
                const bool wantPopup = (msg.lParam != 0);
                constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;

                if (wantExplorerPid != currentExplorerPid) {
                    unhookOverflow();
                    if (wantExplorerPid != 0) {
                        ovShowHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr,
                            guardOverflowProc, wantExplorerPid, 0, flags);
                        ovMoveHook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                            guardOverflowProc, wantExplorerPid, 0, flags);
                        currentExplorerPid = wantExplorerPid;
                    }
                }
                if (wantPopup != currentPopArmed) {
                    unhookPopup();
                    if (wantPopup) {
                        popSysHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MENUPOPUPSTART, nullptr,
                            guardPopupProc, 0, 0, flags);
                        popObjHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr,
                            guardPopupProc, 0, 0, flags);
                        currentPopArmed = true;
                    }
                }
                if (gGuardSyncEv) SetEvent(gGuardSyncEv);
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        unhookPopup();
        unhookOverflow();
    });
    if (gGuardReadyEv) WaitForSingleObject(gGuardReadyEv, 500);
}

void setTrayGuardMode(DWORD explorerPid, bool armPopup, bool waitSync = true) {
    gGuardOverflowActive.store(explorerPid != 0, std::memory_order_release);
    gGuardPopupActive.store(armPopup, std::memory_order_release);
    if (explorerPid != 0 || armPopup) ensureTrayGuardStarted();
    if (!gGuardTid) return;
    if (waitSync && gGuardSyncEv) ResetEvent(gGuardSyncEv);
    PostThreadMessageW(gGuardTid, kGuardMsgSetMode, static_cast<WPARAM>(explorerPid), static_cast<LPARAM>(armPopup ? 1 : 0));
    if (waitSync && gGuardSyncEv) WaitForSingleObject(gGuardSyncEv, 40);
}

void shutdownTrayGuard() {
    std::lock_guard lock(gGuardLifecycleMutex);
    gGuardOverflowActive.store(false, std::memory_order_release);
    gGuardPopupActive.store(false, std::memory_order_release);
    if (gGuardThread.joinable()) {
        if (gGuardTid) PostThreadMessageW(gGuardTid, WM_QUIT, 0, 0);
        gGuardThread.join();
    }
    gGuardTid = 0;
    if (gGuardReadyEv) { CloseHandle(gGuardReadyEv); gGuardReadyEv = nullptr; }
    if (gGuardSyncEv) { CloseHandle(gGuardSyncEv); gGuardSyncEv = nullptr; }
}

bool tryInvoke(IUIAutomationElement* element) {
    if (!element) return false;
    ComPtr<IUIAutomationInvokePattern> invoke;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke))) &&
        invoke && SUCCEEDED(invoke->Invoke()))
        return true;
    ComPtr<IUIAutomationTogglePattern> toggle;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&toggle))) &&
        toggle && SUCCEEDED(toggle->Toggle()))
        return true;
    ComPtr<IUIAutomationSelectionItemPattern> select;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&select))) &&
        select && SUCCEEDED(select->Select()))
        return true;
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&legacy))) &&
        legacy && SUCCEEDED(legacy->DoDefaultAction()))
        return true;
    return false;
}

enum class InvokeOutcome { Failed, Succeeded, TimedOut };

InvokeOutcome tryInvokeBounded(IUIAutomationElement* element, DWORD timeoutMs) {
    static auto* busy = new std::atomic<bool>(false);
    if (!element || busy->exchange(true)) return InvokeOutcome::Failed;
    auto slot = std::shared_ptr<std::atomic<bool>>(busy, [](std::atomic<bool>* value) { value->store(false); });
    // A command waiting in the shared pool must not start after its popup has been dismissed.
    enum class Invocation { Pending, Running, Cancelled };
    auto state = std::make_shared<std::atomic<Invocation>>(Invocation::Pending);
    auto work = launchAsync([target = ComPtr<IUIAutomationElement>(element), slot = std::move(slot), state]() mutable {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto pending = Invocation::Pending;
        const bool invoked = SUCCEEDED(com) && state->compare_exchange_strong(pending, Invocation::Running) &&
            tryInvoke(target.Get());
        target.Reset();
        if (SUCCEEDED(com)) CoUninitialize();
        return invoked;
    });
    if (work.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::ready) {
        auto pending = Invocation::Pending;
        return state->compare_exchange_strong(pending, Invocation::Cancelled)
            ? InvokeOutcome::Failed : InvokeOutcome::TimedOut;
    }
    try {
        return work.get() ? InvokeOutcome::Succeeded : InvokeOutcome::Failed;
    } catch (const std::future_error&) {
        return InvokeOutcome::Failed;
    }
}

bool findAndInvokeInRoot(IUIAutomation* automation, IUIAutomationCacheRequest* cacheReq,
                         IUIAutomationElement* root, bool requireVisibleBounds,
                         ComPtr<IUIAutomationElement>* outChevron = nullptr) {
    if (!root || !automation || !cacheReq) return false;

    // Single cross-process FindAllBuildCache(Button) pass handles BOTH SystemTray.ChevronButton
    // and Windows 11 26H2's SystemTray.NormalButton chevron without wasting a failed first walk.
    VARIANT buttonType{};
    buttonType.vt = VT_I4;
    buttonType.lVal = UIA_ButtonControlTypeId;
    ComPtr<IUIAutomationCondition> cond;
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, buttonType, &cond)) || !cond)
        return false;

    ComPtr<IUIAutomationElementArray> buttons;
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), cacheReq, &buttons)) || !buttons)
        return false;

    int count = 0;
    buttons->get_Length(&count);

    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> el;
        if (FAILED(buttons->GetElement(i, &el)) || !el) continue;

        RECT rc{};
        const bool visible = SUCCEEDED(el->get_CachedBoundingRectangle(&rc)) &&
            rc.right > rc.left && rc.bottom > rc.top;

        BSTR nameBstr{}, idBstr{}, clsBstr{};
        el->get_CachedName(&nameBstr);
        el->get_CachedAutomationId(&idBstr);
        el->get_CachedClassName(&clsBstr);

        const wchar_t* name = nameBstr ? nameBstr : L"";
        const wchar_t* autoId = idBstr ? idBstr : L"";
        const wchar_t* cls = clsBstr ? clsBstr : L"";

        const bool explicitMatch = isChevronText(name) || isChevronText(autoId) || isChevronText(cls);

        bool invoked = false;
        if (explicitMatch && (visible || !requireVisibleBounds)) {
            invoked = tryInvoke(el.Get());
            if (invoked && outChevron) *outChevron = el;
        }

        if (nameBstr) SysFreeString(nameBstr);
        if (idBstr) SysFreeString(idBstr);
        if (clsBstr) SysFreeString(clsBstr);
        if (invoked) return true;
    }

    return false;
}

bool invokeTrayOverflowWithUia(IUIAutomation* automation, HWND taskbar, bool requireVisibleBounds,
                               ComPtr<IUIAutomationElement>* outChevron) {
    if (!automation || !taskbar) return false;
    auto cacheReq = createChevronButtonCacheReq(automation);
    if (!cacheReq) return false;

    // Query only the XAML composition bridge / tray notify child windows directly (avoids 10+ redundant child walks).
    std::vector<HWND> targets;
    EnumChildWindows(taskbar, [](HWND child, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<HWND>*>(lp);
        wchar_t cls[96]{};
        if (GetClassNameW(child, cls, ARRAYSIZE(cls)) > 0 &&
            (wcscmp(cls, L"Windows.UI.Composition.DesktopWindowContentBridge") == 0 ||
             wcscmp(cls, L"TrayNotifyWnd") == 0 ||
             wcscmp(cls, L"ReBarWindow32") == 0)) {
            list->push_back(child);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&targets));
    if (targets.empty()) targets.push_back(taskbar);

    for (HWND target : targets) {
        ComPtr<IUIAutomationElement> root;
        if (SUCCEEDED(automation->ElementFromHandle(target, &root)) && root &&
            findAndInvokeInRoot(automation, cacheReq.Get(), root.Get(), requireVisibleBounds, outChevron))
            return true;
    }
    if (targets.front() != taskbar) {
        ComPtr<IUIAutomationElement> root;
        if (SUCCEEDED(automation->ElementFromHandle(taskbar, &root)) && root &&
            findAndInvokeInRoot(automation, cacheReq.Get(), root.Get(), requireVisibleBounds, outChevron))
            return true;
    }
    return false;
}

bool invokeViaWinBWithUia(IUIAutomation* automation, HWND taskbar) {
    DWORD taskbarPid = 0;
    GetWindowThreadProcessId(taskbar, &taskbarPid);
    if (!taskbarPid) return false;

    INPUT keys[4]{};
    for (auto& k : keys) k.type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[3].ki.wVk = VK_LWIN;
    keys[1].ki.wVk = keys[2].ki.wVk = 'B';
    keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(ARRAYSIZE(keys), keys, sizeof(INPUT)) != ARRAYSIZE(keys)) return false;

    Sleep(70);

    if (!automation) return false;
    ComPtr<IUIAutomationElement> focused;
    if (FAILED(automation->GetFocusedElement(&focused)) || !focused) return false;
    int focusedPid = 0;
    if (FAILED(focused->get_CurrentProcessId(&focusedPid)) || static_cast<DWORD>(focusedPid) != taskbarPid)
        return false;
    BSTR name{}, id{}, cls{};
    focused->get_CurrentName(&name);
    focused->get_CurrentAutomationId(&id);
    focused->get_CurrentClassName(&cls);
    const bool chevron = isChevronText(name) || isChevronText(id) || isChevronText(cls);
    SysFreeString(name);
    SysFreeString(id);
    SysFreeString(cls);
    return chevron && tryInvoke(focused.Get());
}

std::shared_ptr<Gdiplus::Bitmap> bitmapFromHIcon(HICON hIcon) {
    if (!hIcon) return nullptr;
    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) return nullptr;

    std::shared_ptr<Gdiplus::Bitmap> result;
    BITMAP bm{};
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
        const int w = bm.bmWidth, h = bm.bmHeight;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        std::vector<DWORD> colorPx(static_cast<size_t>(w) * h);
        HDC hdc = GetDC(nullptr);
        const int gotColor = GetDIBits(hdc, ii.hbmColor, 0, h, colorPx.data(), &bi, DIB_RGB_COLORS);
        std::vector<DWORD> maskPx(static_cast<size_t>(w) * h);
        const int gotMask = ii.hbmMask ? GetDIBits(hdc, ii.hbmMask, 0, h, maskPx.data(), &bi, DIB_RGB_COLORS) : 0;
        ReleaseDC(nullptr, hdc);

        if (gotColor) {
            bool hasAlpha = false;
            for (DWORD px : colorPx) {
                if ((px >> 24) != 0) { hasAlpha = true; break; }
            }
            auto bmp = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
            Gdiplus::BitmapData data{};
            Gdiplus::Rect rect(0, 0, w, h);
            if (bmp->LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &data) == Gdiplus::Ok) {
                for (int y = 0; y < h; ++y) {
                    auto* dst = reinterpret_cast<DWORD*>(static_cast<BYTE*>(data.Scan0) + y * data.Stride);
                    const DWORD* src = colorPx.data() + static_cast<size_t>(y) * w;
                    const DWORD* msk = gotMask ? (maskPx.data() + static_cast<size_t>(y) * w) : nullptr;
                    for (int x = 0; x < w; ++x) {
                        const DWORD px = src[x];
                        if (hasAlpha) {
                            const unsigned a = (px >> 24) & 0xFFu;
                            const unsigned r = ((px >> 16) & 0xFFu) * a / 255u;
                            const unsigned g = ((px >> 8) & 0xFFu) * a / 255u;
                            const unsigned b = (px & 0xFFu) * a / 255u;
                            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
                        } else if (msk && (msk[x] & 0x00FFFFFFu) != 0) {
                            dst[x] = 0;
                        } else {
                            dst[x] = px | 0xFF000000u;
                        }
                    }
                }
                bmp->UnlockBits(&data);
                result = normalizeAppIcon(*bmp);
            }
        }
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return result;
}

Text expandKnownFolderPrefix(const Text& raw) {
    if (raw.size() > 38 && raw[0] == L'{' && raw[37] == L'}') {
        GUID folderId{};
        PWSTR folder{};
        if (SUCCEEDED(CLSIDFromString(raw.substr(0, 38).c_str(), &folderId)) &&
            SUCCEEDED(SHGetKnownFolderPath(folderId, KF_FLAG_DEFAULT, nullptr, &folder))) {
            Text expanded = Text(folder) + raw.substr(38);
            CoTaskMemFree(folder);
            return expanded;
        }
    }
    return raw;
}

Text fileStemLower(const Text& path) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t start = (slash == Text::npos) ? 0 : slash + 1;
    const size_t dot = path.find_last_of(L'.');
    const size_t end = (dot != Text::npos && dot > start) ? dot : path.size();
    return toLowerText(path.substr(start, end - start).c_str());
}

struct NotifyIconEntry {
    Text subKey;
    Text tip;
    Text tipKey;
    Text exePath;
    Text exeStemLower;
    bool exeExists = false;
    DWORD pngBytes = 0;
};

struct NotifyPngBlob {
    std::vector<BYTE> png;
    unsigned w = 0;
    unsigned h = 0;
};

NotifyPngBlob readNotifyIconPng(const Text& subKey) {
    NotifyPngBlob out{};
    if (subKey.empty()) return out;
    const Text fullKey = L"Control Panel\\NotifyIconSettings\\" + subKey;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, fullKey.c_str(), L"IconSnapshot", RRF_RT_REG_BINARY,
            nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes <= 24 || bytes > 4 * 1024 * 1024)
        return out;
    out.png.resize(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, fullKey.c_str(), L"IconSnapshot", RRF_RT_REG_BINARY,
            nullptr, out.png.data(), &bytes) != ERROR_SUCCESS) {
        out.png.clear();
        return out;
    }
    out.png.resize(bytes);
    static const BYTE kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (out.png.size() >= 24 && memcmp(out.png.data(), kPngSig, 8) == 0) {
        const auto dimension = [&](size_t i) {
            return (static_cast<unsigned>(out.png[i]) << 24) | (static_cast<unsigned>(out.png[i + 1]) << 16) |
                (static_cast<unsigned>(out.png[i + 2]) << 8) | out.png[i + 3];
        };
        out.w = dimension(16);
        out.h = dimension(20);
        if (out.w > 1024 || out.h > 1024) return {};
    }
    return out;
}

Text trayNameKey(const Text& name);

std::vector<NotifyIconEntry> loadNotifyIconRegistry() {
    std::vector<NotifyIconEntry> entries;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS)
        return entries;

    std::unordered_map<Text, bool> existsCache;
    wchar_t subName[128]{};
    for (DWORD idx = 0;; ++idx) {
        DWORD nameLen = ARRAYSIZE(subName);
        if (RegEnumKeyExW(root, idx, subName, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        HKEY sub = nullptr;
        if (RegOpenKeyExW(root, subName, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

        NotifyIconEntry e{};
        e.subKey = subName;
        wchar_t regTip[512]{};
        DWORD tipBytes = sizeof(regTip);
        if (RegGetValueW(sub, nullptr, L"InitialTooltip", RRF_RT_REG_SZ, nullptr, regTip, &tipBytes) == ERROR_SUCCESS && regTip[0]) {
            e.tip = regTip;
            e.tipKey = trayNameKey(e.tip);
        }
        wchar_t regExe[2048]{};
        DWORD exeBytes = sizeof(regExe);
        if (RegGetValueW(sub, nullptr, L"ExecutablePath", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, regExe, &exeBytes) == ERROR_SUCCESS && regExe[0]) {
            e.exePath = expandKnownFolderPrefix(regExe);
            e.exeStemLower = fileStemLower(e.exePath);
            const auto cachedIt = existsCache.find(e.exePath);
            if (cachedIt != existsCache.end()) {
                e.exeExists = cachedIt->second;
            } else {
                const DWORD attr = GetFileAttributesW(e.exePath.c_str());
                e.exeExists = (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
                existsCache.emplace(e.exePath, e.exeExists);
            }
        }
        DWORD pngBytes = 0;
        if (RegQueryValueExW(sub, L"IconSnapshot", nullptr, nullptr, nullptr, &pngBytes) == ERROR_SUCCESS && pngBytes > 24) {
            e.pngBytes = pngBytes;
        }
        RegCloseKey(sub);
        if (!e.tip.empty() || !e.exePath.empty() || e.pngBytes > 0)
            entries.push_back(std::move(e));
    }
    RegCloseKey(root);
    return entries;
}

std::shared_ptr<Gdiplus::Bitmap> decodePngNormalized(const NotifyPngBlob& blob) {
    if (!blob.w || !blob.h) return nullptr;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(blob.png.data(), static_cast<UINT>(blob.png.size())));
    if (!stream) return nullptr;
    std::unique_ptr<Gdiplus::Bitmap> decoded(Gdiplus::Bitmap::FromStream(stream.Get()));
    if (!decoded || decoded->GetLastStatus() != Gdiplus::Ok) return nullptr;
    return normalizeAppIcon(*decoded);
}

std::mutex gTrayCacheMutex;
std::mutex gAppsFolderBuildMutex;
std::vector<NotifyIconEntry> gNotifyRegistryCache;
ULONGLONG gNotifyRegistryAt = 0;
std::unordered_map<Text, Text> gAppsFolderPfnCache;
bool gAppsFolderPfnLoaded = false;
std::unordered_map<Text, std::shared_ptr<Gdiplus::Bitmap>> gTrayIconBitmapCache;

std::vector<NotifyIconEntry> cachedNotifyIconRegistry(bool forceReload = false) {
    {
        std::lock_guard lock(gTrayCacheMutex);
        if (!forceReload && gNotifyRegistryAt && GetTickCount64() - gNotifyRegistryAt < 15000)
            return gNotifyRegistryCache;
    }
    auto loaded = loadNotifyIconRegistry();
    std::lock_guard lock(gTrayCacheMutex);
    gNotifyRegistryCache = loaded;
    gNotifyRegistryAt = GetTickCount64();
    return loaded;
}

Text lookupAppsFolderIdByPfn(const Text& pfnLower) {
    if (pfnLower.empty()) return {};
    {
        std::lock_guard lock(gTrayCacheMutex);
        if (gAppsFolderPfnLoaded) {
            const auto it = gAppsFolderPfnCache.find(pfnLower);
            return it != gAppsFolderPfnCache.end() ? it->second : Text{};
        }
    }
    std::lock_guard buildLock(gAppsFolderBuildMutex);
    {
        std::lock_guard lock(gTrayCacheMutex);
        if (gAppsFolderPfnLoaded) {
            const auto it = gAppsFolderPfnCache.find(pfnLower);
            return it != gAppsFolderPfnCache.end() ? it->second : Text{};
        }
    }
    std::unordered_map<Text, Text> built;
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> entries;
    if (SUCCEEDED(SHCreateItemFromParsingName(L"shell:AppsFolder", nullptr, IID_PPV_ARGS(&folder))) &&
        SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&entries)))) {
        ComPtr<IShellItem> item;
        while (entries->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
            PWSTR parsing{};
            if (SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parsing)) && parsing) {
                const Text id = parsing;
                CoTaskMemFree(parsing);
                const size_t bang = id.find(L'!');
                if (bang != Text::npos && bang > 0) {
                    const Text key = toLowerText(id.substr(0, bang).c_str());
                    built.try_emplace(key, id);
                }
            }
        }
    }
    std::lock_guard lock(gTrayCacheMutex);
    gAppsFolderPfnCache = std::move(built);
    gAppsFolderPfnLoaded = true;
    const auto it = gAppsFolderPfnCache.find(pfnLower);
    return it != gAppsFolderPfnCache.end() ? it->second : Text{};
}

std::shared_ptr<Gdiplus::Bitmap> highResWindowsAppsIcon(const Text& exePath) {
    const Text low = toLowerText(exePath.c_str());
    const size_t pos = low.find(L"\\windowsapps\\");
    if (pos == Text::npos) return nullptr;
    const size_t pkgStart = pos + 13;
    const size_t pkgEnd = exePath.find(L'\\', pkgStart);
    if (pkgEnd == Text::npos) return nullptr;
    const Text pkgFull = exePath.substr(pkgStart, pkgEnd - pkgStart);
    const size_t firstUs = pkgFull.find(L'_');
    const size_t dblUs = pkgFull.rfind(L"__");
    if (firstUs == Text::npos || dblUs == Text::npos || dblUs <= firstUs) return nullptr;
    const Text pfn = pkgFull.substr(0, firstUs) + L"_" + pkgFull.substr(dblUs + 2);

    // Fast direct lookup via shell:AppsFolder\<PFN>!App, then O(1) cached PFN map lookup.
    const Text direct = L"shell:AppsFolder\\" + pfn + L"!App";
    if (auto bmp = highResIconForPath(direct.c_str()))
        return std::shared_ptr<Gdiplus::Bitmap>(std::move(bmp));

    const Text id = lookupAppsFolderIdByPfn(toLowerText(pfn.c_str()));
    if (!id.empty()) {
        if (auto bmp = highResIconForPath((L"shell:AppsFolder\\" + id).c_str()))
            return std::shared_ptr<Gdiplus::Bitmap>(std::move(bmp));
    }
    return nullptr;
}

Text trayNameKey(const Text& name) {
    Text key;
    bool separator = false;
    for (wchar_t ch : name) {
        if (ch == 0x200b || ch == 0x200e || ch == 0x200f || ch == 0xfeff) continue;
        if (std::iswspace(ch) || ch == 0x00a0) {
            separator = !key.empty();
        } else {
            if (separator) key.push_back(L' ');
            key.push_back(static_cast<wchar_t>(std::towlower(ch)));
            separator = false;
        }
    }
    return key;
}

bool isDynamicStatusTrayIcon(const Text& name, const NotifyIconEntry* entry) {
    const Text key = trayNameKey(name);
    return key.find(L"security") != Text::npos || key.find(L"güvenli") != Text::npos ||
        key.find(L"intel") != Text::npos || key.find(L"safely remove") != Text::npos ||
        (entry && (entry->exeStemLower == L"explorer" || entry->exeStemLower == L"securityhealthsystray"));
}

bool tooltipStartsWithApp(const Text& tip, const Text& app) {
    if (app.size() < 4 || !tip.starts_with(app) || tip.size() <= app.size()) return false;
    return std::wstring_view(L" -—–:([{").find(tip[app.size()]) != std::wstring_view::npos;
}

const NotifyIconEntry* matchNotifyRegistry(const std::vector<NotifyIconEntry>& entries, const Text& tip) {
    const Text key = trayNameKey(tip);
    if (key.empty()) return nullptr;
    const NotifyIconEntry* best = nullptr;
    int bestRank = 0;
    bool ambiguous = false;
    for (const auto& entry : entries) {
        if (!entry.exeExists) continue;
        const auto& stem = entry.exeStemLower;
        const auto& regTip = entry.tipKey;
        int rank = 0;
        if (key == regTip) rank = 4;
        else if (key == stem) rank = 3;
        else if (tooltipStartsWithApp(key, regTip) || tooltipStartsWithApp(regTip, key) ||
                 tooltipStartsWithApp(key, stem)) rank = 2;
        else if ((stem == L"dsatray" && key.find(L"driver & support assistant") != Text::npos) ||
                 (stem == L"lghub_system_tray" && key == L"lghub") ||
                 (stem == L"securityhealthsystray" && (key == L"windows güvenliği" || key == L"windows security")))
            rank = 3;
        if (!rank) continue;
        if (rank > bestRank) {
            best = &entry;
            bestRank = rank;
            ambiguous = false;
        } else if (rank == bestRank && best) {
            if (CompareStringOrdinal(entry.exePath.c_str(), -1, best->exePath.c_str(), -1, TRUE) != CSTR_EQUAL)
                ambiguous = true;
            else if (!best->pngBytes && entry.pngBytes) best = &entry;
        }
    }
    return ambiguous ? nullptr : best;
}

Text trayAppIdentity(const NotifyIconEntry* entry) {
    if (!entry || entry->exeStemLower == L"explorer" || entry->exeStemLower == L"rundll32" ||
        entry->exeStemLower == L"svchost" || entry->exeStemLower == L"dllhost") return {};
    return toLowerText(entry->exePath.c_str());
}

bool sameTrayApp(const TrayItem& a, const TrayItem& b) {
    return (!a.identity.empty() && a.identity == b.identity) ||
        (trayNameKey(a.name) == trayNameKey(b.name) &&
            (a.identity.empty() || b.identity.empty() || a.identity == b.identity));
}

void appendUniqueTrayItem(std::vector<TrayItem>& items, TrayItem item) {
    const auto old = std::find_if(items.begin(), items.end(),
        [&](const TrayItem& existing) { return sameTrayApp(existing, item); });
    if (old == items.end()) items.push_back(std::move(item));
    else if (!old->icon && item.icon) old->icon = std::move(item.icon);
}

std::shared_ptr<Gdiplus::Bitmap> resolveTrayIcon(const Text& name, HICON vetraIcon,
                                               const NotifyIconEntry* entry,
                                               const std::shared_ptr<Gdiplus::Bitmap>& captured = {}) {
    if (trayNameKey(name) == L"vetra" && vetraIcon) {
        static std::mutex vetraIconMu;
        static HICON cachedHandle = nullptr;
        static std::shared_ptr<Gdiplus::Bitmap> cachedBmp;
        std::lock_guard lock(vetraIconMu);
        if (cachedHandle == vetraIcon && cachedBmp) return cachedBmp;
        cachedBmp = bitmapFromHIcon(vetraIcon);
        cachedHandle = vetraIcon;
        return cachedBmp;
    }
    if (!entry) return captured;

    const bool dynamic = isDynamicStatusTrayIcon(name, entry);
    if (dynamic && captured) return captured;
    const Text cacheKey = entry->subKey + L"|" + entry->exePath;
    if (!dynamic) {
        std::lock_guard lock(gTrayCacheMutex);
        if (const auto it = gTrayIconBitmapCache.find(cacheKey); it != gTrayIconBitmapCache.end())
            return it->second;
    }

    const auto snapshot = [&] {
        return entry->pngBytes ? decodePngNormalized(readNotifyIconPng(entry->subKey)) : nullptr;
    };
    if (dynamic) {
        if (auto bmp = snapshot()) return bmp;
    }

    // The installed app can have newer branding than Explorer's persisted snapshot.
    auto bitmap = highResWindowsAppsIcon(entry->exePath);
    if (!bitmap && ExtractIconExW(entry->exePath.c_str(), -1, nullptr, nullptr, 0) > 0) {
        bitmap = highResIconForPath(entry->exePath.c_str());
    }
    if (!bitmap && !dynamic) bitmap = snapshot();
    if (!bitmap) return captured;
    if (!dynamic) {
        std::lock_guard lock(gTrayCacheMutex);
        if (gTrayIconBitmapCache.size() >= 160) gTrayIconBitmapCache.clear();
        gTrayIconBitmapCache.emplace(cacheKey, bitmap);
    }
    return bitmap;
}

struct OverflowButton {
    Text name;
    RECT rect{};
    std::vector<int> runtimeId;
    ComPtr<IUIAutomationElement> element;
    bool onTaskbar = false;
};

Text readCachedStringProp(IUIAutomationElement* el, PROPERTYID prop) {
    VARIANT v{};
    VariantInit(&v);
    Text out;
    if (el && SUCCEEDED(el->GetCachedPropertyValue(prop, &v)) && v.vt == VT_BSTR && v.bstrVal) {
        out = v.bstrVal;
    }
    VariantClear(&v);
    return out;
}

std::vector<int> readCachedRuntimeId(IUIAutomationElement* el) {
    std::vector<int> rid;
    if (!el) return rid;
    VARIANT ridVar{};
    VariantInit(&ridVar);
    if (SUCCEEDED(el->GetCachedPropertyValue(UIA_RuntimeIdPropertyId, &ridVar)) &&
        ridVar.vt == (VT_I4 | VT_ARRAY) && ridVar.parray) {
        LONG lb = 0, ub = -1;
        if (SUCCEEDED(SafeArrayGetLBound(ridVar.parray, 1, &lb)) &&
            SUCCEEDED(SafeArrayGetUBound(ridVar.parray, 1, &ub)) && ub >= lb) {
            int* data = nullptr;
            if (SUCCEEDED(SafeArrayAccessData(ridVar.parray, reinterpret_cast<void**>(&data))) && data) {
                rid.assign(data, data + (ub - lb + 1));
                SafeArrayUnaccessData(ridVar.parray);
            }
        }
    }
    VariantClear(&ridVar);
    return rid;
}

bool isBuiltInTaskbarSystemButton(const Text& name, const Text& autoId, const Text& cls) {
    if (isChevronText(name.c_str()) || isChevronText(autoId.c_str()) || isChevronText(cls.c_str())) return true;
    if (containsCI(cls.c_str(), L"OmniButton") || containsCI(cls.c_str(), L"ChevronButton") ||
        containsCI(cls.c_str(), L"Language") || containsCI(cls.c_str(), L"StackList") ||
        containsCI(cls.c_str(), L"ShowDesktop"))
        return true;
    if (containsCI(autoId.c_str(), L"Clock") || containsCI(autoId.c_str(), L"ControlCenter") ||
        containsCI(autoId.c_str(), L"ShowDesktop") || containsCI(autoId.c_str(), L"InputIndicator") ||
        containsCI(autoId.c_str(), L"Notification") || containsCI(autoId.c_str(), L"StartButton") ||
        containsCI(autoId.c_str(), L"SearchButton") || containsCI(autoId.c_str(), L"TaskView") ||
        containsCI(autoId.c_str(), L"Widgets") || containsCI(autoId.c_str(), L"Copilot") ||
        containsCI(autoId.c_str(), L"PenMenu") || containsCI(autoId.c_str(), L"TouchKeyboard") ||
        containsCI(autoId.c_str(), L"VirtualTouchpad") || containsCI(autoId.c_str(), L"Privacy"))
        return true;
    // Exclude standard Windows status indicators (already hosted natively in Vetra's status area).
    if (containsCI(name.c_str(), L"hızlı ayarlar") || containsCI(name.c_str(), L"quick settings") ||
        containsCI(name.c_str(), L"sistem saati") || containsCI(name.c_str(), L"system clock") ||
        containsCI(name.c_str(), L"bildirim merkezi") || containsCI(name.c_str(), L"notification center") ||
        containsCI(name.c_str(), L"masaüstünü göster") || containsCI(name.c_str(), L"show desktop") ||
        containsCI(name.c_str(), L"giriş göstergesi") || containsCI(name.c_str(), L"input indicator") ||
        containsCI(name.c_str(), L"dokunmatik klavye") || containsCI(name.c_str(), L"touch keyboard") ||
        containsCI(name.c_str(), L"sanal dokunmatik") || containsCI(name.c_str(), L"virtual touchpad") ||
        containsCI(name.c_str(), L"kalem menüsü") || containsCI(name.c_str(), L"pen menu") ||
        containsCI(name.c_str(), L"mikrofonunuzu kullanıyor") || containsCI(name.c_str(), L"using your microphone") ||
        containsCI(name.c_str(), L"konumunuzu kullanıyor") || containsCI(name.c_str(), L"using your location"))
        return true;
    return false;
}

std::vector<OverflowButton> collectOverflowButtonsWithUia(IUIAutomation* automation, HWND overflow) {
    std::vector<OverflowButton> items;
    if (!overflow || !automation) return items;

    auto cacheReq = createOverflowButtonCacheReq(automation);
    if (!cacheReq) return items;

    VARIANT buttonType{};
    buttonType.vt = VT_I4;
    buttonType.lVal = UIA_ButtonControlTypeId;
    ComPtr<IUIAutomationCondition> cond;
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, buttonType, &cond)) || !cond)
        return items;

    const int dpi = std::max<int>(96, static_cast<int>(GetDpiForWindow(overflow)));
    const int maxDim = std::max(160, MulDiv(160, dpi, 96));

    // Query the XAML DesktopWindowContentBridge directly first; fall back to overflow/children only if empty.
    std::vector<HWND> primary;
    if (const HWND bridge = FindWindowExW(overflow, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr))
        primary.push_back(bridge);
    else
        primary.push_back(overflow);

    int unnamedCounter = 0;
    const auto scanTargets = [&](const std::vector<HWND>& targets) {
        for (HWND target : targets) {
            ComPtr<IUIAutomationElement> root;
            if (FAILED(automation->ElementFromHandle(target, &root)) || !root) continue;
            ComPtr<IUIAutomationElementArray> buttons;
            if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), cacheReq.Get(), &buttons)) || !buttons) continue;

            int count = 0;
            buttons->get_Length(&count);
            for (int i = 0; i < count; ++i) {
                ComPtr<IUIAutomationElement> el;
                if (FAILED(buttons->GetElement(i, &el)) || !el) continue;
                RECT rc{};
                const bool hasRect = SUCCEEDED(el->get_CachedBoundingRectangle(&rc)) && !IsRectEmpty(&rc);
                const int width = rc.right - rc.left, height = rc.bottom - rc.top;
                if (hasRect && (width < 12 || height < 12 || width > maxDim || height > maxDim)) continue;

                Text name = readCachedStringProp(el.Get(), UIA_NamePropertyId);
                if (name.empty()) name = readCachedStringProp(el.Get(), UIA_LegacyIAccessibleNamePropertyId);
                if (name.empty()) name = readCachedStringProp(el.Get(), UIA_HelpTextPropertyId);

                const Text autoId = readCachedStringProp(el.Get(), UIA_AutomationIdPropertyId);
                const Text cls = readCachedStringProp(el.Get(), UIA_ClassNamePropertyId);
                const bool trayButton = containsCI(cls.c_str(), L"SystemTray") || containsCI(cls.c_str(), L"NotifyIcon") ||
                    containsCI(autoId.c_str(), L"SystemTrayIcon") || containsCI(autoId.c_str(), L"NotifyIcon");
                if (!hasRect && (!trayButton || name.empty())) continue;
                if (isBuiltInTaskbarSystemButton(name, autoId, cls)) continue;
                if (name.empty()) {
                    if (!trayButton) continue;
                    name = L"Bildirim simgesi " + std::to_wstring(++unnamedCounter);
                }

                std::vector<int> rid = readCachedRuntimeId(el.Get());
                const bool duplicate = std::any_of(items.begin(), items.end(), [&](const OverflowButton& existing) {
                    if (!rid.empty() && !existing.runtimeId.empty()) return existing.runtimeId == rid;
                    return existing.name == name &&
                        std::abs(existing.rect.left - rc.left) <= 8 &&
                        std::abs(existing.rect.top - rc.top) <= 8;
                });
                if (!duplicate) items.push_back({std::move(name), rc, std::move(rid), el, false});
            }
        }
    };

    scanTargets(primary);
    if (items.empty()) {
        std::vector<HWND> fallback;
        if (primary.front() != overflow) fallback.push_back(overflow);
        EnumChildWindows(overflow, [](HWND child, LPARAM lp) -> BOOL {
            reinterpret_cast<std::vector<HWND>*>(lp)->push_back(child);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&fallback));
        scanTargets(fallback);
    }

    std::stable_sort(items.begin(), items.end(), [](const OverflowButton& a, const OverflowButton& b) {
        if (a.rect.top != b.rect.top) return a.rect.top < b.rect.top;
        return a.rect.left < b.rect.left;
    });
    return items;
}

std::vector<OverflowButton> collectPromotedTaskbarButtonsWithUia(IUIAutomation* automation, HWND taskbar,
                                                                 ComPtr<IUIAutomationElement>* outChevron = nullptr) {
    std::vector<OverflowButton> items;
    if (!taskbar || !automation) return items;

    auto cacheReq = createOverflowButtonCacheReq(automation);
    if (!cacheReq) return items;

    VARIANT buttonType{};
    buttonType.vt = VT_I4;
    buttonType.lVal = UIA_ButtonControlTypeId;
    ComPtr<IUIAutomationCondition> cond;
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, buttonType, &cond)) || !cond)
        return items;

    std::vector<HWND> roots;
    EnumChildWindows(taskbar, [](HWND child, LPARAM lp) -> BOOL {
        wchar_t cls[96]{};
        if (GetClassNameW(child, cls, ARRAYSIZE(cls)) > 0 &&
            (wcscmp(cls, L"Windows.UI.Composition.DesktopWindowContentBridge") == 0 ||
             wcscmp(cls, L"TrayNotifyWnd") == 0)) {
            reinterpret_cast<std::vector<HWND>*>(lp)->push_back(child);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&roots));
    if (roots.empty()) roots.push_back(taskbar);

    LONG chevronLeft = -1;
    LONG omniLeft = 0x7FFFFFFF;
    struct Candidate {
        Text name;
        Text autoId;
        Text cls;
        RECT rc{};
        std::vector<int> rid;
        ComPtr<IUIAutomationElement> el;
    };
    std::vector<Candidate> candidates;

    for (HWND target : roots) {
        ComPtr<IUIAutomationElement> root;
        if (FAILED(automation->ElementFromHandle(target, &root)) || !root) continue;
        ComPtr<IUIAutomationElementArray> buttons;
        if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, cond.Get(), cacheReq.Get(), &buttons)) || !buttons) continue;

        int count = 0;
        buttons->get_Length(&count);
        for (int i = 0; i < count; ++i) {
            ComPtr<IUIAutomationElement> el;
            if (FAILED(buttons->GetElement(i, &el)) || !el) continue;

            RECT rc{};
            el->get_CachedBoundingRectangle(&rc);
            BSTR nameBstr{};
            el->get_CachedName(&nameBstr);
            Text name = nameBstr ? nameBstr : L"";
            if (nameBstr) SysFreeString(nameBstr);
            if (name.empty()) name = readCachedStringProp(el.Get(), UIA_LegacyIAccessibleNamePropertyId);
            const Text autoId = readCachedStringProp(el.Get(), UIA_AutomationIdPropertyId);
            const Text cls = readCachedStringProp(el.Get(), UIA_ClassNamePropertyId);

            const bool hasBounds = rc.right > rc.left && rc.bottom > rc.top;
            const bool isChevron = isChevronText(name.c_str()) || isChevronText(autoId.c_str()) ||
                wcscmp(cls.c_str(), L"SystemTray.ChevronButton") == 0;
            if (isChevron && outChevron && (!*outChevron || hasBounds)) {
                *outChevron = el;
            }
            if (hasBounds) {
                if (isChevron) {
                    chevronLeft = std::max(chevronLeft, rc.left);
                } else if (containsCI(cls.c_str(), L"OmniButton") ||
                           containsCI(cls.c_str(), L"Language") ||
                           containsCI(autoId.c_str(), L"ControlCenter") ||
                           containsCI(autoId.c_str(), L"Clock")) {
                    omniLeft = std::min(omniLeft, rc.left);
                }
            }

            const bool isNormalTray = wcscmp(cls.c_str(), L"SystemTray.NormalButton") == 0 &&
                (wcscmp(autoId.c_str(), L"SystemTrayIcon") == 0 ||
                 containsCI(autoId.c_str(), L"NotifyIcon"));
            if (!isNormalTray) continue;
            if (isBuiltInTaskbarSystemButton(name, autoId, cls)) continue;
            if (name.empty()) continue;

            candidates.push_back({std::move(name), autoId, cls, rc, readCachedRuntimeId(el.Get()), el});
        }
    }

    for (auto& c : candidates) {
        const bool hasBounds = c.rc.right > c.rc.left && c.rc.bottom > c.rc.top;
        if (hasBounds) {
            if (chevronLeft >= 0 && c.rc.left < chevronLeft - 4) continue;
            if (omniLeft < 0x7FFFFFFF && c.rc.left >= omniLeft - 2) continue;
        }
        const bool duplicate = std::any_of(items.begin(), items.end(), [&](const OverflowButton& existing) {
            if (!c.rid.empty() && !existing.runtimeId.empty()) return existing.runtimeId == c.rid;
            return existing.name == c.name;
        });
        if (!duplicate) {
            items.push_back({std::move(c.name), c.rc, std::move(c.rid), std::move(c.el), true});
        }
    }

    std::sort(items.begin(), items.end(), [](const OverflowButton& a, const OverflowButton& b) {
        return a.rect.left < b.rect.left;
    });
    return items;
}

ComPtr<IUIAutomationScrollPattern> findOverflowVerticalScroller(IUIAutomation* automation, HWND overflow) {
    if (!automation || !overflow) return nullptr;
    VARIANT trueVal{};
    trueVal.vt = VT_BOOL;
    trueVal.boolVal = VARIANT_TRUE;
    ComPtr<IUIAutomationCondition> cond;
    if (FAILED(automation->CreatePropertyCondition(UIA_IsScrollPatternAvailablePropertyId, trueVal, &cond)) || !cond)
        return nullptr;

    // Scan only the XAML DesktopWindowContentBridge when present (all Win11 overflow controls live inside it).
    const HWND target = FindWindowExW(overflow, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr);
    const HWND rootHwnd = target ? target : overflow;
    ComPtr<IUIAutomationElement> root;
    if (FAILED(automation->ElementFromHandle(rootHwnd, &root)) || !root) return nullptr;
    ComPtr<IUIAutomationElementArray> scrollers;
    if (FAILED(root->FindAll(TreeScope_Descendants, cond.Get(), &scrollers)) || !scrollers) return nullptr;
    int n = 0;
    scrollers->get_Length(&n);
    for (int i = 0; i < n; ++i) {
        ComPtr<IUIAutomationElement> el;
        if (FAILED(scrollers->GetElement(i, &el)) || !el) continue;
        ComPtr<IUIAutomationScrollPattern> sp;
        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ScrollPatternId, IID_PPV_ARGS(&sp))) && sp) {
            BOOL vScrollable = FALSE;
            if (SUCCEEDED(sp->get_CurrentVerticallyScrollable(&vScrollable)) && vScrollable)
                return sp;
        }
    }
    return nullptr;
}

int channelDist(DWORD a, DWORD b) {
    const int dr = std::abs(static_cast<int>((a >> 16) & 0xFF) - static_cast<int>((b >> 16) & 0xFF));
    const int dg = std::abs(static_cast<int>((a >> 8) & 0xFF) - static_cast<int>((b >> 8) & 0xFF));
    const int db = std::abs(static_cast<int>(a & 0xFF) - static_cast<int>(b & 0xFF));
    return std::max({dr, dg, db});
}

std::vector<DWORD> renderOverflowPixels(HWND overflow, int ovW, int ovH) {
    std::vector<DWORD> image(static_cast<size_t>(ovW) * ovH);
    HDC memDC = CreateCompatibleDC(nullptr);
    if (!memDC) return {};
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = ovW;
    bi.bmiHeader.biHeight = -ovH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    DWORD* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(memDC, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    if (!dib || !pixels) {
        if (dib) DeleteObject(dib);
        DeleteDC(memDC);
        return {};
    }

    HGDIOBJ oldBmp = SelectObject(memDC, dib);
    std::fill_n(pixels, static_cast<size_t>(ovW) * ovH, 0u);
    constexpr UINT renderFullContent = 0x00000002;
    const bool rendered = PrintWindow(overflow, memDC, renderFullContent) != FALSE;
    GdiFlush();

    if (rendered) std::copy_n(pixels, image.size(), image.data());
    SelectObject(memDC, oldBmp);
    DeleteObject(dib);
    DeleteDC(memDC);
    return rendered ? std::move(image) : std::vector<DWORD>{};
}

void captureOverflowIcons(HWND overflow, const std::vector<OverflowButton>& buttons,
                          std::vector<std::shared_ptr<Gdiplus::Bitmap>>& outIcons,
                          const std::vector<bool>* needMask = nullptr) {
    RECT ovRect{};
    if (!GetWindowRect(overflow, &ovRect)) return;
    const int ovW = ovRect.right - ovRect.left;
    const int ovH = ovRect.bottom - ovRect.top;
    if (ovW <= 0 || ovH <= 0 || ovW > 2048 || ovH > 2048) return;

    // PrintWindow waits for Explorer. Allow only one render in flight and keep the tray worker responsive.
    static auto* busy = new std::atomic<bool>(false);
    if (busy->exchange(true)) return;
    auto slot = std::shared_ptr<std::atomic<bool>>(busy, [](std::atomic<bool>* value) { value->store(false); });
    const auto deadline = GetTickCount64() + 90;
    auto work = launchAsync([overflow, ovW, ovH, expected = ovRect, deadline, slot = std::move(slot)] {
        RECT before{}, after{};
        if (GetTickCount64() >= deadline || !GetWindowRect(overflow, &before) || !EqualRect(&before, &expected)) return std::vector<DWORD>{};
        auto pixels = renderOverflowPixels(overflow, ovW, ovH);
        if (!GetWindowRect(overflow, &after) || !EqualRect(&after, &expected)) pixels.clear();
        return pixels;
    });
    if (work.wait_for(std::chrono::milliseconds(90)) != std::future_status::ready) return;
    std::vector<DWORD> pixels;
    try {
        pixels = work.get();
    } catch (const std::future_error&) {
        return;
    }
    if (pixels.empty()) return;
    outIcons.assign(buttons.size(), nullptr);
    for (size_t idx = 0; idx < buttons.size(); ++idx) {
        if (needMask && idx < needMask->size() && !(*needMask)[idx]) continue;
        const RECT& rc = buttons[idx].rect;
        const int rawBx = std::max<int>(0, rc.left - ovRect.left);
        const int rawBy = std::max<int>(0, rc.top - ovRect.top);
        const int rawBr = std::min<int>(ovW, rc.right - ovRect.left);
        const int rawBb = std::min<int>(ovH, rc.bottom - ovRect.top);
        const int rawBw = rawBr - rawBx;
        const int rawBh = rawBb - rawBy;
        if (rawBw < 12 || rawBh < 12) continue;

        // Inset more at the bottom to exclude Windows 11's keyboard focus underline inside the button cell.
        const int pad = std::max(3, std::min(rawBw, rawBh) / 10);
        const int padBot = std::max(pad + 2, rawBh / 7);
        const int bx = rawBx + pad;
        const int by = rawBy + pad;
        const int br = rawBr - pad;
        const int bb = rawBb - padBot;
        const int bw = br - bx;
        const int bh = bb - by;
        if (bw < 8 || bh < 8) continue;

        auto pxAt = [&](int x, int y) -> DWORD {
            return pixels[static_cast<size_t>(by + y) * ovW + (bx + x)];
        };

        const POINT corners[] = {{0, 0}, {bw - 1, 0}, {0, bh - 1}, {bw - 1, bh - 1}};
        DWORD bg = 0;
        for (POINT c : corners) {
            const DWORD p = pxAt(c.x, c.y);
            if ((p & 0x00FFFFFFu) != 0 || (p >> 24) != 0) { bg = p; break; }
        }

        bool cellHasAlpha = false;
        bool cellVaries = false;
        const DWORD firstPx = pxAt(0, 0);
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                const DWORD p = pxAt(x, y);
                if ((p >> 24) != 0) cellHasAlpha = true;
                if (channelDist(p, firstPx) > 4) cellVaries = true;
            }
        }
        if (!cellVaries) continue;

        auto isBg = [&](DWORD p) -> bool {
            if (cellHasAlpha && (p >> 24) <= 12) return true;
            return channelDist(p, bg) <= 14;
        };

        std::vector<uint8_t> bgMask(static_cast<size_t>(bw) * bh, 0);
        std::queue<int> q;
        auto pushIfBg = [&](int x, int y) {
            const size_t i = static_cast<size_t>(y) * bw + x;
            if (!bgMask[i] && isBg(pxAt(x, y))) {
                bgMask[i] = 1;
                q.push(static_cast<int>(i));
            }
        };
        for (int x = 0; x < bw; ++x) { pushIfBg(x, 0); pushIfBg(x, bh - 1); }
        for (int y = 1; y < bh - 1; ++y) { pushIfBg(0, y); pushIfBg(bw - 1, y); }
        while (!q.empty()) {
            const int cur = q.front();
            q.pop();
            const int cx = cur % bw, cy = cur / bw;
            if (cx > 0) pushIfBg(cx - 1, cy);
            if (cx + 1 < bw) pushIfBg(cx + 1, cy);
            if (cy > 0) pushIfBg(cx, cy - 1);
            if (cy + 1 < bh) pushIfBg(cx, cy + 1);
        }

        // Remove isolated 1-2px focus bars separated vertically from the main icon body.
        std::vector<int> rowCount(bh, 0);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x)
                if (!bgMask[static_cast<size_t>(y) * bw + x]) ++rowCount[y];
        int bestBandStart = 0, bestBandEnd = bh - 1, bestBandArea = -1;
        for (int y = 0; y < bh;) {
            while (y < bh && rowCount[y] == 0) ++y;
            if (y >= bh) break;
            const int s = y;
            int area = 0;
            while (y < bh && rowCount[y] > 0) { area += rowCount[y]; ++y; }
            if (area > bestBandArea) { bestBandArea = area; bestBandStart = s; bestBandEnd = y - 1; }
        }
        if (bestBandArea > 0) {
            for (int y = 0; y < bh; ++y) {
                if (y < bestBandStart - 1 || y > bestBandEnd + 1) {
                    for (int x = 0; x < bw; ++x) bgMask[static_cast<size_t>(y) * bw + x] = 1;
                }
            }
        }

        int minX = bw, minY = bh, maxX = -1, maxY = -1;
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                if (!bgMask[static_cast<size_t>(y) * bw + x]) {
                    minX = std::min(minX, x);
                    minY = std::min(minY, y);
                    maxX = std::max(maxX, x);
                    maxY = std::max(maxY, y);
                }
            }
        }
        if (maxX < minX || maxY < minY) continue;

        const int fgW = maxX - minX + 1;
        const int fgH = maxY - minY + 1;
        const int side = std::min(std::max(bw, bh), std::max({fgW + 2, fgH + 2, bw / 2}));
        const int cropX = (minX + maxX + 1) / 2 - side / 2;
        const int cropY = (minY + maxY + 1) / 2 - side / 2;

        auto bmp = std::make_unique<Gdiplus::Bitmap>(side, side, PixelFormat32bppPARGB);
        Gdiplus::BitmapData data{};
        Gdiplus::Rect lockRect(0, 0, side, side);
        if (bmp->LockBits(&lockRect, Gdiplus::ImageLockModeWrite, PixelFormat32bppPARGB, &data) == Gdiplus::Ok) {
            for (int y = 0; y < side; ++y) {
                auto* dst = reinterpret_cast<DWORD*>(static_cast<BYTE*>(data.Scan0) + y * data.Stride);
                const int sy = cropY + y;
                for (int x = 0; x < side; ++x) {
                    const int sx = cropX + x;
                    if (sx < 0 || sy < 0 || sx >= bw || sy >= bh || bgMask[static_cast<size_t>(sy) * bw + sx]) {
                        dst[x] = 0;
                    } else {
                        const DWORD px = pxAt(sx, sy);
                        if (cellHasAlpha) {
                            const unsigned a = (px >> 24) & 0xFFu;
                            const unsigned r = std::min<unsigned>(a, (px >> 16) & 0xFFu);
                            const unsigned g = std::min<unsigned>(a, (px >> 8) & 0xFFu);
                            const unsigned b = std::min<unsigned>(a, px & 0xFFu);
                            dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
                        } else {
                            dst[x] = px | 0xFF000000u;
                        }
                    }
                }
            }
            bmp->UnlockBits(&data);
            outIcons[idx] = normalizeAppIcon(*bmp);
        }
    }

}

void appendClassicToolbarIcons(HWND toolbar, bool onTaskbar, const std::vector<NotifyIconEntry>& regEntries,
                               std::vector<TrayItem>& items) {
    if (!toolbar) return;
    constexpr UINT sendFlags = SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT;
    DWORD_PTR count = 0;
    if (!SendMessageTimeoutW(toolbar, TB_BUTTONCOUNT, 0, 0, sendFlags, 100, &count) ||
        !count || count > 512) return;

    DWORD pid = 0;
    GetWindowThreadProcessId(toolbar, &pid);
    if (!pid) return;

    static HANDLE timedOutProcess = nullptr;
    if (timedOutProcess) {
        if (WaitForSingleObject(timedOutProcess, 0) == WAIT_TIMEOUT) return;
        CloseHandle(timedOutProcess);
        timedOutProcess = nullptr;
    }
    const HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | SYNCHRONIZE, FALSE, pid);
    if (!process) return;

    constexpr SIZE_T bufBytes = 4096;
    void* remote = VirtualAllocEx(process, nullptr, bufBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) {
        CloseHandle(process);
        return;
    }

    struct TrayData64 {
        HWND hwnd;
        UINT uID;
        UINT uCallbackMessage;
        DWORD reserved[2];
        HICON hIcon;
    };

    for (DWORD_PTR i = 0; i < count; ++i) {
        DWORD_PTR gotButton = 0;
        if (!SendMessageTimeoutW(toolbar, TB_GETBUTTON, i, reinterpret_cast<LPARAM>(remote),
            sendFlags, 100, &gotButton)) {
            timedOutProcess = process;
            break;
        }
        if (!gotButton) continue;
        TBBUTTON btn{};
        SIZE_T read = 0;
        if (!ReadProcessMemory(process, remote, &btn, sizeof(btn), &read) || read != sizeof(btn)) continue;
        if ((btn.fsState & TBSTATE_HIDDEN) || (btn.fsStyle & BTNS_SEP) || !btn.dwData) continue;

        TrayData64 td{};
        if (!ReadProcessMemory(process, reinterpret_cast<const void*>(btn.dwData), &td, sizeof(td), &read) ||
            read != sizeof(td) || !IsWindow(td.hwnd) || td.uCallbackMessage < WM_USER)
            continue;

        const bool dup = std::any_of(items.begin(), items.end(), [&](const TrayItem& existing) {
            return existing.targetHwnd == td.hwnd && existing.uid == td.uID;
        });
        if (dup) continue;

        wchar_t tipBuf[512]{};
        DWORD_PTR textLen = 0;
        if (!SendMessageTimeoutW(toolbar, TB_GETBUTTONTEXTW, btn.idCommand, 0, sendFlags, 100, &textLen)) break;
        if (textLen > 0 && textLen < ARRAYSIZE(tipBuf)) {
            if (!SendMessageTimeoutW(toolbar, TB_GETBUTTONTEXTW, btn.idCommand,
                reinterpret_cast<LPARAM>(remote), sendFlags, 100, &textLen)) {
                timedOutProcess = process;
                break;
            }
            if (textLen > 0 && textLen < ARRAYSIZE(tipBuf))
                ReadProcessMemory(process, remote, tipBuf, static_cast<SIZE_T>(textLen) * sizeof(wchar_t), &read);
        }

        const Text name = tipBuf[0] ? Text(tipBuf) : Text(L"Uygulama");
        std::shared_ptr<Gdiplus::Bitmap> rawIcon;
        if (td.hIcon) {
            if (HICON copy = CopyIcon(td.hIcon)) {
                rawIcon = bitmapFromHIcon(copy);
                DestroyIcon(copy);
            }
        }
        const auto* entry = matchNotifyRegistry(regEntries, name);
        if (!rawIcon) rawIcon = resolveTrayIcon(name, nullptr, entry);
        TrayItem item{name, std::move(rawIcon), td.hwnd, td.uID, td.uCallbackMessage,
                      onTaskbar, trayAppIdentity(entry)};
        if (tipBuf[0]) appendUniqueTrayItem(items, std::move(item));
        else items.push_back(std::move(item));
    }

    if (timedOutProcess != process) {
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
    }
}

bool tryCaptureClassicTray(std::vector<TrayItem>& out, bool forceReload = false) {
    const HWND overflow = FindWindowW(L"NotifyIconOverflowWindow", nullptr);
    const HWND overflowBar = overflow ? FindWindowExW(overflow, nullptr, L"ToolbarWindow32", nullptr) : nullptr;
    HWND promotedBar = nullptr;
    if (const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        if (const HWND trayNotify = FindWindowExW(taskbar, nullptr, L"TrayNotifyWnd", nullptr)) {
            if (const HWND sysPager = FindWindowExW(trayNotify, nullptr, L"SysPager", nullptr)) {
                promotedBar = FindWindowExW(sysPager, nullptr, L"ToolbarWindow32", nullptr);
            }
        }
    }
    if (!overflowBar && !promotedBar) return false;

    const auto regEntries = cachedNotifyIconRegistry(forceReload);
    std::vector<TrayItem> items;
    appendClassicToolbarIcons(overflowBar, false, regEntries, items);
    appendClassicToolbarIcons(promotedBar, true, regEntries, items);
    if (items.empty()) return false;
    out = std::move(items);
    return true;
}

const OverflowButton* matchOverflowButton(const std::vector<OverflowButton>& buttons,
                                         const TrayItem& item, const std::vector<NotifyIconEntry>& registry) {
    const Text key = trayNameKey(item.name);
    const OverflowButton* withoutBounds = nullptr;
    for (const auto& button : buttons) {
        if (trayNameKey(button.name) != key) continue;
        const Text otherIdentity = trayAppIdentity(matchNotifyRegistry(registry, button.name));
        if (!item.identity.empty() && otherIdentity != item.identity) continue;
        if (!IsRectEmpty(&button.rect)) return &button;
        withoutBounds = &button;
    }
    if (!item.identity.empty()) {
        for (const auto& button : buttons) {
            if (trayAppIdentity(matchNotifyRegistry(registry, button.name)) != item.identity) continue;
            if (!IsRectEmpty(&button.rect)) return &button;
            if (!withoutBounds) withoutBounds = &button;
        }
    }
    return withoutBounds;
}

Text cleanMenuLabel(const Text& raw) {
    Text out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t ch = raw[i];
        if (ch == L'\t') break;
        if (ch == L'&') {
            if (i + 1 < raw.size() && raw[i + 1] == L'&') {
                out.push_back(L'&');
                ++i;
            }
            continue;
        }
        if (ch == L'\r' || ch == L'\n') out.push_back(L' ');
        else out.push_back(ch);
    }
    size_t start = 0;
    while (start < out.size() && std::iswspace(out[start])) ++start;
    size_t end = out.size();
    while (end > start && std::iswspace(out[end - 1])) --end;
    return out.substr(start, end - start);
}

ComPtr<IAccessible> accessiblePopup(HWND menuHwnd) {
    ComPtr<IAccessible> acc;
    if (!menuHwnd || !IsWindow(menuHwnd)) return acc;
    for (const DWORD object : {static_cast<DWORD>(OBJID_CLIENT), static_cast<DWORD>(OBJID_MENU)}) {
        if (SUCCEEDED(AccessibleObjectFromWindow(menuHwnd, object, IID_IAccessible,
            reinterpret_cast<void**>(acc.ReleaseAndGetAddressOf()))) && acc)
            return acc;
    }
    return nullptr;
}

struct MsaaMenuEntry {
    Text name;
    LONG child = 0;
    LONG role = 0;
    bool separator = false;
    bool disabled = false;
    bool checked = false;
    bool isDefault = false;
    bool hasSubmenu = false;
    RECT rect{};
};

std::vector<MsaaMenuEntry> collectMsaaMenuEntries(HWND menuHwnd) {
    std::vector<MsaaMenuEntry> entries;
    const auto acc = accessiblePopup(menuHwnd);
    if (!acc) return entries;

    LONG count = 0;
    if (FAILED(acc->get_accChildCount(&count)) || count <= 0) return entries;
    count = std::min<LONG>(count, 80);

    for (LONG i = 1; i <= count; ++i) {
        VARIANT varChild{};
        varChild.vt = VT_I4;
        varChild.lVal = i;

        VARIANT varRole{};
        VariantInit(&varRole);
        LONG role = 0;
        if (SUCCEEDED(acc->get_accRole(varChild, &varRole)) && varRole.vt == VT_I4) role = varRole.lVal;
        VariantClear(&varRole);

        VARIANT varState{};
        VariantInit(&varState);
        LONG state = 0;
        if (SUCCEEDED(acc->get_accState(varChild, &varState)) && varState.vt == VT_I4) state = varState.lVal;
        VariantClear(&varState);
        if (state & STATE_SYSTEM_INVISIBLE) continue;

        BSTR nameBstr = nullptr;
        acc->get_accName(varChild, &nameBstr);
        Text name = nameBstr ? nameBstr : L"";
        if (nameBstr) SysFreeString(nameBstr);

        long l = 0, t = 0, w = 0, h = 0;
        acc->accLocation(&l, &t, &w, &h, varChild);

        MsaaMenuEntry entry{};
        entry.name = std::move(name);
        entry.child = i;
        entry.role = role;
        entry.separator = (role == ROLE_SYSTEM_SEPARATOR);
        entry.disabled = (state & STATE_SYSTEM_UNAVAILABLE) != 0;
        entry.checked = (state & STATE_SYSTEM_CHECKED) != 0;
        entry.isDefault = (state & STATE_SYSTEM_DEFAULT) != 0;
        entry.hasSubmenu = (state & STATE_SYSTEM_HASPOPUP) != 0;
        entry.rect = {l, t, l + w, t + h};
        entries.push_back(std::move(entry));
    }
    return entries;
}

struct UiaMenuEntry {
    Text name;
    CONTROLTYPEID ctrlType = 0;
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    bool hasSubmenu = false;
    RECT rect{};
    ComPtr<IUIAutomationElement> element;
};

std::vector<UiaMenuEntry> collectUiaMenuEntries(IUIAutomation* automation, HWND menuHwnd, bool menuItemsOnly = false,
                                                IUIAutomationElement* customRoot = nullptr) {
    std::vector<UiaMenuEntry> entries;
    if (!automation) return entries;
    auto cacheReq = createPopupMenuCacheReq(automation);
    if (!cacheReq) return entries;

    ComPtr<IUIAutomationElement> root = customRoot;
    if (!root) {
        if (!menuHwnd || !IsWindow(menuHwnd)) return entries;
        if (FAILED(automation->ElementFromHandle(menuHwnd, &root)) || !root) return entries;
    }

    RECT winRect{};
    if (menuHwnd && IsWindow(menuHwnd)) GetWindowRect(menuHwnd, &winRect);

    ComPtr<IUIAutomationCondition> trueCond;
    if (FAILED(automation->CreateTrueCondition(&trueCond)) || !trueCond) return entries;

    ComPtr<IUIAutomationElementArray> all;
    if (FAILED(root->FindAllBuildCache(TreeScope_Descendants, trueCond.Get(), cacheReq.Get(), &all)) || !all)
        return entries;

    int count = 0;
    all->get_Length(&count);
    const int limit = std::min(count, 280);

    struct TextSpan {
        Text text;
        RECT rect{};
    };
    struct RawNode {
        CONTROLTYPEID type = 0;
        Text name;
        RECT rect{};
        bool enabled = true;
        bool checked = false;
        bool hasSub = false;
        ComPtr<IUIAutomationElement> el;
    };

    std::vector<TextSpan> textSpans;
    std::vector<RECT> excludedContainerRects;
    std::vector<RawNode> menuNodes;
    std::vector<RawNode> generalNodes;
    std::vector<RawNode> customInvokableNodes;
    std::vector<UiaMenuEntry> separators;

    const auto cachedStringProp = [](IUIAutomationElement* el, PROPERTYID prop) -> Text {
        VARIANT v{};
        VariantInit(&v);
        Text out;
        if (SUCCEEDED(el->GetCachedPropertyValue(prop, &v)) && v.vt == VT_BSTR && v.bstrVal) {
            out = v.bstrVal;
        }
        VariantClear(&v);
        return out;
    };

    const auto cachedBoolProp = [](IUIAutomationElement* el, PROPERTYID prop) -> bool {
        VARIANT v{};
        VariantInit(&v);
        bool out = false;
        if (SUCCEEDED(el->GetCachedPropertyValue(prop, &v)) && v.vt == VT_BOOL && v.boolVal != VARIANT_FALSE) {
            out = true;
        }
        VariantClear(&v);
        return out;
    };

    for (int i = 0; i < limit; ++i) {
        ComPtr<IUIAutomationElement> el;
        if (FAILED(all->GetElement(i, &el)) || !el) continue;

        CONTROLTYPEID ctrlType = 0;
        if (FAILED(el->get_CachedControlType(&ctrlType))) continue;

        RECT rc{};
        el->get_CachedBoundingRectangle(&rc);
        if (IsRectEmpty(&rc)) continue;

        BOOL offscreen = FALSE;
        el->get_CachedIsOffscreen(&offscreen);
        if (offscreen && !IsRectEmpty(&winRect)) {
            RECT inter{};
            if (!IntersectRect(&inter, &rc, &winRect)) continue;
        }

        BSTR nameBstr{};
        el->get_CachedName(&nameBstr);
        Text name = nameBstr ? nameBstr : L"";
        if (nameBstr) SysFreeString(nameBstr);
        if (name.empty()) name = cachedStringProp(el.Get(), UIA_LegacyIAccessibleNamePropertyId);

        if (ctrlType == UIA_TextControlTypeId) {
            if (!name.empty()) textSpans.push_back({name, rc});
            // Some WebView2 / WinUI menus expose clickable Text nodes with InvokePattern.
            if (!menuItemsOnly && !name.empty() &&
                (cachedBoolProp(el.Get(), UIA_IsInvokePatternAvailablePropertyId) ||
                 cachedBoolProp(el.Get(), UIA_IsTogglePatternAvailablePropertyId))) {
                BOOL enabled = TRUE;
                el->get_CachedIsEnabled(&enabled);
                customInvokableNodes.push_back({ctrlType, std::move(name), rc, enabled != FALSE, false, false, el});
            }
            continue;
        }

        if (ctrlType == UIA_SliderControlTypeId || ctrlType == UIA_ScrollBarControlTypeId) {
            excludedContainerRects.push_back(rc);
            continue;
        }

        if (ctrlType == UIA_SeparatorControlTypeId) {
            UiaMenuEntry sep{};
            sep.ctrlType = ctrlType;
            sep.separator = true;
            sep.rect = rc;
            separators.push_back(std::move(sep));
            continue;
        }

        const bool isMenuItem = (ctrlType == UIA_MenuItemControlTypeId);
        const bool isGeneralInteractive = !menuItemsOnly &&
            (ctrlType == UIA_ButtonControlTypeId || ctrlType == UIA_ListItemControlTypeId ||
             ctrlType == UIA_CheckBoxControlTypeId || ctrlType == UIA_RadioButtonControlTypeId ||
             ctrlType == UIA_SplitButtonControlTypeId || ctrlType == UIA_HyperlinkControlTypeId ||
             ctrlType == UIA_TreeItemControlTypeId || ctrlType == UIA_DataItemControlTypeId);
        const bool isCustomInvokable = !menuItemsOnly && !isMenuItem && !isGeneralInteractive &&
            (ctrlType == UIA_CustomControlTypeId || ctrlType == UIA_GroupControlTypeId || ctrlType == UIA_PaneControlTypeId) &&
            (cachedBoolProp(el.Get(), UIA_IsInvokePatternAvailablePropertyId) ||
             cachedBoolProp(el.Get(), UIA_IsTogglePatternAvailablePropertyId));
        if (!isMenuItem && !isGeneralInteractive && !isCustomInvokable) continue;

        BOOL enabled = TRUE;
        el->get_CachedIsEnabled(&enabled);

        bool checked = false;
        VARIANT vToggle{};
        VariantInit(&vToggle);
        if (SUCCEEDED(el->GetCachedPropertyValue(UIA_ToggleToggleStatePropertyId, &vToggle)) &&
            vToggle.vt == VT_I4 && vToggle.lVal == ToggleState_On)
            checked = true;
        VariantClear(&vToggle);
        if (!checked && cachedBoolProp(el.Get(), UIA_SelectionItemIsSelectedPropertyId)) checked = true;

        bool hasSub = false;
        VARIANT vExp{};
        VariantInit(&vExp);
        if (SUCCEEDED(el->GetCachedPropertyValue(UIA_ExpandCollapseExpandCollapseStatePropertyId, &vExp)) &&
            vExp.vt == VT_I4 && vExp.lVal != ExpandCollapseState_LeafNode)
            hasSub = true;
        VariantClear(&vExp);
        if (!hasSub) {
            VARIANT vState{};
            VariantInit(&vState);
            if (SUCCEEDED(el->GetCachedPropertyValue(UIA_LegacyIAccessibleStatePropertyId, &vState)) &&
                vState.vt == VT_I4 && (vState.lVal & STATE_SYSTEM_HASPOPUP) != 0)
                hasSub = true;
            VariantClear(&vState);
        }

        RawNode node{ctrlType, std::move(name), rc, enabled != FALSE, checked, hasSub, el};
        if (isMenuItem) menuNodes.push_back(std::move(node));
        else if (isGeneralInteractive) generalNodes.push_back(std::move(node));
        else customInvokableNodes.push_back(std::move(node));
    }

    auto& chosen = !menuNodes.empty() ? menuNodes : (!generalNodes.empty() ? generalNodes : customInvokableNodes);
    if (menuNodes.empty() && !excludedContainerRects.empty()) {
        chosen.erase(std::remove_if(chosen.begin(), chosen.end(), [&](const RawNode& node) {
            if (node.type != UIA_ButtonControlTypeId && node.type != UIA_ThumbControlTypeId) return false;
            const int cx = (node.rect.left + node.rect.right) / 2;
            const int cy = (node.rect.top + node.rect.bottom) / 2;
            for (const RECT& container : excludedContainerRects) {
                if (cx >= container.left && cx <= container.right && cy >= container.top && cy <= container.bottom)
                    return true;
            }
            return false;
        }), chosen.end());
    }

    for (auto& node : chosen) {
        if (!node.name.empty()) continue;
        std::vector<const TextSpan*> inside;
        for (const auto& ts : textSpans) {
            const int cx = (ts.rect.left + ts.rect.right) / 2;
            const int cy = (ts.rect.top + ts.rect.bottom) / 2;
            if (cx >= node.rect.left - 2 && cx <= node.rect.right + 2 &&
                cy >= node.rect.top - 2 && cy <= node.rect.bottom + 2) {
                inside.push_back(&ts);
            }
        }
        std::stable_sort(inside.begin(), inside.end(), [](const TextSpan* a, const TextSpan* b) {
            if (std::abs(a->rect.top - b->rect.top) > 4) return a->rect.top < b->rect.top;
            return a->rect.left < b->rect.left;
        });
        for (const TextSpan* ts : inside) {
            const Text cleaned = cleanMenuLabel(ts->text);
            if (cleaned.empty()) continue;
            if (!node.name.empty()) {
                if (node.name == cleaned) continue;
                node.name += L" · ";
            }
            node.name += cleaned;
        }
    }

    const auto typePriority = [](CONTROLTYPEID t) {
        if (t == UIA_MenuItemControlTypeId) return 4;
        if (t == UIA_CheckBoxControlTypeId || t == UIA_RadioButtonControlTypeId) return 3;
        if (t == UIA_ButtonControlTypeId || t == UIA_SplitButtonControlTypeId || t == UIA_HyperlinkControlTypeId) return 2;
        return 1;
    };

    for (auto& node : chosen) {
        const Text cleaned = cleanMenuLabel(node.name);
        if (cleaned.empty()) continue;
        bool merged = false;
        for (auto& existing : entries) {
            if (existing.separator) continue;
            if (cleanMenuLabel(existing.name) != cleaned) continue;
            const int interTop = std::max(existing.rect.top, node.rect.top);
            const int interBot = std::min(existing.rect.bottom, node.rect.bottom);
            const int minH = std::max<int>(1, std::min<int>(existing.rect.bottom - existing.rect.top,
                node.rect.bottom - node.rect.top));
            if (interBot - interTop >= (minH * 6) / 10) {
                if (typePriority(node.type) > typePriority(existing.ctrlType)) {
                    existing.ctrlType = node.type;
                    existing.element = node.el;
                    existing.enabled = node.enabled;
                    existing.checked = node.checked;
                    existing.hasSubmenu = existing.hasSubmenu || node.hasSub;
                }
                merged = true;
                break;
            }
        }
        if (!merged) {
            entries.push_back({std::move(node.name), node.type, false, node.enabled, node.checked, node.hasSub, node.rect, node.el});
        }
    }

    if (!entries.empty() && !separators.empty()) {
        for (auto& sep : separators) entries.push_back(std::move(sep));
    }

    std::stable_sort(entries.begin(), entries.end(), [](const UiaMenuEntry& a, const UiaMenuEntry& b) {
        if (std::abs(a.rect.top - b.rect.top) > 3) return a.rect.top < b.rect.top;
        return a.rect.left < b.rect.left;
    });
    return entries;
}

std::vector<UiaMenuEntry> collectUiaMenuEntriesDeep(IUIAutomation* automation, HWND menuHwnd, bool menuItemsOnly = false,
                                                    IUIAutomationElement* customRoot = nullptr) {
    auto entries = collectUiaMenuEntries(automation, menuHwnd, menuItemsOnly, customRoot);
    if (!entries.empty() || customRoot || !menuHwnd || !IsWindow(menuHwnd)) return entries;

    // Some WinUI 3 / WebView2 / Electron popups expose UIA items only under a hosted child bridge HWND.
    std::vector<HWND> children;
    EnumChildWindows(menuHwnd, [](HWND child, LPARAM lp) -> BOOL {
        if (IsWindowVisible(child)) reinterpret_cast<std::vector<HWND>*>(lp)->push_back(child);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&children));
    for (HWND child : children) {
        entries = collectUiaMenuEntries(automation, child, menuItemsOnly, nullptr);
        if (!entries.empty()) return entries;
    }
    return {};
}

HWND findNewPopupForPid(DWORD ownerPid, const std::vector<HWND>& existingPopups) {
    struct Search {
        DWORD pid;
        const std::vector<HWND>* existing;
        HWND found{};
    } ctx{ownerPid, &existingPopups};
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        auto* s = reinterpret_cast<Search*>(lp);
        if (!IsWindowVisible(w) || isWindowCloakedByDwm(w)) return TRUE;
        DWORD p = 0;
        GetWindowThreadProcessId(w, &p);
        if (p != s->pid) return TRUE;
        if (std::find(s->existing->begin(), s->existing->end(), w) != s->existing->end()) return TRUE;
        RECT rc{};
        if (!GetWindowRect(w, &rc) || rc.right - rc.left < 36 || rc.bottom - rc.top < 16) return TRUE;
        s->found = w;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::vector<HWND> snapshotVisibleForPid(DWORD ownerPid) {
    struct Gather {
        DWORD pid;
        std::vector<HWND> list;
    } ctx{ownerPid};
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        auto* g = reinterpret_cast<Gather*>(lp);
        if (!IsWindowVisible(w)) return TRUE;
        DWORD p = 0;
        GetWindowThreadProcessId(w, &p);
        if (p == g->pid) g->list.push_back(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.list;
}

std::vector<TrayMenuItem> readHMenuItems(IUIAutomation* uia, HMENU hMenu, HWND menuHwnd, const std::vector<int>& parentPath, int depth = 0) {
    std::vector<TrayMenuItem> result;
    if (!hMenu || !IsMenu(hMenu) || depth > 5) return result;

    std::optional<std::vector<MsaaMenuEntry>> msaaEntries;
    std::optional<std::vector<UiaMenuEntry>> uiaEntries;
    const int count = GetMenuItemCount(hMenu);
    size_t uiaIdx = 0;

    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mii{sizeof(mii)};
        mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(hMenu, i, TRUE, &mii)) continue;

        if (mii.fType & MFT_SEPARATOR) {
            if (!result.empty() && !result.back().separator) {
                TrayMenuItem sep{};
                sep.separator = true;
                sep.rawMenuIndex = i;
                sep.parentPath = parentPath;
                result.push_back(std::move(sep));
            }
            continue;
        }

        wchar_t buf[256]{};
        GetMenuStringW(hMenu, i, buf, ARRAYSIZE(buf), MF_BYPOSITION);
        if (!buf[0]) {
            MENUITEMINFOW strMii{sizeof(strMii)};
            strMii.fMask = MIIM_STRING;
            strMii.dwTypeData = buf;
            strMii.cch = ARRAYSIZE(buf) - 1;
            GetMenuItemInfoW(hMenu, i, TRUE, &strMii);
        }
        Text raw = buf;
        if (raw.empty() && menuHwnd) {
            if (!msaaEntries) msaaEntries = collectMsaaMenuEntries(menuHwnd);
            const auto entry = std::find_if(msaaEntries->begin(), msaaEntries->end(),
                [i](const MsaaMenuEntry& row) { return row.child == i + 1; });
            if (entry != msaaEntries->end() && !entry->separator) raw = entry->name;
        }
        if (raw.empty() && menuHwnd && uia) {
            if (!uiaEntries) uiaEntries = collectUiaMenuEntriesDeep(uia, menuHwnd, true);
            size_t nonSep = 0;
            for (const auto& u : *uiaEntries) {
                if (u.separator) continue;
                if (nonSep == uiaIdx) { raw = u.name; break; }
                ++nonSep;
            }
        }
        ++uiaIdx;

        Text label = cleanMenuLabel(raw);
        if (label.empty()) continue;

        TrayMenuItem item{};
        item.label = std::move(label);
        item.rawName = std::move(raw);
        item.cmdId = mii.wID;
        item.rawMenuIndex = i;
        item.parentPath = parentPath;
        item.disabled = (mii.fState & (MFS_DISABLED | MFS_GRAYED)) != 0;
        item.checked = (mii.fState & MFS_CHECKED) != 0;
        item.isDefault = (mii.fState & MFS_DEFAULT) != 0;
        item.hasSubmenu = (mii.hSubMenu != nullptr);

        if (mii.hSubMenu && IsMenu(mii.hSubMenu) && depth < 5) {
            std::vector<int> childPath = parentPath;
            childPath.push_back(i);
            item.children = readHMenuItems(uia, mii.hSubMenu, nullptr, childPath, depth + 1);
            if (item.children.empty() && menuHwnd) {
                DWORD_PTR r1 = 0, r2 = 0;
                SendMessageTimeoutW(menuHwnd, 0x01E5 /*MN_SELECTITEM*/, i, 0, SMTO_ABORTIFHUNG, 100, &r1);
                SendMessageTimeoutW(menuHwnd, 0x01E3 /*MN_OPENHIERARCHY*/, 0, 0, SMTO_ABORTIFHUNG, 150, &r2);
                HWND subWnd = reinterpret_cast<HWND>(r2);
                if (!subWnd || !IsWindow(subWnd) || nativePopupHandle(subWnd) != mii.hSubMenu)
                    subWnd = findWin32MenuForHandle(mii.hSubMenu, menuHwnd);
                if (subWnd) cloakMenuWindow(subWnd, true);
                item.children = readHMenuItems(uia, mii.hSubMenu, subWnd, childPath, depth + 1);
                if (subWnd) {
                    SendMessageTimeoutW(menuHwnd, 0x01E4 /*MN_CLOSEHIERARCHY*/, 0, 0, SMTO_ABORTIFHUNG, 100, &r1);
                }
            }
        }
        result.push_back(std::move(item));
    }
    while (!result.empty() && result.back().separator) result.pop_back();
    return result;
}

std::vector<TrayMenuItem> buildMonsterControlMenu() {
    DWORD fanMode = 1, bytes = sizeof(fanMode);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\OEM\\GamingCenter2\\MyFan3",
        L"FanMode", RRF_RT_REG_DWORD, nullptr, &fanMode, &bytes);

    std::vector<TrayMenuItem> result;
    TrayMenuItem launchItem{};
    launchItem.label = L"Enable Monster Control Center";
    launchItem.rawName = launchItem.label;
    launchItem.cmdId = 9001;
    result.push_back(std::move(launchItem));

    TrayMenuItem modeMenu{};
    modeMenu.label = L"Operating Mode";
    modeMenu.rawName = modeMenu.label;
    modeMenu.cmdId = 9000;
    modeMenu.rawMenuIndex = 1;
    modeMenu.hasSubmenu = true;
    const wchar_t* modes[3] = {L"Office Mode", L"Game Mode", L"Turbo Mode"};
    for (int m = 0; m < 3; ++m) {
        TrayMenuItem sub{};
        sub.label = modes[m];
        sub.rawName = modes[m];
        sub.cmdId = 9010 + m;
        sub.rawMenuIndex = m;
        sub.parentPath = {1};
        sub.checked = (static_cast<int>(fanMode) == m);
        modeMenu.children.push_back(std::move(sub));
    }
    result.push_back(std::move(modeMenu));

    TrayMenuItem exitItem{};
    exitItem.label = L"Exit";
    exitItem.rawName = exitItem.label;
    exitItem.cmdId = 9003;
    exitItem.rawMenuIndex = 2;
    result.push_back(std::move(exitItem));
    return result;
}

std::vector<TrayMenuItem> buildKasperskyMenu(const Text& appName) {
    std::vector<TrayMenuItem> result;
    if (containsCI(appName.c_str(), L"vpn")) {
        TrayMenuItem openItem{};
        openItem.label = L"Kaspersky VPN’i aç";
        openItem.rawName = openItem.label;
        openItem.cmdId = 9002;
        openItem.rawMenuIndex = -1;
        openItem.isDefault = true;
        result.push_back(std::move(openItem));
        return result;
    }

    if (containsCI(appName.c_str(), L"password")) {
        TrayMenuItem openItem{};
        openItem.label = L"Kaspersky Password Manager’ı aç";
        openItem.rawName = openItem.label;
        openItem.cmdId = 9002;
        openItem.rawMenuIndex = -1;
        openItem.isDefault = true;
        result.push_back(std::move(openItem));
        return result;
    }

    TrayMenuItem openItem{};
    openItem.label = L"Kaspersky’yi aç";
    openItem.rawName = openItem.label;
    openItem.cmdId = 9002;
    openItem.rawMenuIndex = -1;
    openItem.isDefault = true;
    result.push_back(std::move(openItem));

    TrayMenuItem secItem{};
    secItem.label = L"Windows Güvenliği";
    secItem.rawName = secItem.label;
    secItem.launchTarget = L"windowsdefender:";
    result.push_back(std::move(secItem));
    return result;
}

std::vector<TrayMenuItem> buildNvidiaTrayMenu(const Text& name) {
    if (!containsCI(name.c_str(), L"nvidia")) return {};

    std::vector<TrayMenuItem> items;
    PWSTR folder{};
    Text programFiles;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &folder))) {
        programFiles = folder;
        CoTaskMemFree(folder);
    }
    const auto addApp = [&](const wchar_t* label, const wchar_t* shellTarget, const wchar_t* installedExe) {
        Text target = shellTarget;
        ComPtr<IShellItem> app;
        if (FAILED(SHCreateItemFromParsingName(shellTarget, nullptr, IID_PPV_ARGS(&app)))) {
            if (programFiles.empty()) return;
            target = programFiles + installedExe;
            const DWORD attributes = GetFileAttributesW(target.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
        }
        TrayMenuItem item{};
        item.label = label;
        item.launchTarget = std::move(target);
        item.isDefault = items.empty();
        items.push_back(std::move(item));
    };
    addApp(L"NVIDIA App", L"shell:AppsFolder\\com.nvidia.nvapp",
        L"\\NVIDIA Corporation\\NVIDIA App\\CEF\\NVIDIA App.exe");
    addApp(L"NVIDIA Denetim Masası", L"shell:AppsFolder\\NVIDIACorp.NVIDIAControlPanel_56jybvy8sckqj!NVIDIACorp.NVIDIAControlPanel",
        L"\\NVIDIA Corporation\\Control Panel Client\\nvcplui.exe");
    return items;
}

std::vector<TrayMenuItem> buildFallbackTrayMenu(const Text& appName) {
    if (auto nv = buildNvidiaTrayMenu(appName); !nv.empty()) return nv;
    if (containsCI(appName.c_str(), L"monster")) return buildMonsterControlMenu();
    if (containsCI(appName.c_str(), L"kaspersky")) return buildKasperskyMenu(appName);
    return {};
}

std::vector<TrayMenuItem> convertMsaaEntries(const std::vector<MsaaMenuEntry>& msaaEntries, bool requireMenuRole) {
    std::vector<TrayMenuItem> result;
    for (int i = 0; i < static_cast<int>(msaaEntries.size()); ++i) {
        const auto& e = msaaEntries[i];
        if (requireMenuRole && e.role != ROLE_SYSTEM_MENUITEM && e.role != ROLE_SYSTEM_SEPARATOR) continue;
        if (e.separator) {
            if (!result.empty() && !result.back().separator) {
                TrayMenuItem sep{};
                sep.separator = true;
                sep.rawMenuIndex = i;
                result.push_back(std::move(sep));
            }
            continue;
        }
        Text label = cleanMenuLabel(e.name);
        if (label.empty()) continue;
        TrayMenuItem item{};
        item.label = std::move(label);
        item.rawName = e.name;
        item.rawMenuIndex = i;
        item.disabled = e.disabled;
        item.checked = e.checked;
        item.isDefault = e.isDefault;
        item.hasSubmenu = e.hasSubmenu;
        result.push_back(std::move(item));
    }
    while (!result.empty() && result.back().separator) result.pop_back();
    return result;
}

void dismissPopupMenu(HWND menuHwnd, bool async = false) {
    if (!menuHwnd || !IsWindow(menuHwnd)) return;
    // Keep the menu cloaked & offscreen UNTIL the target app actually hides it,
    // so it NEVER flashes on-screen right before Vetra's UI opens.
    cloakMenuWindow(menuHwnd);
    if (isWin32MenuClass(menuHwnd)) {
        DWORD_PTR r = 0;
        if (async) PostMessageW(menuHwnd, 0x01E6 /*MN_CANCELMENUS*/, 0, 0);
        else SendMessageTimeoutW(menuHwnd, 0x01E6 /*MN_CANCELMENUS*/, 0, 0, SMTO_ABORTIFHUNG, 50, &r);
        PostMessageW(menuHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        PostMessageW(menuHwnd, WM_KEYUP, VK_ESCAPE, 0);
    } else {
        // Never send WM_CLOSE to non-#32768 tray popups (e.g. Logitech G HUB MainWindow).
        PostMessageW(menuHwnd, WM_CANCELMODE, 0, 0);
        PostMessageW(menuHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        PostMessageW(menuHwnd, WM_KEYUP, VK_ESCAPE, 0);
    }
    if (!async) {
        ScopedHighResTimer hiRes;
        for (int wait = 0; wait < 8 && IsWindow(menuHwnd) && IsWindowVisible(menuHwnd); ++wait) {
            Sleep(2);
        }
    }
    // Restores immediately if hidden, or defers until !IsWindowVisible(menuHwnd).
    uncloakMenuWindow(menuHwnd, false, false);
}

bool tryExpandSubmenuNonCursor(HWND menuHwnd, IUIAutomationElement* element, ComPtr<IUIAutomationExpandCollapsePattern>& outExpand) {
    if (!element) return false;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&outExpand))) && outExpand &&
        SUCCEEDED(outExpand->Expand())) {
        return true;
    }
    ComPtr<IUIAutomationSelectionItemPattern> select;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&select))) && select &&
        SUCCEEDED(select->Select())) {
        if (menuHwnd && IsWindow(menuHwnd)) PostMessageW(menuHwnd, WM_KEYDOWN, VK_RIGHT, 0);
        return true;
    }
    element->SetFocus();
    if (menuHwnd && IsWindow(menuHwnd)) {
        PostMessageW(menuHwnd, WM_KEYDOWN, VK_RIGHT, 0);
        return true;
    }
    return false;
}

std::vector<TrayMenuItem> convertUiaEntries(IUIAutomation* uia, HWND menuHwnd, const std::vector<UiaMenuEntry>& uiaEntries,
                                            const std::vector<Text>& parentLabels = {}, int depth = 0) {
    std::vector<TrayMenuItem> result;
    DWORD ownerPid = 0;
    if (menuHwnd && IsWindow(menuHwnd)) GetWindowThreadProcessId(menuHwnd, &ownerPid);
    int expandedSubmenus = 0;

    for (int i = 0; i < static_cast<int>(uiaEntries.size()); ++i) {
        const auto& u = uiaEntries[i];
        if (u.separator) {
            if (!result.empty() && !result.back().separator) {
                TrayMenuItem sep{};
                sep.separator = true;
                sep.rawMenuIndex = i;
                sep.parentLabels = parentLabels;
                result.push_back(std::move(sep));
            }
            continue;
        }
        Text label = cleanMenuLabel(u.name);
        if (label.empty()) continue;
        TrayMenuItem item{};
        item.label = std::move(label);
        item.rawName = u.name;
        item.rawMenuIndex = i;
        item.parentLabels = parentLabels;
        item.disabled = !u.enabled;
        item.checked = u.checked;
        item.hasSubmenu = u.hasSubmenu;

        if (u.hasSubmenu && u.enabled && depth < 2 && expandedSubmenus < 5 && u.element && ownerPid) {
            ++expandedSubmenus;
            const auto before = snapshotVisibleForPid(ownerPid);
            ComPtr<IUIAutomationExpandCollapsePattern> expand;
            if (tryExpandSubmenuNonCursor(menuHwnd, u.element.Get(), expand)) {
                ScopedHighResTimer hiRes;
                HWND subPopup = nullptr;
                std::vector<UiaMenuEntry> subEntries;
                for (int wait = 0; wait < 3; ++wait) {
                    subPopup = findNewPopupForPid(ownerPid, before);
                    if (subPopup) {
                        cloakMenuWindow(subPopup, true);
                        subEntries = collectUiaMenuEntriesDeep(uia, subPopup, false);
                        if (!subEntries.empty()) break;
                    }
                    subEntries = collectUiaMenuEntriesDeep(uia, menuHwnd, true, u.element.Get());
                    if (!subEntries.empty()) break;
                    Sleep(4);
                }
                if (!subEntries.empty()) {
                    std::vector<Text> nextParents = parentLabels;
                    nextParents.push_back(item.label);
                    item.children = convertUiaEntries(uia, subPopup ? subPopup : menuHwnd, subEntries, nextParents, depth + 1);
                }
                if (expand) expand->Collapse();
                if (subPopup && IsWindowVisible(subPopup)) dismissPopupMenu(subPopup, true);
            }
        }
        result.push_back(std::move(item));
    }
    while (!result.empty() && result.back().separator) result.pop_back();
    return result;
}

std::vector<TrayMenuItem> extractPopupMenuItems(IUIAutomation* uia, HWND menuHwnd) {
    if (!menuHwnd || !IsWindow(menuHwnd)) return {};

    // 1. Native Win32 HMENU (fast direct read + recursive multi-level submenus + owner-drawn fallback).
    if (const HMENU menu = nativePopupHandle(menuHwnd)) {
        auto items = readHMenuItems(uia, menu, menuHwnd, {}, 0);
        if (!items.empty()) return items;
    }

    // 2. Single-pass cached UIA extraction (including hosted WinUI 3 / WebView2 / Electron child HWNDs).
    if (auto uiaEntries = collectUiaMenuEntriesDeep(uia, menuHwnd, false); !uiaEntries.empty()) {
        auto items = convertUiaEntries(uia, menuHwnd, uiaEntries);
        if (!items.empty()) return items;
    }

    // 3. MSAA fallback.
    if (auto msaaItems = convertMsaaEntries(collectMsaaMenuEntries(menuHwnd), false); !msaaItems.empty()) {
        return msaaItems;
    }
    return {};
}

bool waitPopupClosed(HWND popup, int maxMs) {
    ScopedHighResTimer hiRes;
    for (int elapsed = 0; elapsed < maxMs; elapsed += 2) {
        if (!IsWindow(popup) || !IsWindowVisible(popup)) return true;
        Sleep(2);
    }
    return !IsWindow(popup) || !IsWindowVisible(popup);
}

bool postClientMenuClick(HWND menuWindow, RECT row, bool activateOffscreen = false) {
    if (!menuWindow || !IsWindow(menuWindow) || IsRectEmpty(&row)) return false;
    if (activateOffscreen) {
        DWORD pid = 0;
        GetWindowThreadProcessId(menuWindow, &pid);
        if (pid) AllowSetForegroundWindow(pid);
        safeSetForeground(menuWindow);
    }
    POINT pt{(row.left + row.right) / 2, (row.top + row.bottom) / 2};
    RECT winRc{};
    if (GetWindowRect(menuWindow, &winRc) && !PtInRect(&winRc, pt)) {
        RECT origRc{};
        if (cloakedOrigRect(menuWindow, origRc) && PtInRect(&origRc, pt)) {
            pt.x = winRc.left + (pt.x - origRc.left);
            pt.y = winRc.top + (pt.y - origRc.top);
        }
    }
    HWND target = menuWindow;
    POINT clientPt = pt;
    if (!ScreenToClient(menuWindow, &clientPt)) return false;
    if (HWND child = ChildWindowFromPointEx(menuWindow, clientPt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED)) {
        if (child != menuWindow) {
            POINT childPt = pt;
            if (ScreenToClient(child, &childPt)) {
                target = child;
                clientPt = childPt;
            }
        }
    }
    const LPARAM lp = MAKELPARAM(clientPt.x, clientPt.y);
    ScopedHighResTimer hiRes;
    PostMessageW(target, WM_MOUSEMOVE, 0, lp);
    Sleep(6);
    PostMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    Sleep(10);
    PostMessageW(target, WM_LBUTTONUP, 0, lp);
    return true;
}

bool labelsMatchCI(const Text& a, const Text& b) {
    if (a.empty() || b.empty()) return false;
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

int findMenuCommand(IUIAutomation* uia, HMENU menu, HWND menuWindow, const TrayMenuItem& item) {
    const int count = GetMenuItemCount(menu);
    const auto usable = [&](int idx) {
        const auto state = GetMenuState(menu, idx, MF_BYPOSITION);
        return state != static_cast<UINT>(-1) && !(state & (MF_DISABLED | MF_GRAYED | MF_SEPARATOR));
    };

    int match = -1;
    for (int i = 0; i < count; ++i) {
        wchar_t raw[256]{};
        GetMenuStringW(menu, i, raw, ARRAYSIZE(raw), MF_BYPOSITION);
        if (cleanMenuLabel(raw) != item.label || item.label.empty() || !usable(i)) continue;
        if (match >= 0) { match = -1; break; }
        match = i;
    }
    if (match >= 0) return match;

    for (int i = 0; i < count; ++i) {
        wchar_t raw[256]{};
        GetMenuStringW(menu, i, raw, ARRAYSIZE(raw), MF_BYPOSITION);
        if (!labelsMatchCI(cleanMenuLabel(raw), item.label) || !usable(i)) continue;
        if (match >= 0) { match = -1; break; }
        match = i;
    }
    if (match >= 0) return match;

    if (item.cmdId != 0) {
        for (int i = 0; i < count; ++i) {
            MENUITEMINFOW mii{sizeof(mii)};
            mii.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE;
            if (!GetMenuItemInfoW(menu, i, TRUE, &mii)) continue;
            if ((mii.fType & MFT_SEPARATOR) || (mii.fState & (MFS_DISABLED | MFS_GRAYED))) continue;
            if (mii.wID == item.cmdId) {
                if (match >= 0) { match = -1; break; }
                match = i;
            }
        }
        if (match >= 0) return match;
    }

    if (menuWindow && !item.label.empty()) {
        for (const auto& entry : collectMsaaMenuEntries(menuWindow)) {
            if (entry.separator || entry.disabled || !labelsMatchCI(cleanMenuLabel(entry.name), item.label)) continue;
            const int idx = static_cast<int>(entry.child) - 1;
            if (idx >= 0 && idx < count && usable(idx)) return idx;
        }
        if (uia) {
            size_t uiaNonSep = 0;
            for (const auto& entry : collectUiaMenuEntriesDeep(uia, menuWindow, true)) {
                if (entry.separator) continue;
                if (entry.enabled && labelsMatchCI(cleanMenuLabel(entry.name), item.label)) {
                    size_t posNonSep = 0;
                    for (int i = 0; i < count; ++i) {
                        const auto st = GetMenuState(menu, i, MF_BYPOSITION);
                        if (st == static_cast<UINT>(-1) || (st & MF_SEPARATOR)) continue;
                        if (posNonSep == uiaNonSep && usable(i)) return i;
                        ++posNonSep;
                    }
                }
                ++uiaNonSep;
            }
        }
    }

    return -1;
}

bool invokePopupMenuItem(IUIAutomation* uia, HWND popup, const TrayMenuItem& item, const std::vector<TrayMenuItem>& rootItems) {
    if (!IsWindow(popup)) return false;
    if (HMENU menu = nativePopupHandle(popup)) {
        HWND menuWindow = popup;
        const std::vector<TrayMenuItem>* level = &rootItems;
        for (const int parentRaw : item.parentPath) {
            const auto parent = std::find_if(level->begin(), level->end(),
                [&](const TrayMenuItem& row) { return row.rawMenuIndex == parentRaw; });
            if (parent == level->end()) return false;
            const int index = findMenuCommand(uia, menu, menuWindow, *parent);
            HMENU nextMenu = index >= 0 ? GetSubMenu(menu, index) : nullptr;
            if (!nextMenu) return false;
            DWORD_PTR unused{}, opened{};
            SendMessageTimeoutW(menuWindow, 0x01E5 /*MN_SELECTITEM*/, index, 0, SMTO_ABORTIFHUNG, 120, &unused);
            SendMessageTimeoutW(menuWindow, 0x01E3 /*MN_OPENHIERARCHY*/, 0, 0, SMTO_ABORTIFHUNG, 160, &opened);
            HWND nextWindow = reinterpret_cast<HWND>(opened);
            if (!IsWindow(nextWindow) || nativePopupHandle(nextWindow) != nextMenu)
                nextWindow = findWin32MenuForHandle(nextMenu, menuWindow);
            if (!nextWindow || nativePopupHandle(nextWindow) != nextMenu) return false;
            cloakMenuWindow(nextWindow, true);
            menu = nextMenu;
            menuWindow = nextWindow;
            level = &parent->children;
        }
        const int index = findMenuCommand(uia, menu, menuWindow, item);
        if (index >= 0 && !GetSubMenu(menu, index)) {
            // Restore empty GDI clip region (window remains offscreen + alpha=0) so Win32 hit/state checks pass.
            GUITHREADINFO gti{sizeof(gti)};
            const DWORD tid = GetWindowThreadProcessId(menuWindow, nullptr);
            HWND menuOwner = (tid && GetGUIThreadInfo(tid, &gti) && IsWindow(gti.hwndMenuOwner)) ? gti.hwndMenuOwner : nullptr;
            DWORD ownerPid = 0;
            GetWindowThreadProcessId(menuWindow, &ownerPid);
            if (ownerPid) AllowSetForegroundWindow(ownerPid);
            DWORD_PTR unused{};

            // Strategy 1: Synchronized MN_SELECTITEM + MN_BUTTONDOWN + async MN_BUTTONUP.
            // Wait up to 160ms (we are on TrayWorker, so 0ms UI freeze!) — prevents prematurely firing
            // MN_CANCELMENUS and aborting Electron/TPM_RETURNCMD Quit/Exit commands!
            SendMessageTimeoutW(menuWindow, 0x01E5 /*MN_SELECTITEM*/, index, 0, SMTO_ABORTIFHUNG, 120, &unused);
            SendMessageTimeoutW(menuWindow, 0x01ED /*MN_BUTTONDOWN*/, index, 0, SMTO_ABORTIFHUNG, 120, &unused);
            PostMessageW(menuWindow, 0x01EF /*MN_BUTTONUP*/, index, 0);
            if (waitPopupClosed(popup, 160)) return true;

            // Strategy 2: MN_SELECTITEM + VK_RETURN to menu owner / menu window.
            SendMessageTimeoutW(menuWindow, 0x01E5 /*MN_SELECTITEM*/, index, 0, SMTO_ABORTIFHUNG, 120, &unused);
            HWND keyTarget = menuOwner ? menuOwner : menuWindow;
            PostMessageW(keyTarget, WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(keyTarget, WM_KEYUP, VK_RETURN, 0xC01C0001);
            if (waitPopupClosed(popup, 140)) return true;
            if (keyTarget != menuWindow) {
                PostMessageW(menuWindow, WM_KEYDOWN, VK_RETURN, 0x001C0001);
                PostMessageW(menuWindow, WM_KEYUP, VK_RETURN, 0xC01C0001);
                if (waitPopupClosed(popup, 120)) return true;
            }

            // Strategy 3: MSAA accDoDefaultAction on the menu item.
            if (const auto acc = accessiblePopup(menuWindow)) {
                VARIANT child{};
                child.vt = VT_I4;
                child.lVal = index + 1;
                if (acc->accDoDefaultAction(child) == S_OK && waitPopupClosed(popup, 140)) return true;
            }

            // Strategy 4 (last resort only if menu is STILL visibly open): cancel menu & post WM_COMMAND.
            if (menuOwner && IsWindow(menuOwner) && item.cmdId != 0 && IsWindowVisible(popup)) {
                SendMessageTimeoutW(popup, 0x01E6 /*MN_CANCELMENUS*/, 0, 0, SMTO_ABORTIFHUNG, 80, &unused);
                waitPopupClosed(popup, 40);
                PostMessageW(menuOwner, WM_COMMAND, MAKEWPARAM(item.cmdId, 0), 0);
                return true;
            }
            return !IsWindow(popup) || !IsWindowVisible(popup);
        }
        if (menuWindow != popup) return false;
    }

    if (!item.parentPath.empty()) return false;

    HWND activePopup = popup;
    ComPtr<IUIAutomationElement> scopeRoot;
    DWORD ownerPid = 0;
    GetWindowThreadProcessId(popup, &ownerPid);
    if (ownerPid) AllowSetForegroundWindow(ownerPid);

    for (const Text& parentLabel : item.parentLabels) {
        const auto curEntries = collectUiaMenuEntriesDeep(uia, activePopup, false, scopeRoot.Get());
        const auto it = std::find_if(curEntries.begin(), curEntries.end(), [&](const UiaMenuEntry& e) {
            return !e.separator && e.enabled && labelsMatchCI(cleanMenuLabel(e.name), parentLabel);
        });
        if (it == curEntries.end() || !it->element) return false;
        const auto before = snapshotVisibleForPid(ownerPid);
        ComPtr<IUIAutomationExpandCollapsePattern> expand;
        if (!tryExpandSubmenuNonCursor(activePopup, it->element.Get(), expand)) return false;
        ScopedHighResTimer hiRes;
        HWND nextPopup = nullptr;
        for (int wait = 0; wait < 7; ++wait) {
            nextPopup = findNewPopupForPid(ownerPid, before);
            if (nextPopup) { cloakMenuWindow(nextPopup, true); break; }
            if (!collectUiaMenuEntriesDeep(uia, activePopup, true, it->element.Get()).empty()) break;
            Sleep(6);
        }
        if (nextPopup) {
            activePopup = nextPopup;
            scopeRoot.Reset();
        } else {
            scopeRoot = it->element;
        }
    }


    const auto uiaList = collectUiaMenuEntriesDeep(uia, activePopup, false, scopeRoot.Get());
    const UiaMenuEntry* matched = nullptr;
    for (const auto& entry : uiaList) {
        if (!entry.separator && entry.enabled && cleanMenuLabel(entry.name) == item.label) {
            matched = &entry;
            break;
        }
    }
    if (!matched) {
        for (const auto& entry : uiaList) {
            if (!entry.separator && entry.enabled && labelsMatchCI(cleanMenuLabel(entry.name), item.label)) {
                matched = &entry;
                break;
            }
        }
    }

    if (matched) {
        // Strategy 1: Bounded synchronous UIA Invoke.
        if (matched->element) {
            const InvokeOutcome out = tryInvokeBounded(matched->element.Get(), 260);
            if (out == InvokeOutcome::TimedOut) return true;
            if (out == InvokeOutcome::Succeeded && waitPopupClosed(activePopup, 180)) return true;
        }

        // Strategy 2: MSAA accDoDefaultAction if popup is still open.
        if (item.parentLabels.empty() && IsWindow(activePopup) && IsWindowVisible(activePopup)) {
            if (const auto acc = accessiblePopup(activePopup)) {
                for (const auto& entry : collectMsaaMenuEntries(activePopup)) {
                    if (entry.separator || entry.disabled || entry.hasSubmenu) continue;
                    if (!labelsMatchCI(cleanMenuLabel(entry.name), item.label)) continue;
                    VARIANT child{};
                    child.vt = VT_I4;
                    child.lVal = entry.child;
                    if (acc->accDoDefaultAction(child) == S_OK && waitPopupClosed(activePopup, 140))
                        return true;
                }
            }
        }

        // Strategy 3: Direct client mouse click using fresh live element bounding rect.
        if (IsWindow(activePopup) && IsWindowVisible(activePopup)) {
            RECT liveRect = matched->rect;
            if (matched->element) {
                RECT fresh{};
                if (SUCCEEDED(matched->element->get_CurrentBoundingRectangle(&fresh)) && !IsRectEmpty(&fresh))
                    liveRect = fresh;
            }
            if (postClientMenuClick(activePopup, liveRect, true) && waitPopupClosed(activePopup, 160))
                return true;
        }

        // Strategy 4: Select / SetFocus + VK_RETURN (offscreen), then arrow-key walk if still open.
        if (matched->element && IsWindow(activePopup) && IsWindowVisible(activePopup)) {
            ComPtr<IUIAutomationSelectionItemPattern> sel;
            if (SUCCEEDED(matched->element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&sel))) && sel)
                sel->Select();
            matched->element->SetFocus();
            safeSetForeground(activePopup);
            Sleep(12);
            PostMessageW(activePopup, WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(activePopup, WM_KEYUP, VK_RETURN, 0xC01C0001);
            if (waitPopupClosed(activePopup, 120)) return true;
            if (GetForegroundWindow() == activePopup) {
                INPUT enter[2]{};
                enter[0].type = enter[1].type = INPUT_KEYBOARD;
                enter[0].ki.wVk = enter[1].ki.wVk = VK_RETURN;
                enter[1].ki.dwFlags = KEYEVENTF_KEYUP;
                SendInput(ARRAYSIZE(enter), enter, sizeof(INPUT));
                if (waitPopupClosed(activePopup, 120)) return true;
            }
            if (IsWindow(activePopup) && IsWindowVisible(activePopup)) {
                int navSteps = 0;
                bool foundPos = false;
                for (const auto& e : uiaList) {
                    if (e.separator || !e.enabled) continue;
                    ++navSteps;
                    if (&e == matched) { foundPos = true; break; }
                }
                if (foundPos && navSteps > 0 && navSteps <= 24) {
                    safeSetForeground(activePopup);
                    for (int k = 0; k < navSteps; ++k) {
                        PostMessageW(activePopup, WM_KEYDOWN, VK_DOWN, 0x01500001);
                        PostMessageW(activePopup, WM_KEYUP, VK_DOWN, 0xC1500001);
                        Sleep(3);
                    }
                    PostMessageW(activePopup, WM_KEYDOWN, VK_RETURN, 0x001C0001);
                    PostMessageW(activePopup, WM_KEYUP, VK_RETURN, 0xC01C0001);
                    if (waitPopupClosed(activePopup, 140)) return true;
                }
            }
        }
        return !IsWindow(activePopup) || !IsWindowVisible(activePopup);
    }

    if (item.parentLabels.empty()) {
        if (const auto acc = accessiblePopup(popup)) {
            const auto entries = collectMsaaMenuEntries(popup);
            for (const auto& entry : entries) {
                if (entry.separator || entry.disabled || entry.hasSubmenu || !labelsMatchCI(cleanMenuLabel(entry.name), item.label)) continue;
                VARIANT child{};
                child.vt = VT_I4;
                child.lVal = entry.child;
                if (acc->accDoDefaultAction(child) == S_OK && waitPopupClosed(popup, 140)) return true;
                if (postClientMenuClick(popup, entry.rect, true) && waitPopupClosed(popup, 140)) return true;
            }
        }
    }
    return false;
}

void cloakTaskbarForTempReveal(HWND taskbar) {
    if (!taskbar || !IsWindow(taskbar)) return;
    const HANDLE selfMarker = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentProcessId()));
    RECT rgnBox{};
    if (GetWindowRgnBox(taskbar, &rgnBox) != NULLREGION || !GetPropW(taskbar, L"Vetra.PrimaryRgn.v1")) {
        if (HRGN empty = CreateRectRgn(0, 0, 0, 0)) {
            if (SetWindowRgn(taskbar, empty, TRUE)) SetPropW(taskbar, L"Vetra.PrimaryRgn.v1", selfMarker);
            else DeleteObject(empty);
        }
    }
    LONG_PTR ex = GetWindowLongPtrW(taskbar, GWL_EXSTYLE);
    if ((ex & WS_EX_TRANSPARENT) == 0 && SetPropW(taskbar, L"Vetra.BarTransparent.v1", selfMarker)) {
        ex |= WS_EX_TRANSPARENT;
        SetWindowLongPtrW(taskbar, GWL_EXSTYLE, ex);
    }
    constexpr LONG_PTR kNoRedir = 0x00200000L;
    if ((ex & kNoRedir) == 0 && ((ex & WS_EX_LAYERED) == 0 || GetPropW(taskbar, L"Vetra.PrimaryLayer.v1") != nullptr)) {
        if (SetPropW(taskbar, L"Vetra.PrimaryLayer.v1", selfMarker)) {
            if ((ex & WS_EX_LAYERED) == 0) SetWindowLongPtrW(taskbar, GWL_EXSTYLE, ex | WS_EX_LAYERED);
            SetLayeredWindowAttributes(taskbar, 0, 0, LWA_ALPHA);
        }
    }
}

// Explorer interactions are serialized on the tray worker.
enum class TrayJobKind { Capture, LeftClick, RightClickMenu, ExecuteMenu, DismissCleanup, ShowWindowsTray };

struct TrayJob {
    TrayJobKind kind = TrayJobKind::Capture;
    uint64_t generation = 0;
    HWND notifyHwnd{};
    HWND panelHwnd{};
    HICON vetraIcon{};
    bool forceReload = false;
    int iconIndex = -1;
    TrayItem item;
    POINT clickPt{};
    HWND lastPopupHwnd{};
    TrayMenuItem execItem;
    std::vector<TrayMenuItem> rootMenuItems;
};

struct TrayWorkerResult {
    TrayJobKind kind = TrayJobKind::Capture;
    uint64_t generation = 0;
    bool ok = false;
    bool executed = false;
    bool dismissPending = false;
    bool finalizeOnly = false;
    int iconIndex = -1;
    HWND lastPopupHwnd{};
    std::vector<TrayItem> items;
    std::vector<TrayMenuItem> menuItems;
};

std::mutex gWorkerMutex;
std::condition_variable gWorkerCv;
std::thread gWorkerThread;
std::optional<TrayJob> gPendingJob;
std::atomic<uint64_t> gActiveJobSeq{0};
std::atomic<bool> gWorkerShutdown{false};
HANDLE gCancelEvent = nullptr;

std::mutex gResultMutex;
std::optional<TrayWorkerResult> gWorkerResult;

bool jobCancelled(uint64_t seq) {
    return gWorkerShutdown.load(std::memory_order_acquire) ||
        gActiveJobSeq.load(std::memory_order_acquire) != seq;
}

void publishTrayResult(const TrayJob& job, uint64_t seq, TrayWorkerResult result) {
    if (!job.notifyHwnd || jobCancelled(seq)) return;
    std::lock_guard lock(gResultMutex);
    if (jobCancelled(seq)) return;
    const bool wake = !gWorkerResult;
    // Never let a finalize-only completion signal drop an unconsumed icon payload on the UI thread:
    // merge finalize into the pending payload by clearing its dismissPending flag instead.
    if (result.finalizeOnly && gWorkerResult && gWorkerResult->kind == TrayJobKind::Capture &&
        gWorkerResult->generation == result.generation && !gWorkerResult->finalizeOnly) {
        gWorkerResult->dismissPending = false;
    } else {
        gWorkerResult = std::move(result);
    }
    if (wake && !PostMessageW(job.notifyHwnd, TrayWorkerMsg, 0, 0)) gWorkerResult.reset();
}

bool hasPendingFollowupJob() {
    std::lock_guard lock(gWorkerMutex);
    return gPendingJob.has_value();
}

bool waitInterruptible(DWORD ms, uint64_t seq, HANDLE wakeEv = nullptr) {
    if (jobCancelled(seq)) return false;
    HANDLE handles[2]{gCancelEvent, wakeEv};
    DWORD count = 0;
    if (gCancelEvent) handles[count++] = gCancelEvent;
    if (wakeEv) handles[count++] = wakeEv;
    if (count == 0) {
        Sleep(ms);
        return !jobCancelled(seq);
    }
    WaitForMultipleObjects(count, handles, FALSE, ms);
    return !jobCancelled(seq);
}

void moveCloakedMenusToDeferred(bool executed) {
    std::vector<HWND> cloakedHwnds;
    {
        std::lock_guard lock(gCloakMutex);
        for (const auto& r : gCloakedMenus) cloakedHwnds.push_back(r.hwnd);
    }
    for (HWND w : cloakedHwnds) {
        if (executed) {
            uncloakMenuWindow(w, false, true);
        } else if (w && IsWindow(w) && IsWindowVisible(w)) {
            dismissPopupMenu(w, true);
        } else {
            uncloakMenuWindow(w, false, false);
        }
    }
}

void revealTrayTaskbar(HWND taskbar, uint64_t seq, bool& revealed) {
    if (IsWindowVisible(taskbar) || jobCancelled(seq)) return;
    cloakTaskbarForTempReveal(taskbar);
    ShowWindowAsync(taskbar, SW_SHOWNOACTIVATE);
    revealed = true;
    for (int attempt = 0; attempt < 24 && !IsWindowVisible(taskbar) && !jobCancelled(seq); ++attempt)
        waitInterruptible(3, seq);
}

HWND ensureOverflowOpen(IUIAutomation* uia, HWND taskbar, ComPtr<IUIAutomationElement>& cachedChevron,
                        HWND& cachedTaskbar, HANDLE ovReadyEv, uint64_t seq, bool& outRevealed) {
    if (HWND already = findVisibleOverflow()) {
        moveOverflowOffscreen(already);
        return already;
    }
    if (!taskbar || !IsWindow(taskbar) || !uia || jobCancelled(seq)) return nullptr;

    if (const HWND hiddenOv = FindWindowW(L"TopLevelWindowForOverflowXamlIsland", nullptr)) {
        moveOverflowOffscreen(hiddenOv);
    }

    revealTrayTaskbar(taskbar, seq, outRevealed);
    if (jobCancelled(seq)) return nullptr;

    auto waitForOverflow = [&](int maxMs) -> HWND {
        const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(maxMs);
        while (!jobCancelled(seq)) {
            if (HWND ov = findVisibleOverflow()) {
                moveOverflowOffscreen(ov);
                return ov;
            }
            const ULONGLONG nowTick = GetTickCount64();
            if (nowTick >= deadline) break;
            const DWORD slice = static_cast<DWORD>(std::min<ULONGLONG>(8, deadline - nowTick));
            waitInterruptible(slice, seq, ovReadyEv);
        }
        HWND ov = findVisibleOverflow();
        if (ov) moveOverflowOffscreen(ov);
        return ov;
    };

    if (ovReadyEv) ResetEvent(ovReadyEv);
    bool invoked = false;
    if (cachedTaskbar == taskbar && cachedChevron) {
        RECT rc{};
        const bool hasRect = SUCCEEDED(cachedChevron->get_CurrentBoundingRectangle(&rc)) &&
            rc.right > rc.left && rc.bottom > rc.top;
        if (hasRect && tryInvoke(cachedChevron.Get())) {
            invoked = true;
        } else {
            cachedChevron.Reset();
        }
    }
    if (!invoked) {
        ComPtr<IUIAutomationElement> found;
        if (invokeTrayOverflowWithUia(uia, taskbar, true, &found)) {
            invoked = true;
            if (found) { cachedTaskbar = taskbar; cachedChevron = std::move(found); }
        } else if (!jobCancelled(seq) && invokeTrayOverflowWithUia(uia, taskbar, false, &found)) {
            invoked = true;
            if (found) { cachedTaskbar = taskbar; cachedChevron = std::move(found); }
        }
    }

    // NEVER double-invoke chevron while Explorer is still opening it! Wait up to 320ms on ovReadyEv
    // (returns in 8-20ms on the normal fast path).
    HWND overflow = invoked ? waitForOverflow(320) : nullptr;
    if (!overflow && !invoked && !jobCancelled(seq)) {
        if (ovReadyEv) ResetEvent(ovReadyEv);
        if (invokeViaWinBWithUia(uia, taskbar)) {
            overflow = waitForOverflow(260);
        }
    }

    if (overflow) {
        moveOverflowOffscreen(overflow);
    }
    return overflow;
}

HWND trayInputWindow(HWND host) {
    if (const HWND bridge = FindWindowExW(host, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr))
        return bridge;
    return host;
}

class TrayMenuCursorGuard {
    RECT previous{};
    RECT bounds{};
    bool active = false;

public:
    TrayMenuCursorGuard() {
        POINT cursor{};
        if (!GetClipCursor(&previous) || !GetCursorPos(&cursor) || !PtInRect(&previous, cursor)) return;
        bounds = {cursor.x, cursor.y, cursor.x + 1, cursor.y + 1};
        active = ClipCursor(&bounds) != FALSE;
    }
    ~TrayMenuCursorGuard() {
        RECT current{};
        if (!active || !GetClipCursor(&current) || !EqualRect(&current, &bounds)) return;
        const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const LONG top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const RECT desktop{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN),
            top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        ClipCursor(EqualRect(&previous, &desktop) ? nullptr : &previous);
    }
    explicit operator bool() const { return active; }
    TrayMenuCursorGuard(const TrayMenuCursorGuard&) = delete;
    TrayMenuCursorGuard& operator=(const TrayMenuCursorGuard&) = delete;
};

bool postFocusedTrayMenuKey(HWND host, IUIAutomationElement* target, uint64_t seq, HANDLE popupReady = nullptr) {
    if (!target || jobCancelled(seq) || !IsWindowVisible(host)) return false;
    DWORD shellPid = 0;
    const DWORD shellThread = GetWindowThreadProcessId(host, &shellPid);
    if (!shellThread) return false;
    AllowSetForegroundWindow(shellPid);
    safeSetForeground(host);
    if (FAILED(target->SetFocus())) return false;

    for (int attempt = 0; attempt < 4 && !jobCancelled(seq); ++attempt) {
        BOOL focused = FALSE;
        if (SUCCEEDED(target->get_CurrentHasKeyboardFocus(&focused)) && focused) {
            DWORD foregroundPid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundPid);
            if (foregroundPid != shellPid || jobCancelled(seq)) return false;

            GUITHREADINFO info{sizeof(info)};
            GetGUIThreadInfo(shellThread, &info);
            HWND receiver = info.hwndFocus;
            if (receiver != host && !IsChild(host, receiver)) receiver = trayInputWindow(host);

            // Explorer can reposition the cursor while handling the context key even when
            // it is posted directly. Keep the scope limited to dispatch, never to UIA or menu reads.
            constexpr LPARAM extended = 1L << 24;
            constexpr LPARAM released = (1UL << 30) | (1UL << 31);
            const LPARAM key = 1 | (MapVirtualKeyW(VK_APPS, MAPVK_VK_TO_VSC) << 16) | extended;
            ScopedHighResTimer timer;
            const TrayMenuCursorGuard cursor;
            if (!cursor) return false;
            const bool posted = PostMessageW(receiver, WM_KEYDOWN, VK_APPS, key) &&
                PostMessageW(receiver, WM_KEYUP, VK_APPS, key | released);
            if (posted) waitInterruptible(64, seq, popupReady);
            return posted;
        }
        waitInterruptible(8, seq);
    }
    return false;
}

bool postTrayContextClick(HWND host, const RECT& rect, bool contextMessage = false) {
    if (IsRectEmpty(&rect) || !IsWindowVisible(host)) return false;
    POINT point{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
    RECT hostRect{};
    if (!GetWindowRect(host, &hostRect) || !PtInRect(&hostRect, point)) return false;
    HWND receiver = trayInputWindow(host);
    RECT bridgeBounds{};
    if (!GetWindowRect(receiver, &bridgeBounds) || !PtInRect(&bridgeBounds, point)) receiver = host;
    // Both window messages carry an explicit location and leave physical input alone.
    if (contextMessage)
        return PostMessageW(receiver, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(receiver), MAKELPARAM(point.x, point.y));
    if (!ScreenToClient(receiver, &point)) return false;
    const LPARAM packed = MAKELPARAM(point.x, point.y);
    return PostMessageW(receiver, WM_RBUTTONDOWN, MK_RBUTTON, packed) &&
        PostMessageW(receiver, WM_RBUTTONUP, 0, packed);
}

std::vector<OverflowButton> collectSettledOverflowButtons(IUIAutomation* uia, HWND overflow, uint64_t seq,
                                                          size_t expectedCount = 0) {
    const auto started = GetTickCount64();
    std::vector<OverflowButton> best;
    int stable = 0;
    // Explorer exposes rows incrementally while the overflow opens. Once we already know the icon count
    // from a prior capture, we can finish on the first stable pass (~20ms) instead of waiting 155-300ms.
    for (int pass = 0; pass < 12 && !jobCancelled(seq); ++pass) {
        auto buttons = collectOverflowButtonsWithUia(uia, overflow);
        const bool same = !buttons.empty() && buttons.size() == best.size() &&
            std::equal(buttons.begin(), buttons.end(), best.begin(), [](const auto& left, const auto& right) {
                return left.name == right.name && EqualRect(&left.rect, &right.rect);
            });
        stable = same ? stable + 1 : 0;
        if (buttons.size() >= best.size()) best = std::move(buttons);
        const auto elapsed = GetTickCount64() - started;
        if (expectedCount > 0 && best.size() >= expectedCount && stable >= 1) break;
        if ((stable >= 2 && elapsed >= 50) || elapsed >= 180) break;
        waitInterruptible(10, seq);
    }
    return best;
}

std::optional<OverflowButton> locateOverflowTarget(IUIAutomation* uia, HWND overflow, const TrayItem& item,
                                                    const std::vector<NotifyIconEntry>& registry, uint64_t seq) {
    if (jobCancelled(seq)) return std::nullopt;
    const auto visible = collectOverflowButtonsWithUia(uia, overflow);
    if (const auto* target = matchOverflowButton(visible, item, registry)) return *target;
    const auto buttons = collectSettledOverflowButtons(uia, overflow, seq);
    if (const auto* target = matchOverflowButton(buttons, item, registry)) return *target;
    if (!buttons.empty() && !jobCancelled(seq)) {
        if (auto scroller = findOverflowVerticalScroller(uia, overflow)) {
            scroller->SetScrollPercent(UIA_ScrollPatternNoScroll, 0.0);
            waitInterruptible(14, seq);
            for (int step = 0; step < 8 && !jobCancelled(seq); ++step) {
                const auto page = collectOverflowButtonsWithUia(uia, overflow);
                if (const auto* target = matchOverflowButton(page, item, registry)) return *target;
                double current = 100.0;
                if (FAILED(scroller->get_CurrentVerticalScrollPercent(&current)) || current >= 99.0) break;
                if (FAILED(scroller->Scroll(ScrollAmount_NoAmount, ScrollAmount_LargeIncrement))) break;
                waitInterruptible(14, seq);
            }
        }
    }
    return std::nullopt;
}

void executeTrayWorkerJob(const TrayJob& job, uint64_t seq, IUIAutomation* uia,
                          ComPtr<IUIAutomationElement>& cachedChevron, HWND& cachedTaskbar,
                          HANDLE ovReadyEv, HANDLE popReadyEv) {
    TrayWorkerResult res{};
    res.kind = job.kind;
    res.generation = job.generation;
    res.iconIndex = job.iconIndex;

    gGuardNotifyHwnd.store(job.notifyHwnd, std::memory_order_relaxed);
    gGuardPanelHwnd.store(job.panelHwnd, std::memory_order_relaxed);

    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD explorerPid = 0;
    if (taskbar) GetWindowThreadProcessId(taskbar, &explorerPid);

    if (job.kind == TrayJobKind::DismissCleanup) {
        moveCloakedMenusToDeferred(false);
        if (HWND ov = findVisibleOverflow()) {
            setTrayGuardMode(explorerPid, false, true);
            dismissOverflowWindow(ov, job.panelHwnd, uia, taskbar, false, cachedChevron.Get());
        }
        setTrayGuardMode(0, false, false);
        return;
    }

    if (jobCancelled(seq)) return;

    if (job.kind == TrayJobKind::Capture) {
        ScopedHighResTimer hiRes;
        if (job.forceReload) {
            std::lock_guard lock(gTrayCacheMutex);
            gTrayIconBitmapCache.clear();
            gNotifyRegistryAt = 0;
        }
        if (tryCaptureClassicTray(res.items, job.forceReload)) {
            res.ok = true;
            publishTrayResult(job, seq, std::move(res));
            return;
        }
        if (!taskbar || !uia || jobCancelled(seq)) {
            publishTrayResult(job, seq, std::move(res));
            return;
        }

        setTrayGuardMode(explorerPid, false, true);
        bool revealed = false;
        revealTrayTaskbar(taskbar, seq, revealed);
        std::vector<OverflowButton> promoted;
        ComPtr<IUIAutomationElement> foundChevron;
        if (!jobCancelled(seq)) promoted = collectPromotedTaskbarButtonsWithUia(uia, taskbar, &foundChevron);
        if (foundChevron) {
            cachedTaskbar = taskbar;
            cachedChevron = std::move(foundChevron);
        }
        HWND overflow = ensureOverflowOpen(uia, taskbar, cachedChevron, cachedTaskbar, ovReadyEv, seq, revealed);

        const auto registry = cachedNotifyIconRegistry();
        const auto appendButtons = [&](const std::vector<OverflowButton>& buttons, HWND captureWindow) {
            std::vector<const NotifyIconEntry*> matched(buttons.size(), nullptr);
            std::vector<bool> needMask(buttons.size(), false);
            bool anyNeedCapture = false;
            for (size_t i = 0; i < buttons.size(); ++i) {
                matched[i] = matchNotifyRegistry(registry, buttons[i].name);
                if (captureWindow && (!matched[i] || isDynamicStatusTrayIcon(buttons[i].name, matched[i]))) {
                    needMask[i] = true;
                    anyNeedCapture = true;
                }
            }
            std::vector<std::shared_ptr<Gdiplus::Bitmap>> images;
            if (anyNeedCapture) {
                captureOverflowIcons(captureWindow, buttons, images, &needMask);
            }
            for (size_t i = 0; i < buttons.size() && !jobCancelled(seq); ++i) {
                const auto& button = buttons[i];
                const auto* entry = matched[i];
                auto icon = resolveTrayIcon(button.name, job.vetraIcon, entry,
                    i < images.size() ? images[i] : nullptr);
                appendUniqueTrayItem(res.items, {button.name, std::move(icon), nullptr, 0, 0,
                    button.onTaskbar, trayAppIdentity(entry)});
            }
        };

        static size_t sLastOverflowCount = 0;
        if (overflow && !jobCancelled(seq)) {
            const auto buttons = collectSettledOverflowButtons(uia, overflow, seq, job.forceReload ? 0 : sLastOverflowCount);
            if (!buttons.empty()) sLastOverflowCount = buttons.size();
            ComPtr<IUIAutomationScrollPattern> scroller;
            // Win11 overflow grid never scrolls with fewer than 8 icons; skip the extra UIA scroller walk.
            if (buttons.size() >= 8 && !jobCancelled(seq)) scroller = findOverflowVerticalScroller(uia, overflow);
            if (scroller) {
                appendButtons(buttons, overflow);
                double current = 0.0;
                if (SUCCEEDED(scroller->get_CurrentVerticalScrollPercent(&current)) && current > 1.0) {
                    scroller->SetScrollPercent(UIA_ScrollPatternNoScroll, 0.0);
                    waitInterruptible(12, seq);
                    appendButtons(collectOverflowButtonsWithUia(uia, overflow), overflow);
                }
                for (int step = 0; step < 8 && !jobCancelled(seq); ++step) {
                    current = 100.0;
                    if (FAILED(scroller->get_CurrentVerticalScrollPercent(&current)) || current >= 99.0) break;
                    if (FAILED(scroller->Scroll(ScrollAmount_NoAmount, ScrollAmount_LargeIncrement))) break;
                    waitInterruptible(14, seq);
                    appendButtons(collectOverflowButtonsWithUia(uia, overflow), overflow);
                }
                if (!jobCancelled(seq)) scroller->SetScrollPercent(UIA_ScrollPatternNoScroll, 0.0);
            } else if (!jobCancelled(seq)) {
                appendButtons(buttons, overflow);
            }
        }

        // Publish icons to the UI thread IMMEDIATELY before dismissing the offscreen overflow window
        // so the user never waits 100+ ms on Explorer's dismiss animation before seeing the grid,
        // while keeping trayCaptureInFlight armed until dismiss completes so WA_INACTIVE never closes the panel!
        const bool needDismiss = overflow && !hasPendingFollowupJob();
        if (!jobCancelled(seq)) {
            appendButtons(promoted, nullptr);
            res.ok = !res.items.empty();
            res.dismissPending = needDismiss;
            publishTrayResult(job, seq, std::move(res));
        }

        // If user clicked an icon right away, leave the already-open overflow for the follow-up job!
        if (needDismiss) {
            dismissOverflowWindow(overflow, job.panelHwnd, uia, taskbar, false, cachedChevron.Get());
        }
        gGuardHideTaskbar.store(false, std::memory_order_relaxed);
        if (!hasPendingFollowupJob()) setTrayGuardMode(0, false, false);
        if (needDismiss && !jobCancelled(seq)) {
            TrayWorkerResult done{};
            done.kind = TrayJobKind::Capture;
            done.generation = job.generation;
            done.ok = true;
            done.finalizeOnly = true;
            publishTrayResult(job, seq, std::move(done));
        }
        return;
    }

    const auto registry = cachedNotifyIconRegistry();
    if (job.kind == TrayJobKind::ShowWindowsTray) {
        setTrayGuardMode(0, false, true);
        if (taskbar && uia && !jobCancelled(seq)) {
            if (!IsWindowVisible(taskbar)) ShowWindowAsync(taskbar, SW_SHOWNOACTIVATE);
            for (int tries = 0; tries < 12 && !IsWindowVisible(taskbar) && !jobCancelled(seq); ++tries)
                waitInterruptible(8, seq);
            if (job.item.onTaskbar && !jobCancelled(seq)) {
                const auto buttons = collectPromotedTaskbarButtonsWithUia(uia, taskbar);
                if (const auto* button = matchOverflowButton(buttons, job.item, registry); button && !jobCancelled(seq))
                    res.ok = postFocusedTrayMenuKey(taskbar, button->element.Get(), seq) ||
                        (!jobCancelled(seq) && postTrayContextClick(taskbar, button->rect));
            }
            if (!res.ok && !jobCancelled(seq)) {
                HWND overflow = findVisibleOverflow();
                const auto waitForVisibleOverflow = [&] {
                    for (int tries = 0; tries < 24 && !jobCancelled(seq); ++tries) {
                        if (HWND open = findVisibleOverflow()) return open;
                        waitInterruptible(18, seq);
                    }
                    return HWND{};
                };
                if (!overflow && !jobCancelled(seq)) {
                    if (invokeTrayOverflowWithUia(uia, taskbar, false, &cachedChevron)) {
                        cachedTaskbar = taskbar;
                        overflow = waitForVisibleOverflow();
                    }
                    if (!overflow && !jobCancelled(seq) && invokeViaWinBWithUia(uia, taskbar))
                        overflow = waitForVisibleOverflow();
                }
                if (overflow && !jobCancelled(seq)) {
                    restoreWindowsOverflowPosition(overflow, taskbar);
                    res.ok = true;
                    for (int tries = 0; tries < 8 && !jobCancelled(seq); ++tries) {
                        RECT visibleBounds{};
                        if (GetWindowRect(overflow, &visibleBounds) && isOnAnyMonitor(visibleBounds)) break;
                        waitInterruptible(10, seq);
                    }
                    if (auto button = locateOverflowTarget(uia, overflow, job.item, registry, seq);
                        button && !jobCancelled(seq) && isOnAnyMonitor(button->rect)) {
                        if (!postFocusedTrayMenuKey(overflow, button->element.Get(), seq) && !jobCancelled(seq))
                            postTrayContextClick(overflow, button->rect);
                    }
                } else if (!jobCancelled(seq)) {
                    res.ok = IsWindowVisible(taskbar) != FALSE;
                }
            }
        }
        publishTrayResult(job, seq, std::move(res));
        return;
    }
    if (job.kind == TrayJobKind::LeftClick) {
        const auto* regEntry = matchNotifyRegistry(registry, job.item.name);
        const Text targetStem = regEntry ? regEntry->exeStemLower : Text{};

        const auto snapshotVisibleAppWindows = [&]() {
            std::unordered_set<HWND> vis;
            struct Ctx {
                std::unordered_set<HWND>* out;
                HWND dockHwnd;
                HWND panelHwnd;
            } ctx{&vis, job.notifyHwnd, job.panelHwnd};
            EnumWindows([](HWND w, LPARAM lp) -> BOOL {
                auto* c = reinterpret_cast<Ctx*>(lp);
                if (!IsWindowVisible(w)) return TRUE;
                wchar_t cls[96]{};
                DWORD pid = 0;
                if (isExcludedSystemWindow(w, c->dockHwnd, c->panelHwnd, cls, pid)) return TRUE;
                c->out->insert(w);
                return TRUE;
            }, reinterpret_cast<LPARAM>(&ctx));
            return vis;
        };

        const auto bringWindowOnScreen = [](HWND w) {
            if (!w || !IsWindow(w)) return;
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid) AllowSetForegroundWindow(pid);
            AllowSetForegroundWindow(ASFW_ANY);
            if (IsIconic(w)) ShowWindowAsync(w, SW_RESTORE);
            else if (!IsWindowVisible(w)) ShowWindowAsync(w, SW_SHOW);
            RECT rc{};
            if (GetWindowRect(w, &rc) && !isOnAnyMonitor(rc)) {
                MONITORINFO mi{sizeof(mi)};
                const HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
                if (mon && GetMonitorInfoW(mon, &mi)) {
                    const int ww = std::max(160, static_cast<int>(rc.right - rc.left));
                    const int hh = std::max(120, static_cast<int>(rc.bottom - rc.top));
                    const int x = mi.rcWork.left + std::max(0, static_cast<int>(mi.rcWork.right - mi.rcWork.left - ww) / 2);
                    const int y = mi.rcWork.top + std::max(0, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top - hh) / 2);
                    SetWindowPos(w, HWND_TOP, x, y, 0, 0, SWP_ASYNCWINDOWPOS | SWP_NOSIZE | SWP_SHOWWINDOW);
                }
            }
            SetForegroundWindow(w);
        };

        const auto preVisible = snapshotVisibleAppWindows();
        const HWND preFg = GetForegroundWindow();

        const auto detectOpenedWindow = [&](int maxMs) -> HWND {
            const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG>(maxMs);
            while (!jobCancelled(seq)) {
                if (const HWND fg = GetForegroundWindow(); fg && fg != preFg && IsWindowVisible(fg)) {
                    wchar_t cls[96]{};
                    DWORD pid = 0;
                    if (!isExcludedSystemWindow(fg, job.notifyHwnd, job.panelHwnd, cls, pid)) {
                        bringWindowOnScreen(fg);
                        return fg;
                    }
                }
                struct FindNew {
                    const std::unordered_set<HWND>* pre;
                    const Text* stem;
                    HWND dockHwnd;
                    HWND panelHwnd;
                    HWND found{};
                } search{&preVisible, &targetStem, job.notifyHwnd, job.panelHwnd, nullptr};
                EnumWindows([](HWND w, LPARAM lp) -> BOOL {
                    auto* s = reinterpret_cast<FindNew*>(lp);
                    if (!IsWindowVisible(w) || s->pre->contains(w)) return TRUE;
                    wchar_t cls[96]{};
                    DWORD pid = 0;
                    if (isExcludedSystemWindow(w, s->dockHwnd, s->panelHwnd, cls, pid)) return TRUE;
                    RECT rc{};
                    if (!GetWindowRect(w, &rc) || (rc.right - rc.left) < 40 || (rc.bottom - rc.top) < 30) return TRUE;
                    if (!s->stem->empty() && stemMatchesExpected(cachedProcessStemLower(pid), *s->stem)) {
                        s->found = w;
                        return FALSE;
                    }
                    if (!s->found && isAppMainWindow(w, cls)) s->found = w;
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&search));
                if (search.found) {
                    bringWindowOnScreen(search.found);
                    return search.found;
                }
                if (GetTickCount64() >= deadline) break;
                waitInterruptible(20, seq);
            }
            return nullptr;
        };

        const auto postTrayDoubleClick = [&](HWND host, const RECT& rect) -> bool {
            if (!host || IsRectEmpty(&rect) || !IsWindowVisible(host)) return false;
            POINT pt{(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2};
            RECT hostRect{};
            if (!GetWindowRect(host, &hostRect) || !PtInRect(&hostRect, pt)) return false;
            HWND receiver = trayInputWindow(host);
            RECT br{};
            if (!GetWindowRect(receiver, &br) || !PtInRect(&br, pt)) receiver = host;
            if (!ScreenToClient(receiver, &pt)) return false;
            const LPARAM packed = MAKELPARAM(pt.x, pt.y);
            PostMessageW(receiver, WM_LBUTTONDOWN, MK_LBUTTON, packed);
            PostMessageW(receiver, WM_LBUTTONUP, 0, packed);
            PostMessageW(receiver, WM_LBUTTONDBLCLK, MK_LBUTTON, packed);
            PostMessageW(receiver, WM_LBUTTONUP, 0, packed);
            return true;
        };

        HWND openedWnd = nullptr;
        if (taskbar && uia) {
            setTrayGuardMode(explorerPid, false, true);
            bool revealed = false;
            HWND overflow = nullptr;
            HWND hostWnd = nullptr;
            std::optional<OverflowButton> target;
            if (job.item.onTaskbar) {
                revealTrayTaskbar(taskbar, seq, revealed);
                auto promoted = collectPromotedTaskbarButtonsWithUia(uia, taskbar);
                if (const auto* match = matchOverflowButton(promoted, job.item, registry)) {
                    target = *match;
                    hostWnd = taskbar;
                }
            }
            if (!target && !jobCancelled(seq)) {
                overflow = ensureOverflowOpen(uia, taskbar, cachedChevron, cachedTaskbar, ovReadyEv, seq, revealed);
                if (overflow) {
                    target = locateOverflowTarget(uia, overflow, job.item, registry, seq);
                    hostWnd = overflow;
                }
            }
            if (target && !jobCancelled(seq)) {
                AllowSetForegroundWindow(ASFW_ANY);
                res.ok = tryInvoke(target->element.Get());
                if (res.ok) openedWnd = detectOpenedWindow(150);
                // Many tray apps (Kaspersky, Steam, Discord, etc.) only open their main window
                // on double-click rather than single-click.
                if (!openedWnd && hostWnd && !jobCancelled(seq)) {
                    RECT liveBounds = target->rect;
                    target->element->get_CurrentBoundingRectangle(&liveBounds);
                    if (postTrayDoubleClick(hostWnd, liveBounds)) {
                        res.ok = true;
                        openedWnd = detectOpenedWindow(160);
                    }
                }
            }
            if (overflow) dismissOverflowWindow(overflow, nullptr, uia, taskbar, true, cachedChevron.Get());
            gGuardHideTaskbar.store(false, std::memory_order_relaxed);
            setTrayGuardMode(0, false, false);
        }

        // Universal fallback: if tray click did not surface a window, restore an existing app window
        // or re-launch the verified executable (single-instance apps surface their main window).
        if (!openedWnd && !jobCancelled(seq) && !targetStem.empty()) {
            struct FindExisting {
                const Text* stem;
                HWND dockHwnd;
                HWND panelHwnd;
                HWND best{};
            } existing{&targetStem, job.notifyHwnd, job.panelHwnd, nullptr};
            EnumWindows([](HWND w, LPARAM lp) -> BOOL {
                auto* e = reinterpret_cast<FindExisting*>(lp);
                wchar_t cls[96]{};
                DWORD pid = 0;
                if (isExcludedSystemWindow(w, e->dockHwnd, e->panelHwnd, cls, pid)) return TRUE;
                if (!stemMatchesExpected(cachedProcessStemLower(pid), *e->stem)) return TRUE;
                if (!isAppMainWindow(w, cls)) return TRUE;
                if (IsWindowVisible(w) || IsIconic(w)) {
                    e->best = w;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&existing));
            if (existing.best) {
                bringWindowOnScreen(existing.best);
                openedWnd = existing.best;
                res.ok = true;
            }
        }
        if (!openedWnd && !jobCancelled(seq) && regEntry && regEntry->exeExists && !regEntry->exePath.empty()) {
            AllowSetForegroundWindow(ASFW_ANY);
            SHELLEXECUTEINFOW sei{sizeof(sei)};
            sei.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
            sei.lpVerb = L"open";
            sei.lpFile = regEntry->exePath.c_str();
            sei.nShow = SW_SHOWNORMAL;
            if (ShellExecuteExW(&sei)) res.ok = true;
        }
        publishTrayResult(job, seq, std::move(res));
        return;
    }

    // RightClickMenu / ExecuteMenu
    const bool isExecute = (job.kind == TrayJobKind::ExecuteMenu);
    if (isExecute && job.lastPopupHwnd) clearDeferredUncloakFor(job.lastPopupHwnd);

    PopupDetectContext ctx{};
    ctx.dockHwnd = job.notifyHwnd;
    ctx.panelHwnd = job.panelHwnd;
    ctx.lastPopupHwnd = job.lastPopupHwnd;
    ctx.actionPoint = job.clickPt;
    ctx.nativeClick = job.clickPt;
    ctx.executeMode = isExecute;
    if (const auto* entry = matchNotifyRegistry(registry, job.item.name)) ctx.expectedStem = entry->exeStemLower;

    bool revealed = false;
    HWND overflow = nullptr;
    HWND hostWnd = nullptr;
    std::optional<OverflowButton> target;

    const auto runPopupCaptureOrExecute = [&]() -> bool {
        const auto deadline = GetTickCount64() + 420;
        int readAttempts = 0;
        HWND lastRead = nullptr;
        for (int tries = 0; GetTickCount64() < deadline && !jobCancelled(seq); ++tries) {
            if (overflow && IsWindow(overflow)) moveOverflowOffscreen(overflow);
            adoptGuardDetectedMenu(ctx);
            fastScanAndCloakPopups(ctx, (tries % 2) == 0);
            if (ctx.capturedMenuHwnd && !IsWindowVisible(ctx.capturedMenuHwnd)) {
                ctx.capturedMenuHwnd = nullptr;
            }
            if (ctx.capturedMenuHwnd && IsWindowVisible(ctx.capturedMenuHwnd)) {
                ctx.sawPopup = true;
                if (lastRead != ctx.capturedMenuHwnd) {
                    lastRead = ctx.capturedMenuHwnd;
                    readAttempts = 0;
                }
                if (!isExecute) {
                    if (++readAttempts > 3) return false;
                    auto items = extractPopupMenuItems(uia, ctx.capturedMenuHwnd);
                    if (!items.empty()) {
                        res.lastPopupHwnd = ctx.capturedMenuHwnd;
                        res.menuItems = std::move(items);
                        res.ok = true;
                        return true;
                    }
                    if (!isWin32MenuClass(ctx.capturedMenuHwnd) && readAttempts == 2) {
                        const HWND emptyCand = ctx.capturedMenuHwnd;
                        ctx.ignoredPopups.push_back(emptyCand);
                        {
                            std::lock_guard lock(gGuardFilterMutex);
                            gGuardIgnored.insert(emptyCand);
                        }
                        if (HWND alt = findTriggeredTrayPopup(ctx)) {
                            uncloakMenuWindow(emptyCand, false, false);
                            ctx.capturedMenuHwnd = alt;
                            cloakMenuWindow(alt, true);
                        } else {
                            ctx.ignoredPopups.pop_back();
                            std::lock_guard lock(gGuardFilterMutex);
                            gGuardIgnored.erase(emptyCand);
                        }
                    }
                } else {
                    // Disarm popup guard BEFORE invoking the menu item so any real application
                    // window opened by "Open" / "Show" / "Settings" is never intercepted or cloaked!
                    gGuardPopupActive.store(false, std::memory_order_release);
                    if (invokePopupMenuItem(uia, ctx.capturedMenuHwnd, job.execItem, job.rootMenuItems)) {
                        res.ok = true;
                        res.executed = true;
                        return true;
                    }
                    return false;
                }
            }
            waitInterruptible(ctx.sawPopup ? 24 : 12, seq, popReadyEv);
        }
        return false;
    };

    if (job.item.targetHwnd && IsWindow(job.item.targetHwnd)) {
        GetWindowThreadProcessId(job.item.targetHwnd, &ctx.ownerPid);
        snapshotPreWindows(ctx);
        setTrayGuardMode(0, true, true);
        AllowSetForegroundWindow(ctx.ownerPid);
        if (popReadyEv) ResetEvent(popReadyEv);
        if (!jobCancelled(seq) &&
            PostMessageW(job.item.targetHwnd, job.item.callbackMsg, job.item.uid, WM_RBUTTONUP) &&
            !runPopupCaptureOrExecute() && !ctx.sawPopup && !jobCancelled(seq)) {
            PostMessageW(job.item.targetHwnd, job.item.callbackMsg,
                MAKEWPARAM(job.clickPt.x, job.clickPt.y), MAKELPARAM(WM_CONTEXTMENU, job.item.uid));
            runPopupCaptureOrExecute();
        }
    } else if (taskbar && uia) {
        setTrayGuardMode(explorerPid, false, true);
        if (job.item.onTaskbar && !jobCancelled(seq)) {
            revealTrayTaskbar(taskbar, seq, revealed);
            const auto promoted = collectPromotedTaskbarButtonsWithUia(uia, taskbar);
            if (const auto* match = matchOverflowButton(promoted, job.item, registry)) {
                target = *match;
                hostWnd = taskbar;
            }
        }
        if (!target && !jobCancelled(seq)) {
            overflow = ensureOverflowOpen(uia, taskbar, cachedChevron, cachedTaskbar, ovReadyEv, seq, revealed);
            if (overflow) {
                target = locateOverflowTarget(uia, overflow, job.item, registry, seq);
                hostWnd = overflow;
            }
        }
        if (target && hostWnd && !jobCancelled(seq)) {
            snapshotPreWindows(ctx);
            setTrayGuardMode(explorerPid, true, true);
            if (popReadyEv) ResetEvent(popReadyEv);
            const auto postTargetMenu = [&](bool contextMessage) {
                if (jobCancelled(seq)) return false;
                RECT bounds = target->rect;
                target->element->get_CurrentBoundingRectangle(&bounds);
                ctx.nativeClick = {(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
                return !jobCancelled(seq) && postTrayContextClick(hostWnd, bounds, contextMessage);
            };
            if (postFocusedTrayMenuKey(hostWnd, target->element.Get(), seq, popReadyEv))
                runPopupCaptureOrExecute();
            if (!ctx.sawPopup && postTargetMenu(false))
                runPopupCaptureOrExecute();
            if (!ctx.sawPopup && postTargetMenu(true))
                runPopupCaptureOrExecute();
        }
    }

    // Synchronously unhook guardPopupProc BEFORE draining gCloakedMenus so the guard thread
    // can never race and cloak a window after moveCloakedMenusToDeferred() has already run.
    setTrayGuardMode(explorerPid, false, true);
    // Clean up the menu before opening or focusing any other window.
    if (isExecute && res.executed) {
        moveCloakedMenusToDeferred(true);
    } else {
        if (ctx.capturedMenuHwnd && IsWindowVisible(ctx.capturedMenuHwnd)) {
            dismissPopupMenu(ctx.capturedMenuHwnd, false);
        }
        moveCloakedMenusToDeferred(false);
    }

    if (overflow && !hasPendingFollowupJob()) {
        dismissOverflowWindow(overflow, (isExecute && res.executed) ? nullptr : job.panelHwnd,
            uia, taskbar, isExecute && res.executed, cachedChevron.Get());
    } else if (HWND lingering = findVisibleOverflow(); lingering && !hasPendingFollowupJob()) {
        dismissOverflowWindow(lingering, (isExecute && res.executed) ? nullptr : job.panelHwnd,
            uia, taskbar, isExecute && res.executed, cachedChevron.Get());
    }

    gGuardHideTaskbar.store(false, std::memory_order_relaxed);
    if (!hasPendingFollowupJob()) setTrayGuardMode(0, false, false);

    if (!isExecute && !res.ok && !jobCancelled(seq)) {
        res.menuItems = buildFallbackTrayMenu(job.item.name);
        TrayMenuItem windowsItem{};
        windowsItem.label = L"Windows menüsünü aç";
        windowsItem.showWindowsTray = true;
        res.menuItems.push_back(std::move(windowsItem));
    }
    publishTrayResult(job, seq, std::move(res));
}

void ensureTrayWorkerStarted() {
    std::lock_guard lock(gWorkerMutex);
    if (gWorkerShutdown.load(std::memory_order_acquire) || gWorkerThread.joinable()) return;
    if (!gCancelEvent) gCancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    gWorkerThread = std::thread([] {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool canCancelCalls = SUCCEEDED(comHr) && SUCCEEDED(CoEnableCallCancellation(nullptr));
        ComPtr<IUIAutomation> uia = createUiaClient();
        ComPtr<IUIAutomationElement> cachedChevron;
        HWND cachedTaskbar = nullptr;
        HANDLE ovReadyEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE popReadyEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        {
            std::lock_guard lk(gOverflowEventMutex);
            gOverflowReadyEvent = ovReadyEv;
            gPopupReadyEvent = popReadyEv;
        }

        for (;;) {
            TrayJob job{};
            uint64_t seq = 0;
            {
                std::unique_lock lk(gWorkerMutex);
                gWorkerCv.wait(lk, [] {
                    return gWorkerShutdown.load(std::memory_order_acquire) || gPendingJob.has_value();
                });
                if (gWorkerShutdown.load(std::memory_order_acquire)) break;
                job = std::move(*gPendingJob);
                gPendingJob.reset();
                seq = gActiveJobSeq.load(std::memory_order_acquire);
                if (gCancelEvent) ResetEvent(gCancelEvent);
            }
            try {
                executeTrayWorkerJob(job, seq, uia.Get(), cachedChevron, cachedTaskbar, ovReadyEv, popReadyEv);
            } catch (...) {
                setTrayGuardMode(0, false, true);
                moveCloakedMenusToDeferred(false);
                gGuardHideTaskbar.store(false, std::memory_order_relaxed);
                TrayWorkerResult failed{};
                failed.kind = job.kind;
                failed.generation = job.generation;
                failed.iconIndex = job.iconIndex;
                publishTrayResult(job, seq, std::move(failed));
            }
        }

        {
            std::lock_guard lk(gOverflowEventMutex);
            if (gOverflowReadyEvent == ovReadyEv) gOverflowReadyEvent = nullptr;
            if (gPopupReadyEvent == popReadyEv) gPopupReadyEvent = nullptr;
        }
        if (ovReadyEv) CloseHandle(ovReadyEv);
        if (popReadyEv) CloseHandle(popReadyEv);
        cachedChevron.Reset();
        uia.Reset();
        if (canCancelCalls) CoDisableCallCancellation(nullptr);
        if (SUCCEEDED(comHr)) CoUninitialize();
    });
}

void enqueueTrayWorkerJob(TrayJob job) {
    try {
        ensureTrayWorkerStarted();
    } catch (const std::system_error&) {
        TrayWorkerResult failed{};
        failed.kind = job.kind;
        failed.generation = job.generation;
        failed.iconIndex = job.iconIndex;
        publishTrayResult(job, gActiveJobSeq.load(), std::move(failed));
        return;
    }
    {
        std::lock_guard lock(gWorkerMutex);
        if (gWorkerShutdown.load(std::memory_order_acquire)) return;
        gActiveJobSeq.fetch_add(1, std::memory_order_acq_rel);
        gPendingJob = std::move(job);
        if (gCancelEvent) SetEvent(gCancelEvent);
    }
    gWorkerCv.notify_one();
}

void cancelTrayWorkerJobs(HWND notifyHwnd, HWND panelHwnd, bool enqueueDismiss) {
    std::lock_guard lock(gWorkerMutex);
    gActiveJobSeq.fetch_add(1, std::memory_order_acq_rel);
    if (enqueueDismiss && gWorkerThread.joinable()) {
        TrayJob dismiss{};
        dismiss.kind = TrayJobKind::DismissCleanup;
        dismiss.notifyHwnd = notifyHwnd;
        dismiss.panelHwnd = panelHwnd;
        gPendingJob = std::move(dismiss);
    } else {
        gPendingJob.reset();
    }
    if (gCancelEvent) SetEvent(gCancelEvent);
    gWorkerCv.notify_one();
}

void shutdownTrayWorker() {
    {
        std::lock_guard lock(gWorkerMutex);
        gWorkerShutdown.store(true, std::memory_order_release);
        gActiveJobSeq.fetch_add(1, std::memory_order_acq_rel);
        gPendingJob.reset();
        if (gCancelEvent) SetEvent(gCancelEvent);
    }
    gWorkerCv.notify_one();
    if (gWorkerThread.joinable()) {
        CoCancelCall(GetThreadId(gWorkerThread.native_handle()), 0);
        gWorkerThread.join();
    }
    if (gCancelEvent) { CloseHandle(gCancelEvent); gCancelEvent = nullptr; }
    {
        std::lock_guard lock(gResultMutex);
        gWorkerResult.reset();
    }
}
}

const std::vector<TrayMenuItem>& Dock::currentTrayMenu() const {
    const auto* list = &trayMenuItems;
    for (const auto index : trayMenuPath) {
        if (index >= list->size() || (*list)[index].children.empty()) break;
        list = &(*list)[index].children;
    }
    return *list;
}

Text Dock::trayMenuTitle() const {
    if (trayMenuIconIndex < 0 || trayMenuIconIndex >= static_cast<int>(trayIcons.size())) return {};
    Text title = trayIcons[trayMenuIconIndex].name;
    const auto* list = &trayMenuItems;
    for (const auto index : trayMenuPath) {
        if (index >= list->size() || (*list)[index].children.empty()) break;
        const auto& item = (*list)[index];
        title = item.label;
        list = &item.children;
    }
    return title;
}

float Dock::trayMenuSheetWidth() const {
    size_t maxChars = trayMenuTitle().size() + 4;
    for (const auto& item : currentTrayMenu()) {
        if (item.separator) continue;
        const size_t extraCols = (item.checked ? 3u : 0u) + (!item.children.empty() ? 3u : 0u);
        maxChars = std::max(maxChars, item.label.size() + extraCols);
    }
    const float estimated = 72.f + static_cast<float>(maxChars) * 7.2f;
    return std::clamp(estimated, 276.f, 360.f);
}

bool Dock::isTrayShellWindow(HWND w) const {
    if (!w) return false;
    if (isOverflowWindow(w)) return true;
    wchar_t cls[64]{};
    if (GetClassNameW(w, cls, ARRAYSIZE(cls)) > 0) {
        return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
    }
    return false;
}

void Dock::pollDeferredTrayUncloak() {
    // Non-blocking: NEVER Sleep on the UI thread!
    const ULONGLONG nowWatch = GetTickCount64();
    const bool watchingOverflow = nowWatch < gOverflowWatchUntil.load(std::memory_order_relaxed);
    if (watchingOverflow && !nativeBarRevealed && !trayBusy() && !trayCaptureInFlight) {
        if (HWND lingeringOv = findVisibleOverflow()) {
            moveOverflowOffscreen(lingeringOv);
            PostMessageW(lingeringOv, WM_ACTIVATE, WA_INACTIVE, 0);
        }
    }

    std::vector<CloakedMenuRecord> toRestore;
    bool anyLeft = false;
    {
        std::lock_guard lock(gCloakMutex);
        const ULONGLONG nowTick = GetTickCount64();
        // Safety net: if no tray job is active, never let any window remain stranded in gCloakedMenus.
        if (!trayBusy() && !trayCaptureInFlight && !gCloakedMenus.empty()) {
            for (auto it = gCloakedMenus.begin(); it != gCloakedMenus.end();) {
                if (!it->hwnd || !IsWindow(it->hwnd)) {
                    it = gCloakedMenus.erase(it);
                    continue;
                }
                if (nowTick - it->cloakedAt > 400ULL) {
                    toRestore.push_back(*it);
                    it = gCloakedMenus.erase(it);
                    continue;
                }
                ++it;
            }
        }
        if (gDeferredUncloakMenus.empty() && gCloakedMenus.empty()) {
            anyLeft = false;
        } else {
        for (auto it = gDeferredUncloakMenus.begin(); it != gDeferredUncloakMenus.end();) {
            HWND w = it->hwnd;
            if (!w || !IsWindow(w)) {
                it = gDeferredUncloakMenus.erase(it);
                continue;
            }
            if (!IsWindowVisible(w)) {
                toRestore.push_back(*it);
                it = gDeferredUncloakMenus.erase(it);
                continue;
            }
            if (it->executed) {
                if (nowTick - it->dismissStartedAt > 1800ULL) {
                    toRestore.push_back(*it);
                    it = gDeferredUncloakMenus.erase(it);
                    continue;
                }
            } else {
                if (nowTick - it->dismissStartedAt > 100ULL && it->dismissRetries < 4) {
                    ++it->dismissRetries;
                    it->dismissStartedAt = nowTick;
                    if (isWin32MenuClass(w)) {
                        PostMessageW(w, 0x01E6 /*MN_CANCELMENUS*/, 0, 0);
                    } else {
                        PostMessageW(w, WM_CANCELMODE, 0, 0);
                    }
                    PostMessageW(w, WM_KEYDOWN, VK_ESCAPE, 0);
                    PostMessageW(w, WM_KEYUP, VK_ESCAPE, 0);
                } else if (it->dismissRetries >= 4 && nowTick - it->dismissStartedAt > 2000ULL) {
                    toRestore.push_back(*it);
                    it = gDeferredUncloakMenus.erase(it);
                    continue;
                }
            }
            ++it;
        }
        anyLeft = !gDeferredUncloakMenus.empty() || !gCloakedMenus.empty();
        }
    }
    for (const auto& rec : toRestore) applyRestoreCloakedRecord(rec);
    if (!anyLeft && !watchingOverflow) KillTimer(hwnd, TrayUncloakTick);
}

void Dock::stopTraySync(bool forceRestore, bool preserveExecutedPopup) {
    KillTimer(hwnd, TraySyncTick);
    const bool hadActiveWork = trayBusy() || trayCaptureInFlight;
    ++trayCaptureGen;
    ++trayActionGen;
    trayCaptureInFlight = false;
    trayCaptureGraceUntil = 0;
    trayAction = TrayAction::None;
    trayPendingMenuIndex = -1;

    if (forceRestore) {
        shutdownTrayWorker();
        shutdownTrayGuard();
        KillTimer(hwnd, TrayUncloakTick);
        std::vector<CloakedMenuRecord> allRecs;
        {
            std::lock_guard lock(gCloakMutex);
            for (const auto& r : gCloakedMenus) allRecs.push_back(r);
            gCloakedMenus.clear();
            for (const auto& r : gDeferredUncloakMenus) allRecs.push_back(r);
            gDeferredUncloakMenus.clear();
        }
        for (const auto& rec : allRecs) applyRestoreCloakedRecord(rec);
    } else if (hadActiveWork) {
        // Non-blocking cancel: signal TrayWorker to abort & cleanly dismiss overflow in background!
        cancelTrayWorkerJobs(hwnd, (!preserveExecutedPopup && panel && !sheetClosing) ? panel : nullptr, !preserveExecutedPopup);
        gOverflowWatchUntil.store(GetTickCount64() + 300ULL, std::memory_order_relaxed);
    }

    bool needDeferredTimer = false;
    {
        std::lock_guard lock(gCloakMutex);
        needDeferredTimer = !gDeferredUncloakMenus.empty() || !gCloakedMenus.empty();
    }
    if (!forceRestore && (needDeferredTimer || hadActiveWork || findVisibleOverflow()) && hwnd) {
        SetTimer(hwnd, TrayUncloakTick, 25, nullptr);
    }

    if (panel && !sheetClosing) {
        const LONG_PTR ex = GetWindowLongPtrW(panel, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) SetWindowLongPtrW(panel, GWL_EXSTYLE, ex & ~WS_EX_TRANSPARENT);
        if (!IsWindowVisible(panel)) ShowWindow(panel, SW_SHOW);
    }
}

void Dock::showSystemTray(float x) {
    if (nativeTrayOpen || nativeFlyout == NativeFlyout::Tray) {
        KillTimer(hwnd, 8);
        nativeTrayOpen = false;
        nativeFlyout = NativeFlyout::None;
        nativeBarRevealed = false;
        ++trayActionGen;
        cancelTrayWorkerJobs(hwnd, nullptr, true);
        shellTaskbar.hide();
    }
    if (panel && page == SystemTray && !sheetClosing) {
        close();
        return;
    }
    trayMenuIconIndex = -1;
    trayPendingMenuIndex = -1;
    trayMenuPath.clear();
    trayMenuLoading = false;
    trayMenuItems.clear();
    trayLastPopupHwnd = nullptr;
    trayLoading = trayIcons.empty();
    trayCaptureGraceUntil = GetTickCount64() + 320ULL;
    open(SystemTray, x);
    refreshSystemTray(false);
}

void Dock::refreshSystemTray(bool forceReload) {
    if (trayCaptureInFlight && (!forceReload || trayCaptureForce)) return;
    const bool wasShowingMenu = trayMenuIconIndex >= 0;
    if (trayBusy()) stopTraySync();
    trayMenuIconIndex = -1;
    trayPendingMenuIndex = -1;
    trayMenuPath.clear();
    trayMenuLoading = false;
    trayMenuItems.clear();
    trayLastPopupHwnd = nullptr;
    listOffset = 0;
    trayLoading = trayIcons.empty();
    if (forceReload && panel && page == SystemTray) {
        if (wasShowingMenu) positionSheet();
        else paintSheet();
    }

    if (!FindWindowW(L"Shell_TrayWnd", nullptr) && !FindWindowW(L"NotifyIconOverflowWindow", nullptr)) {
        trayLoading = false;
        trayCaptureInFlight = false;
    trayCaptureGraceUntil = 0;
        if (panel && page == SystemTray) paintSheet();
        return;
    }

    trayCaptureInFlight = true;
    trayCaptureForce = forceReload;
    TrayJob job{};
    job.kind = TrayJobKind::Capture;
    job.generation = ++trayCaptureGen;
    job.notifyHwnd = hwnd;
    job.panelHwnd = panel;
    job.vetraIcon = appIcon;
    job.forceReload = forceReload;
    enqueueTrayWorkerJob(std::move(job));
}

void Dock::pollTrayWorker() {
    std::optional<TrayWorkerResult> result;
    {
        std::lock_guard lock(gResultMutex);
        result.swap(gWorkerResult);
    }
    if (result) {
        const auto apply = [&] {
            auto& res = *result;
            if (res.kind == TrayJobKind::Capture) {
                if (res.generation != trayCaptureGen) return;
                if (res.finalizeOnly) {
                    trayCaptureInFlight = false;
                    trayCaptureGraceUntil = GetTickCount64() + 260ULL;
                    if (panel && page == SystemTray && !sheetClosing && trayMenuIconIndex < 0 && trayPendingMenuIndex < 0) {
                        const HWND fg = GetForegroundWindow();
                        if (fg != panel) SetForegroundWindow(panel);
                    }
                    return;
                }
                if (!res.dismissPending) {
                    trayCaptureInFlight = false;
                    trayCaptureGraceUntil = GetTickCount64() + 220ULL;
                }
                if (res.ok) {
                    const auto oldGrid = trayGridLayout();
                    const bool wasEmpty = trayIcons.empty();
                    bool listChanged = res.items.size() != trayIcons.size();
                    if (!listChanged) {
                        for (size_t i = 0; i < res.items.size(); ++i) {
                            if (res.items[i].name != trayIcons[i].name ||
                                res.items[i].onTaskbar != trayIcons[i].onTaskbar ||
                                res.items[i].identity != trayIcons[i].identity ||
                                res.items[i].icon != trayIcons[i].icon) {
                                listChanged = true;
                                break;
                            }
                        }
                    }
                    trayIcons = std::move(res.items);
                    const auto newGrid = trayGridLayout();
                    const bool dimsChanged = wasEmpty || oldGrid.cols != newGrid.cols || oldGrid.visibleRows != newGrid.visibleRows;
                    trayLoading = false;
                    if (panel && page == SystemTray && !sheetClosing && trayMenuIconIndex < 0 && trayPendingMenuIndex < 0) {
                        const bool prevOpening = openingSheet;
                        openingSheet = true;
                        if (dimsChanged) {
                            triggerSheetContentAnim(0.f, 5.f);
                            positionSheet();
                        } else if (listChanged) {
                            paintSheet();
                        }
                        if (!res.dismissPending) {
                            const HWND fg = GetForegroundWindow();
                            if (!fg || isTrayShellWindow(fg)) SetForegroundWindow(panel);
                        }
                        openingSheet = prevOpening;
                    }
                } else {
                    trayLoading = false;
                    if (panel && page == SystemTray && !sheetClosing && trayMenuIconIndex < 0 && trayPendingMenuIndex < 0)
                        paintSheet();
                }
                return;
            }

            if (res.generation != trayActionGen) return;
            if (res.kind == TrayJobKind::ShowWindowsTray) {
                if (!res.ok && nativeTrayOpen) {
                    nativeFlyoutTries = 0;
                    updateNativeFlyout();
                }
                return;
            }
            KillTimer(hwnd, TraySyncTick);

            if (res.kind == TrayJobKind::LeftClick) {
                trayAction = TrayAction::None;
                return;
            }

            if (res.kind == TrayJobKind::RightClickMenu) {
                trayLastPopupHwnd = res.lastPopupHwnd;
                trayMenuItems = std::move(res.menuItems);
                trayPendingMenuIndex = res.iconIndex;
                finishTrayMenu(false);
                return;
            }

            if (res.kind == TrayJobKind::ExecuteMenu) {
                finishTrayMenu(res.executed);
                return;
            }
        };
        apply();
    }

    bool needDeferredTimer = false;
    {
        std::lock_guard lock(gCloakMutex);
        needDeferredTimer = !gDeferredUncloakMenus.empty() || !gCloakedMenus.empty();
    }
    if (needDeferredTimer && hwnd) SetTimer(hwnd, TrayUncloakTick, 25, nullptr);
}

void Dock::prewarmTrayCaches() {
    if (trayWarmupDone) return;
    trayWarmupDone = true;
    const auto stop = extra.proStop;
    const HICON vetraIcon = appIcon;

    postBgTask([stop, vetraIcon]() {
        ScopedBackgroundPriority bgPriority;
        if (stop && stop->load()) return;
        // Pre-start both TrayWorker and TrayGuard on this background pool thread so even the first
        // hidden-tray click never calls CreateThread() or waits for COM/UIA init on the UI thread.
        ensureTrayWorkerStarted();
        ensureTrayGuardStarted();

        const auto regEntries = cachedNotifyIconRegistry();
        if ((stop && stop->load()) || regEntries.empty()) return;

        // Collect stems of currently running processes so we pre-extract ONLY active tray apps' HD icons
        // (zero wasted disk I/O for uninstalled/inactive apps, 100% RAM cache hits on first ^ click!).
        std::unordered_set<Text> runningStems;
        if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{sizeof(pe)};
            if (Process32FirstW(snap, &pe)) {
                do {
                    runningStems.insert(fileStemLower(pe.szExeFile));
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
        if (stop && stop->load()) return;

        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (vetraIcon) resolveTrayIcon(L"Vetra", vetraIcon, nullptr);
        std::unordered_set<Text> warmedKeys;
        for (const auto& entry : regEntries) {
            if (stop && stop->load()) break;
            if (!entry.exeExists || entry.exeStemLower.empty()) continue;
            if (!runningStems.contains(entry.exeStemLower)) continue;
            if (isDynamicStatusTrayIcon(entry.tip, &entry)) continue;
            if (!warmedKeys.insert(entry.subKey + L"|" + entry.exePath).second) continue;
            resolveTrayIcon(entry.tip.empty() ? entry.exeStemLower : entry.tip, vetraIcon, &entry);
        }
        if (SUCCEEDED(comHr)) CoUninitialize();
    }, true);
}

void Dock::activateTrayIcon(int index, bool rightClick, POINT screenPt) {
    if (index < 0 || index >= static_cast<int>(trayIcons.size())) return;
    const TrayItem item = trayIcons[index];

    if (item.name == L"Vetra") {
        open(rightClick ? ContextMenu : Studio);
        return;
    }

    if (!rightClick && item.targetHwnd && IsWindow(item.targetHwnd)) {
        close();
        PostMessageW(item.targetHwnd, item.callbackMsg, item.uid, WM_LBUTTONDOWN);
        PostMessageW(item.targetHwnd, item.callbackMsg, item.uid, WM_LBUTTONUP);
        PostMessageW(item.targetHwnd, item.callbackMsg, item.uid, NIN_SELECT);
        return;
    }

    startTrayIconAction(index, rightClick ? TrayAction::RightClickMenu : TrayAction::LeftClick, screenPt);
}

void Dock::startTrayIconAction(int index, TrayAction action, POINT screenPt) {
    if (index < 0 || index >= static_cast<int>(trayIcons.size())) return;
    const TrayItem item = trayIcons[index];

    KillTimer(hwnd, TraySyncTick);
    trayCaptureInFlight = false;
    trayCaptureGraceUntil = 0;
    ++trayCaptureGen;

    POINT clickPt = screenPt;
    if (clickPt.x == 0 && clickPt.y == 0) GetCursorPos(&clickPt);

    trayAction = action;
    trayActionPoint = clickPt;

    if (action == TrayAction::RightClickMenu) {
        trayPendingMenuIndex = index;
        trayMenuPath.clear();
        trayMenuLoading = false;
        trayMenuItems.clear();
        trayLastPopupHwnd = nullptr;
        listOffset = 0;
        if (panel && page == SystemTray) paintSheet();
        // Lightweight timer ONLY to reveal "Menü yükleniyor…" if worker takes >220ms.
        SetTimer(hwnd, TraySyncTick, 220, nullptr);
    } else if (action == TrayAction::LeftClick) {
        close();
    } else if (action == TrayAction::ExecuteMenu && panel && !sheetClosing) {
        const LONG_PTR pex = GetWindowLongPtrW(panel, GWL_EXSTYLE);
        SetWindowLongPtrW(panel, GWL_EXSTYLE, pex | WS_EX_TRANSPARENT);
    }

    TrayJob job{};
    job.kind = action == TrayAction::LeftClick ? TrayJobKind::LeftClick
        : action == TrayAction::RightClickMenu ? TrayJobKind::RightClickMenu
        : TrayJobKind::ExecuteMenu;
    job.generation = ++trayActionGen;
    job.notifyHwnd = hwnd;
    job.panelHwnd = panel;
    job.iconIndex = index;
    job.item = item;
    job.clickPt = clickPt;
    job.lastPopupHwnd = trayLastPopupHwnd;
    if (action == TrayAction::ExecuteMenu) {
        job.execItem = trayPendingExec;
        job.rootMenuItems = trayMenuItems;
    }
    enqueueTrayWorkerJob(std::move(job));
}

void Dock::executeTrayMenuItem(const TrayMenuItem& item) {
    if (item.disabled || trayBusy() || trayMenuIconIndex < 0 || trayMenuIconIndex >= static_cast<int>(trayIcons.size())) return;
    if (item.showWindowsTray) {
        showWindowsTrayMenu(trayIcons[trayMenuIconIndex]);
        return;
    }
    if (!item.launchTarget.empty()) {
        auto target = item.launchTarget;
        close();
        launch(target);
        return;
    }
    if (item.rawMenuIndex < 0 && item.cmdId == 9001) {
        const int idx = trayMenuIconIndex;
        trayMenuIconIndex = -1;
        trayMenuPath.clear();
        trayMenuItems.clear();
        constexpr const wchar_t* monsterApp = L"C:\\Program Files\\OEM\\Monster Kontrol Merkezi\\Core\\ControlCenterU.exe";
        if (GetFileAttributesW(monsterApp) != INVALID_FILE_ATTRIBUTES) {
            close();
            launch(monsterApp);
            return;
        }
        activateTrayIcon(idx, false);
        return;
    }
    if (item.rawMenuIndex < 0) {
        const int idx = trayMenuIconIndex;
        trayMenuIconIndex = -1;
        trayMenuPath.clear();
        trayMenuItems.clear();
        activateTrayIcon(idx, false);
        return;
    }

    const int idx = trayMenuIconIndex;
    POINT clickPt = trayActionPoint;
    if (!GetCursorPos(&clickPt) && panel) {
        RECT pr{};
        if (GetWindowRect(panel, &pr)) {
            clickPt = {(pr.left + pr.right) / 2, (pr.top + pr.bottom) / 2};
        }
    }

    trayPendingExec = item;
    startTrayIconAction(idx, TrayAction::ExecuteMenu, clickPt);
}

void Dock::finishTrayMenu(bool executed) {
    const bool capture = trayAction == TrayAction::RightClickMenu;
    const bool execute = trayAction == TrayAction::ExecuteMenu;
    const int resolvedIdx = (trayPendingMenuIndex >= 0) ? trayPendingMenuIndex : trayMenuIconIndex;
    if (capture) {
        if (resolvedIdx >= 0 && resolvedIdx < static_cast<int>(trayIcons.size()))
            trayMenuIconIndex = resolvedIdx;
        if (trayMenuItems.empty() || trayMenuItems.back().showWindowsTray) {
            if (trayMenuItems.empty()) {
                TrayMenuItem windowsItem{};
                windowsItem.label = L"Windows menüsünü aç";
                windowsItem.showWindowsTray = true;
                trayMenuItems.push_back(std::move(windowsItem));
            }
            TrayMenuItem openItem{};
            openItem.label = L"Uygulamayı aç";
            trayMenuItems.push_back(std::move(openItem));
        }
    }
    trayMenuLoading = false;
    trayAction = TrayAction::None;
    trayPendingMenuIndex = -1;

    if (panel && !sheetClosing) {
        const LONG_PTR ex = GetWindowLongPtrW(panel, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) SetWindowLongPtrW(panel, GWL_EXSTYLE, ex & ~WS_EX_TRANSPARENT);
    }

    const bool keepSheet = (capture || (execute && !executed)) && panel && page == SystemTray && !sheetClosing;
    if (execute && executed) {
        trayMenuIconIndex = -1;
        trayMenuPath.clear();
        trayMenuItems.clear();
        trayLastPopupHwnd = nullptr;
        close();
        return;
    }
    if (keepSheet) {
        const bool prevOpening = openingSheet;
        openingSheet = true;
        sheet.resetMotion();
        menuHoverVisible = false;
        menuHoverAlpha = 0.f;
        menuHoverY.initialized = false;
        menuHoverH.initialized = false;
        if (capture) triggerSheetContentAnim(16.f, 0.f);
        positionSheet();
        safeSetForeground(panel);
        if (execute && !executed) report(L"Menü komutu çalıştırılamadı.");
        openingSheet = prevOpening;
    }
}

void Dock::backTrayMenu() {
    if (trayBusy()) stopTraySync();
    if (!trayMenuPath.empty()) {
        trayMenuPath.pop_back();
    } else {
        trayMenuIconIndex = -1;
        trayPendingMenuIndex = -1;
        trayMenuLoading = false;
        trayMenuItems.clear();
        trayLastPopupHwnd = nullptr;
    }
    listOffset = 0;
    sheet.resetMotion();
    menuHoverVisible = false;
    menuHoverAlpha = 0.f;
    menuHoverY.initialized = false;
    menuHoverH.initialized = false;
    triggerSheetContentAnim(-16.f, 0.f);
    positionSheet();
}

void Dock::updateTraySync() {
    // Non-blocking UI feedback timer ONLY: reveals "Menü yükleniyor…" if worker took >220ms.
    KillTimer(hwnd, TraySyncTick);
    if (trayAction == TrayAction::RightClickMenu && !trayMenuLoading && trayPendingMenuIndex >= 0 &&
        panel && page == SystemTray && !sheetClosing) {
        trayMenuIconIndex = trayPendingMenuIndex;
        trayMenuLoading = true;
        positionSheet();
        paintSheet();
    }
}

void Dock::showWindowsTrayMenu(const TrayItem& item) {
    nativeTrayItem = item;
    requestNativeFlyout(NativeFlyout::Tray);
}

void Dock::openWindowsTrayMenu() {
    TrayJob job{};
    job.kind = TrayJobKind::ShowWindowsTray;
    job.generation = ++trayActionGen;
    job.notifyHwnd = hwnd;
    job.item = std::move(nativeTrayItem);
    enqueueTrayWorkerJob(std::move(job));
}

bool Dock::isWindowsTrayMenuOpen() const {
    if (HWND overflow = findVisibleOverflow()) {
        RECT rect{};
        if (GetWindowRect(overflow, &rect) && isOnAnyMonitor(rect)) return true;
    }
    if (isTrayShellWindow(GetForegroundWindow())) return true;
    POINT cursor{};
    if (GetCursorPos(&cursor) && isTrayShellWindow(GetAncestor(WindowFromPoint(cursor), GA_ROOT))) return true;
    GUITHREADINFO info{sizeof(info)};
    return GetGUIThreadInfo(0, &info) &&
        (info.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE));
}
