#pragma once
#include <windows.h>

class ShellTaskbar {
    bool guarded = false;
    UINT originalState = 0;
    HANDLE cancelWatchdog{};
    mutable ULONGLONG lastWorkExpandAt = 0;
    mutable int workRevertCount = 0;
    mutable bool workAreaPaused = false;
    mutable ULONGLONG workPausedUntil = 0;
    mutable ULONGLONG workBackoffMs = 0;
public:
    ~ShellTaskbar();
    bool start(bool deferAutohide = false);
    void applyAutohide(bool expandWorkArea = true);
    void resetWorkAreaGuard() const;
    void verifyWorkArea(bool force = false) const;
    void hide(bool force = false) const;
    void revealPrimary(bool silent = false) const;
    void restore();
    void restoreIfOrphaned();
    void expandWorkArea(HMONITOR monitor, RECT& work) const;
    static bool runRestoreMode(const wchar_t* command);
};

inline constexpr UINT DockReservationChanged = WM_APP + 15;

class ScreenReservation {
    HMONITOR monitorHandle{};
    RECT monitorBounds{}, appliedWork{}, stripRect{};
    bool active = false;
    mutable ULONGLONG lastVerifyAt = 0;
    mutable int revertCount = 0;
    mutable bool verifyPaused = false;
    mutable ULONGLONG pausedUntil = 0;
    mutable ULONGLONG backoffMs = 0;
public:
    ScreenReservation() = default;
    ScreenReservation(const ScreenReservation&) = delete;
    ScreenReservation& operator=(const ScreenReservation&) = delete;
    ~ScreenReservation();
    void release();
    bool place(HWND dock, const RECT& monitor, bool bottom, int thickness, RECT& strip);
    void verify() const;
};
