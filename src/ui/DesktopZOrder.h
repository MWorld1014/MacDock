#pragma once

#include <windows.h>

namespace desktop_zorder {

inline HWND FindDesktopIconsHostHwnd() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return progman;
    }
    HWND worker = nullptr;
    while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
        if (FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            return worker;
        }
    }
    if (progman) return progman;
    return GetShellWindow();
}

inline bool IsDesktopLayerWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) == 0) return false;
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"SHELLDLL_DefView") == 0 || wcscmp(cls, L"SysListView32") == 0;
}

inline bool IsMacDockDesktopCompanionClass(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) == 0) return false;
    return wcscmp(cls, L"MacDockDesktopWidgetItem") == 0 || wcscmp(cls, L"MacDockDesktopOrganizerBox") == 0;
}

// 计算让桌面小组件/收纳盒“严格高于桌面图标与动态壁纸层、且严格低于所有普通应用窗口”的精确 hwndInsertAfter。
// • 普通办公态：返回位于 desktopHost 上方最底部的那个可见非 Topmost 普通应用窗口（紧贴所有普通窗之下、桌面之上）；
// • Win+D 显示桌面态：desktopHost 被系统抬升到所有普通窗口之上，其上方不再有可见非 Topmost 窗口 -> 返回 HWND_TOP
//   （因小组件/收纳盒本身非 Topmost，HWND_TOP 会精准浮在桌面层正上方、Dock/顶栏下方，永不因 Win+D 消失！）。
inline HWND ComputeDesktopAnchorInsertAfter(HWND selfHwnd) {
    HWND desktopHost = FindDesktopIconsHostHwnd();
    if (!desktopHost || !IsWindow(desktopHost)) {
        return HWND_BOTTOM;
    }

    HWND cur = GetWindow(desktopHost, GW_HWNDPREV);
    int steps = 0;
    while (cur && steps < 300) {
        ++steps;
        if (cur != selfHwnd && IsWindowVisible(cur) && !IsIconic(cur)) {
            const LONG_PTR ex = GetWindowLongPtrW(cur, GWL_EXSTYLE);
            const bool isTopmost = (ex & WS_EX_TOPMOST) != 0;
            if (!isTopmost && !IsDesktopLayerWindow(cur) && !IsMacDockDesktopCompanionClass(cur)) {
                RECT rc{};
                if (GetWindowRect(cur, &rc) && (rc.right - rc.left) > 4 && (rc.bottom - rc.top) > 4) {
                    return cur;
                }
            }
        }
        cur = GetWindow(cur, GW_HWNDPREV);
    }
    return HWND_TOP;
}

// 判断 selfHwnd 当前是否已被压到 desktopHost 之下（例如按下 Win+D 或点击桌面后）。
inline bool IsWindowBelowDesktopHost(HWND selfHwnd) {
    if (!selfHwnd || !IsWindow(selfHwnd) || !IsWindowVisible(selfHwnd)) return false;
    HWND desktopHost = FindDesktopIconsHostHwnd();
    if (!desktopHost || !IsWindow(desktopHost)) return false;

    // 从 desktopHost 往 Z 序下方（GW_HWNDNEXT）找，如果遇到 selfHwnd 说明 selfHwnd 掉到桌面底下被盖住了！
    HWND cur = GetWindow(desktopHost, GW_HWNDNEXT);
    int steps = 0;
    while (cur && steps < 250) {
        ++steps;
        if (cur == selfHwnd) return true;
        cur = GetWindow(cur, GW_HWNDNEXT);
    }
    return false;
}

inline void EnsureWindowAnchoredAboveDesktop(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return;
    const HWND insertAfter = ComputeDesktopAnchorInsertAfter(hwnd);
    if (IsWindowBelowDesktopHost(hwnd)) {
        SetWindowPos(hwnd, insertAfter, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    }
}

}  // namespace desktop_zorder
