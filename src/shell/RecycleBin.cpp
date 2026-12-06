#include "pch.h"

#include "shell/RecycleBin.h"

RecycleBin::~RecycleBin() {
    Unregister();
}

bool RecycleBin::QueryHasItems() {
    // 仅扫描本地固定磁盘（DRIVE_FIXED），跳过断连 SMB 网络共享盘或休眠外置光驱，防止 SHQueryRecycleBinW 阻塞主线程
    const DWORD mask = GetLogicalDrives();
    wchar_t root[] = L"A:\\";
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0) continue;
        root[0] = static_cast<wchar_t>(L'A' + i);
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        SHQUERYRBINFO info{};
        info.cbSize = sizeof(info);
        if (SUCCEEDED(SHQueryRecycleBinW(root, &info)) && (info.i64NumItems > 0 || info.i64Size > 0)) {
            return true;
        }
    }
    return false;
}

void RecycleBin::Register(HWND hwnd, UINT notifyMsg) {
    Unregister();
    m_hasItems = QueryHasItems();

    LPITEMIDLIST pidl = nullptr;
    if (FAILED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &pidl)) || !pidl) {
        return;
    }

    SHChangeNotifyEntry entry{};
    entry.pidl = pidl;
    entry.fRecursive = TRUE;
    m_notifyId = SHChangeNotifyRegister(
        hwnd, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery,
        SHCNE_ALLEVENTS, notifyMsg, 1, &entry);
    CoTaskMemFree(pidl);
}

void RecycleBin::Unregister() {
    if (m_notifyId != 0) {
        SHChangeNotifyDeregister(m_notifyId);
        m_notifyId = 0;
    }
}

bool RecycleBin::HandleNotify(WPARAM wParam, LPARAM lParam, bool& outHasItems) {
    PIDLIST_ABSOLUTE* pidls = nullptr;
    LONG eventId = 0;
    if (HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wParam), static_cast<DWORD>(lParam),
                                                &pidls, &eventId)) {
        SHChangeNotification_Unlock(lock);
    }

    const bool current = QueryHasItems();
    outHasItems = current;
    if (current != m_hasItems) {
        m_hasItems = current;
        return true;
    }
    return false;
}
