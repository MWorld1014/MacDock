#include "pch.h"

#include <commctrl.h>

#include "core/Log.h"
#include "shell/DesktopClickMonitor.h"

namespace {

constexpr wchar_t kDesktopClickClass[] = L"MacDockDesktopClickRawSink";
constexpr UINT_PTR kTimerDeferredClick = 1;

std::wstring LowerClassOf(HWND hwnd) {
    wchar_t buf[128]{};
    if (!hwnd || GetClassNameW(hwnd, buf, ARRAYSIZE(buf)) <= 0) return {};
    std::wstring s(buf);
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

// 桌面墙纸的根窗口：Progman（常规）或 WorkerW（动态壁纸/壁纸轮播时承载 SHELLDLL_DefView）
bool IsDesktopRoot(HWND hwnd) {
    if (!hwnd) return false;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) root = hwnd;
    const std::wstring cls = LowerClassOf(root);
    return cls == L"progman" || cls == L"workerw";
}

HWND FindDesktopListViewIn(HWND parent) {
    if (!parent) return nullptr;
    HWND defView = FindWindowExW(parent, nullptr, L"SHELLDLL_DefView", nullptr);
    if (!defView) return nullptr;
    HWND lv = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
    if (lv) return lv;
    // 少数系统版本层级为 Progman → SysListView32
    return FindWindowExW(parent, nullptr, L"SysListView32", nullptr);
}

struct WorkerWSearch {
    HWND listView = nullptr;
};

BOOL CALLBACK EnumWorkerWProc(HWND hwnd, LPARAM lParam) {
    if (LowerClassOf(hwnd) != L"workerw") return TRUE;
    if (HWND lv = FindDesktopListViewIn(hwnd)) {
        reinterpret_cast<WorkerWSearch*>(lParam)->listView = lv;
        return FALSE;
    }
    return TRUE;
}

}  // namespace

DesktopClickMonitor::~DesktopClickMonitor() { Shutdown(); }

void DesktopClickMonitor::Initialize(HINSTANCE hInst, ClickCallback onClick) {
    m_onClick = std::move(onClick);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.lpfnWndProc = &DesktopClickMonitor::WndProc;
    wc.lpszClassName = kDesktopClickClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(0, kDesktopClickClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, this);
    if (!m_hwnd) {
        LOG(L"DesktopClickMonitor: CreateWindowEx(message-only) failed err=%lu", GetLastError());
    }
    SyncRawInputRegistration();
}

void DesktopClickMonitor::Shutdown() {
    m_enabled = false;
    SyncRawInputRegistration();

    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    m_onClick = nullptr;
}

void DesktopClickMonitor::SetEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    SyncRawInputRegistration();
}

void DesktopClickMonitor::SyncRawInputRegistration() {
    if (!m_hwnd) return;
    if (m_enabled == m_registered) return;

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;  // HID_USAGE_PAGE_GENERIC
    rid.usUsage = 0x02;      // HID_USAGE_GENERIC_MOUSE
    if (m_enabled) {
        rid.dwFlags = RIDEV_INPUTSINK;
        rid.hwndTarget = m_hwnd;
        if (RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
            m_registered = true;
        } else {
            LOG(L"DesktopClickMonitor: RegisterRawInputDevices(mouse INPUTSINK) failed err=%lu", GetLastError());
        }
    } else {
        rid.dwFlags = RIDEV_REMOVE;
        rid.hwndTarget = nullptr;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        m_registered = false;
    }
}

LRESULT CALLBACK DesktopClickMonitor::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DesktopClickMonitor* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DesktopClickMonitor*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DesktopClickMonitor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DesktopClickMonitor::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_INPUT && m_enabled) {
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &size,
                            sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) &&
            raw.header.dwType == RIM_TYPEMOUSE) {
            const USHORT flags = raw.data.mouse.usButtonFlags;
            if ((flags & RI_MOUSE_LEFT_BUTTON_DOWN) != 0) {
                POINT down{};
                if (GetCursorPos(&down)) {
                    m_downPt = down;
                    m_pressed = true;
                }
            } else if ((flags & RI_MOUSE_LEFT_BUTTON_UP) != 0) {
                const bool wasPressed = m_pressed;
                m_pressed = false;
                POINT pt{};
                if (!wasPressed || !GetCursorPos(&pt)) return 0;
                const LONG dx = pt.x - m_downPt.x;
                const LONG dy = pt.y - m_downPt.y;
                if (dx * dx + dy * dy > 6 * 6) return 0;  // 拖拽/框选，不当作单击
                if (!IsDesktopRoot(WindowFromPoint(pt))) return 0;
                // 延后 40ms 再读取图标选中态，保证 Explorer 已处理完本次按钮抬起
                m_pendingClickPt = pt;
                SetTimer(hwnd, kTimerDeferredClick, 40, nullptr);
            }
        }
        return 0;
    }
    if (msg == WM_TIMER && wParam == kTimerDeferredClick) {
        KillTimer(hwnd, kTimerDeferredClick);
        if (!IsDesktopRoot(WindowFromPoint(m_pendingClickPt))) return 0;
        const uint64_t nowMs = GetTickCount64();
        if (nowMs - m_lastFireMs < 350) return 0;  // 双击去抖，避免“显示→立刻还原”闪烁
        m_lastFireMs = nowMs;
        const int selected = DesktopSelectedIconCount();
        if (m_onClick) m_onClick(selected == 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND DesktopClickMonitor::FindDesktopListView() {
    if (HWND progman = FindWindowW(L"Progman", nullptr)) {
        if (HWND lv = FindDesktopListViewIn(progman)) return lv;
    }
    WorkerWSearch search{};
    EnumWindows(&EnumWorkerWProc, reinterpret_cast<LPARAM>(&search));
    return search.listView;
}

int DesktopClickMonitor::DesktopSelectedIconCount() {
    const HWND lv = FindDesktopListView();
    if (!lv) return 0;
    DWORD_PTR selected = 0;
    const LRESULT ok = SendMessageTimeoutW(lv, LVM_GETSELECTEDCOUNT, 0, 0,
                                           SMTO_ABORTIFHUNG | SMTO_BLOCK, 120, &selected);
    if (ok == 0) return 0;  // 查询失败按空白墙纸处理（桌面图标被隐藏时本就无选中项）
    return static_cast<int>(selected);
}