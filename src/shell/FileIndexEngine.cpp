#include "pch.h"

#include "core/Log.h"
#include "core/PerfState.h"
#include "core/StringUtil.h"
#include "shell/FileIndexEngine.h"

namespace {

constexpr uint64_t kNtfsFrnMask = 0x0000FFFFFFFFFFFFULL;
constexpr uint64_t kNtfsRootFrn48 = 5ULL;
constexpr size_t kMaxRecentPerVolume = 4096;

bool ShouldSkipNtfsMetaEntry(uint64_t frn48, uint64_t parentFrn48, std::string_view nameUtf8) {
    if (nameUtf8.empty()) return true;
    if (frn48 < 16 && frn48 != kNtfsRootFrn48) return true;
    if (parentFrn48 == kNtfsRootFrn48 && nameUtf8[0] == '$') return true;
    if (nameUtf8 == "." || nameUtf8 == "..") return true;
    return false;
}

bool ShouldSkipFallbackDir(const wchar_t* name, wchar_t driveLetter) {
    if (!name || !name[0]) return true;
    if (wcscmp(name, L".") == 0 || wcscmp(name, L"..") == 0) return true;
    if (_wcsicmp(name, L"$Recycle.Bin") == 0 || _wcsicmp(name, L"System Volume Information") == 0 ||
        _wcsicmp(name, L"Recovery") == 0 || _wcsicmp(name, L"Config.Msi") == 0) {
        return true;
    }
    if (driveLetter == L'C' || driveLetter == L'c') {
        if (_wcsicmp(name, L"WinSxS") == 0 || _wcsicmp(name, L"Installer") == 0 ||
            _wcsicmp(name, L"Assembly") == 0) {
            return true;
        }
    }
    return false;
}

uint32_t AppendNameUtf8(std::vector<char>& pool, std::string_view utf8, uint16_t& outLen) {
    const size_t clamped = std::min<size_t>(utf8.size(), 65535);
    const uint32_t offset = static_cast<uint32_t>(pool.size());
    pool.insert(pool.end(), utf8.data(), utf8.data() + clamped);
    outLen = static_cast<uint16_t>(clamped);
    return offset;
}

bool WideToUtf8Fast(const wchar_t* src, int srcLen, std::string& out) {
    out.clear();
    if (!src || srcLen <= 0) return false;
    // 快速纯 ASCII 路径（~75% 文件名）：零 API 调用
    bool ascii = true;
    for (int i = 0; i < srcLen; ++i) {
        if (src[i] >= 0x80) {
            ascii = false;
            break;
        }
    }
    if (ascii) {
        out.resize(static_cast<size_t>(srcLen));
        for (int i = 0; i < srcLen; ++i) out[static_cast<size_t>(i)] = static_cast<char>(src[i]);
        return true;
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, src, srcLen, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return false;
    out.resize(static_cast<size_t>(needed));
    WideCharToMultiByte(CP_UTF8, 0, src, srcLen, out.data(), needed, nullptr, nullptr);
    return true;
}

uint64_t FileTimeToU64(FILETIME ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

}  // namespace

FileIndexEngine::~FileIndexEngine() {
    Shutdown();
}

void FileIndexEngine::Start(DWORD initialDelayMs, StatusChangedCallback onStatusChanged) {
    if (m_indexThread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(m_cbMutex);
        m_onStatusChanged = std::move(onStatusChanged);
    }
    m_stopRequested.store(false, std::memory_order_release);
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_wakeIndexEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    m_searchThread = std::thread([this]() { SearchThreadMain(); });
    m_indexThread = std::thread([this, initialDelayMs]() { IndexThreadMain(initialDelayMs); });
}

void FileIndexEngine::EnsureStartedImmediately() {
    if (m_wakeIndexEvent) {
        SetEvent(m_wakeIndexEvent);
    }
}

void FileIndexEngine::SetWindowOpenHint(bool open) {
    m_windowOpen.store(open, std::memory_order_release);
    if (open) {
        EnsureStartedImmediately();
    }
}

void FileIndexEngine::Shutdown() {
    m_stopRequested.store(true, std::memory_order_release);
    m_queryGen.fetch_add(1, std::memory_order_acq_rel);
    if (m_stopEvent) SetEvent(m_stopEvent);
    if (m_wakeIndexEvent) SetEvent(m_wakeIndexEvent);
    m_searchCv.notify_all();

    if (m_searchThread.joinable()) m_searchThread.join();
    if (m_indexThread.joinable()) m_indexThread.join();

    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
    if (m_wakeIndexEvent) {
        CloseHandle(m_wakeIndexEvent);
        m_wakeIndexEvent = nullptr;
    }
    {
        std::unique_lock<std::shared_mutex> lock(m_indexMutex);
        m_volumes.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_cbMutex);
        m_onStatusChanged = nullptr;
    }
}

FileIndexStats FileIndexEngine::Stats() const {
    FileIndexStats s{};
    s.totalItems = m_totalItems.load(std::memory_order_acquire);
    s.indexing = m_indexing.load(std::memory_order_acquire);
    s.ready = m_ready.load(std::memory_order_acquire);
    s.realTimeUsn = m_realTimeUsn.load(std::memory_order_acquire);
    s.ntfsVolumeCount = m_ntfsVolCount.load(std::memory_order_acquire);
    s.fallbackVolumeCount = m_fallbackVolCount.load(std::memory_order_acquire);
    return s;
}

void FileIndexEngine::NotifyStatusChanged() {
    StatusChangedCallback cb;
    {
        std::lock_guard<std::mutex> lock(m_cbMutex);
        cb = m_onStatusChanged;
    }
    if (cb) cb();
}

uint64_t FileIndexEngine::SearchAsync(const std::wstring& query, file_search_logic::FileCategory category,
                                      size_t maxResults, SearchDoneCallback onDone) {
    const uint64_t gen = m_queryGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(m_searchMutex);
        m_pendingSearch.gen = gen;
        m_pendingSearch.query = query;
        m_pendingSearch.category = category;
        m_pendingSearch.maxResults = maxResults;
        m_pendingSearch.callback = std::move(onDone);
        m_hasPendingSearch = true;
    }
    m_searchCv.notify_one();
    return gen;
}

void FileIndexEngine::SearchThreadMain() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    while (!m_stopRequested.load(std::memory_order_acquire)) {
        PendingSearch task;
        {
            std::unique_lock<std::mutex> lock(m_searchMutex);
            m_searchCv.wait(lock, [this]() {
                return m_stopRequested.load(std::memory_order_acquire) || m_hasPendingSearch;
            });
            if (m_stopRequested.load(std::memory_order_acquire)) break;
            task = std::move(m_pendingSearch);
            m_hasPendingSearch = false;
        }
        if (task.gen != m_queryGen.load(std::memory_order_acquire)) continue;

        std::vector<FileSearchHit> hits = SearchSync(task.query, task.category, task.maxResults, task.gen);
        if (m_stopRequested.load(std::memory_order_acquire)) break;
        if (task.gen != m_queryGen.load(std::memory_order_acquire)) continue;
        if (task.callback) {
            task.callback(task.gen, std::move(hits));
        }
    }
}

void FileIndexEngine::IndexThreadMain(DWORD initialDelayMs) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    if (initialDelayMs > 0 && m_stopEvent && m_wakeIndexEvent) {
        HANDLE waits[2] = {m_stopEvent, m_wakeIndexEvent};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, initialDelayMs);
        if (w == WAIT_OBJECT_0 || m_stopRequested.load(std::memory_order_acquire)) return;
    }

    m_indexing.store(true, std::memory_order_release);
    NotifyStatusChanged();

    const ULONGLONG t0 = GetTickCount64();

    // 枚举全部本地固定磁盘
    wchar_t drivesBuf[256]{};
    const DWORD drivesLen = GetLogicalDriveStringsW(ARRAYSIZE(drivesBuf) - 1, drivesBuf);
    std::vector<wchar_t> fixedDrives;
    for (const wchar_t* p = drivesBuf; p < drivesBuf + drivesLen && *p; p += wcslen(p) + 1) {
        if (GetDriveTypeW(p) == DRIVE_FIXED && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'))) {
            fixedDrives.push_back(static_cast<wchar_t>(towupper(p[0])));
        }
    }

    int ntfsOk = 0;
    int fallbackOk = 0;
    uint64_t grandTotal = 0;

    for (wchar_t drive : fixedDrives) {
        if (m_stopRequested.load(std::memory_order_acquire)) break;

        wchar_t rootPath[4] = {drive, L':', L'\\', L'\0'};
        wchar_t fsName[32]{};
        const bool isNtfs =
            GetVolumeInformationW(rootPath, nullptr, 0, nullptr, nullptr, nullptr, fsName, ARRAYSIZE(fsName)) &&
            _wcsicmp(fsName, L"NTFS") == 0;

        VolumeIndex vol{};
        bool built = false;
        if (isNtfs) {
            built = BuildNtfsVolume(drive, vol);
            if (built) ++ntfsOk;
        }
        if (!built && !m_stopRequested.load(std::memory_order_acquire)) {
            built = BuildFallbackVolume(drive, vol);
            if (built) ++fallbackOk;
        }
        if (built) {
            grandTotal += vol.liveCount;
            {
                std::unique_lock<std::shared_mutex> lock(m_indexMutex);
                m_volumes.push_back(std::move(vol));
            }
            m_totalItems.store(grandTotal, std::memory_order_release);
            m_ntfsVolCount.store(ntfsOk, std::memory_order_release);
            m_fallbackVolCount.store(fallbackOk, std::memory_order_release);
            m_realTimeUsn.store(ntfsOk > 0, std::memory_order_release);
            NotifyStatusChanged();
        }
    }

    m_indexing.store(false, std::memory_order_release);
    m_ready.store(true, std::memory_order_release);
    const ULONGLONG elapsedMs = GetTickCount64() - t0;
    LOG(L"FileIndexEngine: indexed %llu items across %d NTFS + %d fallback volumes in %llu ms",
        static_cast<unsigned long long>(grandTotal), ntfsOk, fallbackOk,
        static_cast<unsigned long long>(elapsedMs));
    NotifyStatusChanged();

    // 低占用实时 USN Journal 增量同步循环（打开面板时 300ms 刷新，后台静止 1200ms 刷新，空闲 0% CPU）
    while (!m_stopRequested.load(std::memory_order_acquire)) {
        const DWORD interval = m_windowOpen.load(std::memory_order_acquire) ? 300u : 1200u;
        if (m_stopEvent && WaitForSingleObject(m_stopEvent, interval) == WAIT_OBJECT_0) break;
        if (m_stopRequested.load(std::memory_order_acquire)) break;
        if (m_realTimeUsn.load(std::memory_order_acquire) &&
            (m_windowOpen.load(std::memory_order_acquire) || !perf_state::ShouldSkipHeavyTelemetry())) {
            PollUsnUpdates();
        }
    }
}

bool FileIndexEngine::BuildNtfsVolume(wchar_t driveLetter, VolumeIndex& outVol) {
    wchar_t volPath[16]{};
    swprintf_s(volPath, L"\\\\.\\%c:", driveLetter);
    HANDLE hVol = CreateFileW(volPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hVol == INVALID_HANDLE_VALUE) {
        return false;
    }

    USN_JOURNAL_DATA_V0 journal{};
    DWORD bytesRet = 0;
    if (!DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof(journal), &bytesRet,
                         nullptr)) {
        if (GetLastError() == ERROR_JOURNAL_NOT_ACTIVE) {
            CREATE_USN_JOURNAL_DATA cujd{};
            cujd.MaximumSize = 16ULL * 1024 * 1024;
            cujd.AllocationDelta = 2ULL * 1024 * 1024;
            DeviceIoControl(hVol, FSCTL_CREATE_USN_JOURNAL, &cujd, sizeof(cujd), nullptr, 0, &bytesRet, nullptr);
        }
        if (!DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof(journal), &bytesRet,
                             nullptr)) {
            CloseHandle(hVol);
            return false;
        }
    }

    outVol = VolumeIndex{};
    outVol.driveLetter = driveLetter;
    outVol.isNtfsLive = true;
    outVol.journalId = journal.UsnJournalID;
    outVol.nextUsn = journal.NextUsn;
    outVol.rootFrn48 = kNtfsRootFrn48;
    outVol.entries.reserve(262144);
    outVol.namePool.reserve(6 * 1024 * 1024);

    // 预留 64KB 枚举缓冲区，高速批量读取全盘 MFT 记录
    std::vector<uint8_t> buf(64 * 1024);
    MFT_ENUM_DATA_V0 med{};
    med.StartFileReferenceNumber = 0;
    med.LowUsn = 0;
    med.HighUsn = journal.NextUsn;

    std::string utf8Scratch;
    utf8Scratch.reserve(256);

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        DWORD outBytes = 0;
        const BOOL ok = DeviceIoControl(hVol, FSCTL_ENUM_USN_DATA, &med, sizeof(med), buf.data(),
                                        static_cast<DWORD>(buf.size()), &outBytes, nullptr);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_HANDLE_EOF) break;
            CloseHandle(hVol);
            return false;
        }
        if (outBytes <= sizeof(USN)) break;

        med.StartFileReferenceNumber = *reinterpret_cast<const DWORDLONG*>(buf.data());

        DWORD offset = sizeof(USN);
        while (offset + sizeof(USN_RECORD_V2) <= outBytes) {
            const auto* rec = reinterpret_cast<const USN_RECORD_V2*>(buf.data() + offset);
            if (rec->RecordLength == 0 || offset + rec->RecordLength > outBytes) break;

            if (rec->MajorVersion == 2 && rec->FileNameLength > 0 &&
                static_cast<DWORD>(rec->FileNameOffset) + rec->FileNameLength <= rec->RecordLength) {
                const uint64_t frn48 = static_cast<uint64_t>(rec->FileReferenceNumber) & kNtfsFrnMask;
                const uint64_t parent48 = static_cast<uint64_t>(rec->ParentFileReferenceNumber) & kNtfsFrnMask;
                const auto* wname =
                    reinterpret_cast<const wchar_t*>(reinterpret_cast<const uint8_t*>(rec) + rec->FileNameOffset);
                const int wlen = static_cast<int>(rec->FileNameLength / sizeof(wchar_t));
                if (WideToUtf8Fast(wname, wlen, utf8Scratch) &&
                    !ShouldSkipNtfsMetaEntry(frn48, parent48, utf8Scratch)) {
                    const bool isDir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    CompactEntry e{};
                    e.frn48 = frn48;
                    e.parentFrn48 = parent48;
                    e.nameOffset = AppendNameUtf8(outVol.namePool, utf8Scratch, e.nameLen);
                    e.category = static_cast<uint8_t>(
                        file_search_logic::ClassifyFileCategory(utf8Scratch, isDir));
                    e.flags = isDir ? kFlagDir : 0;
                    outVol.entries.push_back(e);
                }
            }
            offset += rec->RecordLength;
        }
    }

    CloseHandle(hVol);
    if (m_stopRequested.load(std::memory_order_acquire)) return false;

    // 确认初始表严格按 frn48 升序（通常 MFT 枚举天然升序，仅极罕见非单调时排序）
    const bool alreadySorted = std::is_sorted(
        outVol.entries.begin(), outVol.entries.end(),
        [](const CompactEntry& a, const CompactEntry& b) { return a.frn48 < b.frn48; });
    if (!alreadySorted) {
        std::sort(outVol.entries.begin(), outVol.entries.end(),
                  [](const CompactEntry& a, const CompactEntry& b) { return a.frn48 < b.frn48; });
    }
    outVol.initialSortedCount = outVol.entries.size();
    outVol.liveCount = outVol.entries.size();
    outVol.entries.shrink_to_fit();
    outVol.namePool.shrink_to_fit();
    return true;
}

bool FileIndexEngine::BuildFallbackVolume(wchar_t driveLetter, VolumeIndex& outVol) {
    outVol = VolumeIndex{};
    outVol.driveLetter = driveLetter;
    outVol.isNtfsLive = false;
    outVol.rootFrn48 = 1;
    outVol.entries.reserve(32768);
    outVol.namePool.reserve(1024 * 1024);

    // 轻量非管理员遍历（限制最大条数 25 万防低权环境长时间扫盘）
    constexpr size_t kMaxFallbackEntries = 250000;
    uint64_t nextSynthFrn = 2;
    std::vector<std::pair<std::wstring, uint64_t>> queue;
    queue.reserve(4096);

    wchar_t rootBuf[4] = {driveLetter, L':', L'\\', L'\0'};
    queue.emplace_back(rootBuf, outVol.rootFrn48);

    std::string utf8Scratch;
    size_t head = 0;
    while (head < queue.size() && outVol.entries.size() < kMaxFallbackEntries &&
           !m_stopRequested.load(std::memory_order_acquire)) {
        const std::wstring dirPath = queue[head].first;
        const uint64_t parentId = queue[head].second;
        ++head;

        const std::wstring pattern = dirPath + L"*";
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                        FIND_FIRST_EX_LARGE_FETCH);
        if (hFind == INVALID_HANDLE_VALUE) continue;

        do {
            if (m_stopRequested.load(std::memory_order_acquire)) break;
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir) {
                if (ShouldSkipFallbackDir(fd.cFileName, driveLetter)) continue;
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
            }
            const int wlen = static_cast<int>(wcslen(fd.cFileName));
            if (!WideToUtf8Fast(fd.cFileName, wlen, utf8Scratch) || utf8Scratch.empty()) continue;

            const uint64_t myId = nextSynthFrn++;
            CompactEntry e{};
            e.frn48 = myId;
            e.parentFrn48 = parentId;
            e.nameOffset = AppendNameUtf8(outVol.namePool, utf8Scratch, e.nameLen);
            e.category =
                static_cast<uint8_t>(file_search_logic::ClassifyFileCategory(utf8Scratch, isDir));
            e.flags = isDir ? kFlagDir : 0;
            outVol.entries.push_back(e);

            if (isDir && outVol.entries.size() < kMaxFallbackEntries) {
                queue.emplace_back(dirPath + fd.cFileName + L"\\", myId);
            }
        } while (FindNextFileW(hFind, &fd) && outVol.entries.size() < kMaxFallbackEntries);
        FindClose(hFind);
    }

    outVol.initialSortedCount = outVol.entries.size();
    outVol.liveCount = outVol.entries.size();
    return !outVol.entries.empty();
}

void FileIndexEngine::PollUsnUpdates() {
    size_t volCount = 0;
    {
        std::shared_lock<std::shared_mutex> lock(m_indexMutex);
        volCount = m_volumes.size();
    }

    bool anyChanged = false;
    uint64_t totalLive = 0;
    for (size_t vi = 0; vi < volCount; ++vi) {
        if (m_stopRequested.load(std::memory_order_acquire)) return;

        wchar_t drive = L'C';
        uint64_t journalId = 0;
        USN startUsn = 0;
        bool isLive = false;
        {
            std::shared_lock<std::shared_mutex> lock(m_indexMutex);
            if (vi >= m_volumes.size()) break;
            drive = m_volumes[vi].driveLetter;
            journalId = m_volumes[vi].journalId;
            startUsn = m_volumes[vi].nextUsn;
            isLive = m_volumes[vi].isNtfsLive;
        }
        if (!isLive) continue;

        // 锁外拉取本次增量 USN 记录，避免在 IO 期间占用索引锁
        wchar_t volPath[16]{};
        swprintf_s(volPath, L"\\\\.\\%c:", drive);
        HANDLE hVol = CreateFileW(volPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hVol == INVALID_HANDLE_VALUE) continue;

        struct UsnDelta {
            uint64_t frn48 = 0;
            uint64_t parentFrn48 = 0;
            DWORD reason = 0;
            bool isDir = false;
            std::string nameUtf8;
        };
        std::vector<UsnDelta> deltas;
        std::vector<uint8_t> buf(32 * 1024);
        USN curUsn = startUsn;
        std::string utf8Scratch;

        for (int round = 0; round < 6 && !m_stopRequested.load(std::memory_order_acquire); ++round) {
            READ_USN_JOURNAL_DATA_V0 ruj{};
            ruj.StartUsn = curUsn;
            ruj.ReasonMask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME |
                             USN_REASON_RENAME_OLD_NAME | USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_EXTEND |
                             USN_REASON_BASIC_INFO_CHANGE;
            ruj.ReturnOnlyOnClose = FALSE;
            ruj.Timeout = 0;
            ruj.BytesToWaitFor = 0;
            ruj.UsnJournalID = journalId;

            DWORD outBytes = 0;
            if (!DeviceIoControl(hVol, FSCTL_READ_USN_JOURNAL, &ruj, sizeof(ruj), buf.data(),
                                 static_cast<DWORD>(buf.size()), &outBytes, nullptr)) {
                break;
            }
            if (outBytes <= sizeof(USN)) break;

            const USN next = *reinterpret_cast<const USN*>(buf.data());
            if (next <= curUsn) break;
            curUsn = next;

            DWORD offset = sizeof(USN);
            while (offset + sizeof(USN_RECORD_V2) <= outBytes) {
                const auto* rec = reinterpret_cast<const USN_RECORD_V2*>(buf.data() + offset);
                if (rec->RecordLength == 0 || offset + rec->RecordLength > outBytes) break;
                if (rec->MajorVersion == 2 && rec->FileNameLength > 0 &&
                    static_cast<DWORD>(rec->FileNameOffset) + rec->FileNameLength <= rec->RecordLength) {
                    const uint64_t frn48 = static_cast<uint64_t>(rec->FileReferenceNumber) & kNtfsFrnMask;
                    const uint64_t parent48 =
                        static_cast<uint64_t>(rec->ParentFileReferenceNumber) & kNtfsFrnMask;
                    const auto* wname = reinterpret_cast<const wchar_t*>(
                        reinterpret_cast<const uint8_t*>(rec) + rec->FileNameOffset);
                    const int wlen = static_cast<int>(rec->FileNameLength / sizeof(wchar_t));
                    if (WideToUtf8Fast(wname, wlen, utf8Scratch) &&
                        !ShouldSkipNtfsMetaEntry(frn48, parent48, utf8Scratch)) {
                        UsnDelta d{};
                        d.frn48 = frn48;
                        d.parentFrn48 = parent48;
                        d.reason = rec->Reason;
                        d.isDir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                        d.nameUtf8 = utf8Scratch;
                        deltas.push_back(std::move(d));
                    }
                }
                offset += rec->RecordLength;
            }
            if (outBytes < buf.size() / 2) break;
        }
        CloseHandle(hVol);

        if (curUsn != startUsn || !deltas.empty()) {
            std::unique_lock<std::shared_mutex> lock(m_indexMutex);
            if (vi < m_volumes.size()) {
                VolumeIndex& vol = m_volumes[vi];
                vol.nextUsn = curUsn;
                for (const auto& d : deltas) {
                    const uint32_t existing = FindEntryIndexByFrn(vol, d.frn48);
                    if ((d.reason & USN_REASON_FILE_DELETE) != 0) {
                        if (existing != UINT32_MAX && (vol.entries[existing].flags & kFlagDeleted) == 0) {
                            vol.entries[existing].flags |= kFlagDeleted;
                            if (vol.liveCount > 0) --vol.liveCount;
                            anyChanged = true;
                        }
                    } else if ((d.reason & (USN_REASON_FILE_CREATE | USN_REASON_RENAME_NEW_NAME)) != 0) {
                        if (existing != UINT32_MAX) {
                            CompactEntry& e = vol.entries[existing];
                            const bool wasDeleted = (e.flags & kFlagDeleted) != 0;
                            e.parentFrn48 = d.parentFrn48;
                            e.nameOffset = AppendNameUtf8(vol.namePool, d.nameUtf8, e.nameLen);
                            e.category = static_cast<uint8_t>(
                                file_search_logic::ClassifyFileCategory(d.nameUtf8, d.isDir));
                            e.flags = d.isDir ? kFlagDir : 0;
                            if (wasDeleted) ++vol.liveCount;
                            vol.recentIndices.push_back(existing);
                        } else {
                            CompactEntry e{};
                            e.frn48 = d.frn48;
                            e.parentFrn48 = d.parentFrn48;
                            e.nameOffset = AppendNameUtf8(vol.namePool, d.nameUtf8, e.nameLen);
                            e.category = static_cast<uint8_t>(
                                file_search_logic::ClassifyFileCategory(d.nameUtf8, d.isDir));
                            e.flags = d.isDir ? kFlagDir : 0;
                            const uint32_t idx = static_cast<uint32_t>(vol.entries.size());
                            vol.entries.push_back(e);
                            vol.liveFrnMap[d.frn48] = idx;
                            ++vol.liveCount;
                            vol.recentIndices.push_back(idx);
                        }
                        if (vol.recentIndices.size() > kMaxRecentPerVolume) {
                            vol.recentIndices.erase(vol.recentIndices.begin(),
                                                    vol.recentIndices.begin() + kMaxRecentPerVolume / 2);
                        }
                        anyChanged = true;
                    } else if (existing != UINT32_MAX &&
                               (vol.entries[existing].flags & kFlagDeleted) == 0 &&
                               (d.reason & (USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_EXTEND)) != 0) {
                        vol.recentIndices.push_back(existing);
                        if (vol.recentIndices.size() > kMaxRecentPerVolume) {
                            vol.recentIndices.erase(vol.recentIndices.begin(),
                                                    vol.recentIndices.begin() + kMaxRecentPerVolume / 2);
                        }
                    }
                }
            }
        }
    }

    if (anyChanged) {
        {
            std::shared_lock<std::shared_mutex> lock(m_indexMutex);
            for (const auto& v : m_volumes) totalLive += v.liveCount;
        }
        m_totalItems.store(totalLive, std::memory_order_release);
        NotifyStatusChanged();
    }
}

uint32_t FileIndexEngine::FindEntryIndexByFrn(const VolumeIndex& vol, uint64_t frn48) {
    if (!vol.liveFrnMap.empty()) {
        auto it = vol.liveFrnMap.find(frn48);
        if (it != vol.liveFrnMap.end()) return it->second;
    }
    if (vol.initialSortedCount == 0) return UINT32_MAX;

    size_t lo = 0;
    size_t hi = vol.initialSortedCount;
    while (lo < hi) {
        const size_t mid = lo + ((hi - lo) >> 1);
        const uint64_t key = vol.entries[mid].frn48;
        if (key < frn48) {
            lo = mid + 1;
        } else if (key > frn48) {
            hi = mid;
        } else {
            return static_cast<uint32_t>(mid);
        }
    }
    return UINT32_MAX;
}

bool FileIndexEngine::BuildFullPathUtf8(const VolumeIndex& vol, const CompactEntry& entry,
                                        std::string& outFullPath, std::string& outParentDir) {
    std::string_view chain[64];
    int depth = 0;

    uint64_t curParent = entry.parentFrn48;
    while (curParent != vol.rootFrn48 && curParent != 0 && depth < 60) {
        const uint32_t pIdx = FindEntryIndexByFrn(vol, curParent);
        if (pIdx == UINT32_MAX) return false;
        const CompactEntry& pe = vol.entries[pIdx];
        if ((pe.flags & kFlagDeleted) != 0) return false;
        if (pe.frn48 == pe.parentFrn48) break;
        chain[depth++] = std::string_view(vol.namePool.data() + pe.nameOffset, pe.nameLen);
        curParent = pe.parentFrn48;
    }

    size_t parentBytes = 3;  // "X:\"
    for (int i = depth - 1; i >= 0; --i) {
        parentBytes += chain[i].size() + (i > 0 ? 1 : 0);
    }
    outParentDir.clear();
    outParentDir.reserve(parentBytes + 1);
    outParentDir.push_back(static_cast<char>(vol.driveLetter));
    outParentDir.push_back(':');
    outParentDir.push_back('\\');
    for (int i = depth - 1; i >= 0; --i) {
        outParentDir.append(chain[i].data(), chain[i].size());
        if (i > 0) outParentDir.push_back('\\');
    }

    const std::string_view selfName(vol.namePool.data() + entry.nameOffset, entry.nameLen);
    outFullPath.clear();
    outFullPath.reserve(outParentDir.size() + 1 + selfName.size());
    outFullPath.append(outParentDir);
    if (!outFullPath.empty() && outFullPath.back() != '\\') outFullPath.push_back('\\');
    outFullPath.append(selfName.data(), selfName.size());
    return true;
}

void FileIndexEngine::PopulateMetadata(std::vector<FileSearchHit>& hits, bool sortByMtimeDesc) {
    for (auto& h : hits) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(h.fullPath.c_str(), GetFileExInfoStandard, &fad)) {
            h.lastWriteUtc = fad.ftLastWriteTime;
            if (!h.isDir) {
                h.sizeBytes = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
                              static_cast<uint64_t>(fad.nFileSizeLow);
            }
            h.metaLoaded = true;
        }
    }
    if (sortByMtimeDesc) {
        std::stable_sort(hits.begin(), hits.end(), [](const FileSearchHit& a, const FileSearchHit& b) {
            if (a.metaLoaded != b.metaLoaded) return a.metaLoaded > b.metaLoaded;
            const uint64_t ta = FileTimeToU64(a.lastWriteUtc);
            const uint64_t tb = FileTimeToU64(b.lastWriteUtc);
            if (ta != tb) return ta > tb;
            return a.score > b.score;
        });
    }
}

std::vector<FileSearchHit> FileIndexEngine::SearchSync(const std::wstring& query,
                                                       file_search_logic::FileCategory category,
                                                       size_t maxResults, uint64_t cancelToken) const {
    using namespace file_search_logic;

    std::vector<FileSearchHit> results;
    if (maxResults == 0) return results;

    const std::string queryUtf8 = Str::ToUtf8(query);
    const ParsedFileQuery parsed = ParseFileQuery(queryUtf8);

    // 全部 + 空搜索词：展示语法帮助页，无需扫描
    if (parsed.isEmpty && category == FileCategory::All) {
        return results;
    }

    const size_t candidateCap = std::clamp<size_t>(maxResults * 4, 160, 600);
    struct RawCandidate {
        size_t volIdx = 0;
        uint32_t entryIdx = 0;
        int score = 0;
        std::string fullPathUtf8;
        std::string parentDirUtf8;
    };
    std::vector<RawCandidate> candidates;
    candidates.reserve(candidateCap);

    auto isCancelled = [&]() -> bool {
        return cancelToken != 0 && m_queryGen.load(std::memory_order_acquire) != cancelToken;
    };

    {
        std::shared_lock<std::shared_mutex> lock(m_indexMutex);
        if (m_volumes.empty()) return results;

        // 场景 A：空搜索词 + 指定类型胶囊（如点击「压缩包」/「图片」/「文档」），优先取 USN 实时变更 + 非系统盘/高优先级目录样本，按修改时间倒序！
        if (parsed.isEmpty && category != FileCategory::All) {
            const uint8_t targetCat = static_cast<uint8_t>(category);
            std::string fullPathUtf8;
            std::string parentDirUtf8;
            std::unordered_set<uint64_t> seenKeys;
            seenKeys.reserve(candidateCap * 2);

            auto tryCollect = [&](size_t vi, uint32_t ei, int baseBonus) {
                const VolumeIndex& vol = m_volumes[vi];
                const CompactEntry& e = vol.entries[ei];
                if ((e.flags & kFlagDeleted) != 0) return;
                if (e.category != targetCat) return;
                const uint64_t key = (static_cast<uint64_t>(vi) << 48) | e.frn48;
                if (!seenKeys.insert(key).second) return;
                if (!BuildFullPathUtf8(vol, e, fullPathUtf8, parentDirUtf8)) return;
                const int pathBonus = PathRelevanceBonusUtf8(fullPathUtf8);
                if (pathBonus <= -200) return;  // 空查询浏览分类时过滤 WinSxS / 回收站噪音
                candidates.push_back({vi, ei, baseBonus + pathBonus, fullPathUtf8, parentDirUtf8});
            };

            // 先倒序取各盘最新实时 USN 变更文件
            for (size_t vi = 0; vi < m_volumes.size() && candidates.size() < candidateCap; ++vi) {
                const auto& rec = m_volumes[vi].recentIndices;
                for (auto it = rec.rbegin(); it != rec.rend() && candidates.size() < candidateCap; ++it) {
                    tryCollect(vi, *it, 300);
                }
            }

            // 再倒序扫各卷尾部最新 MFT 记录（MFT 记录号越大通常越新创建！速度极快 < 4ms！）
            for (size_t vi = 0; vi < m_volumes.size() && candidates.size() < candidateCap; ++vi) {
                const VolumeIndex& vol = m_volumes[vi];
                const size_t n = vol.entries.size();
                for (size_t k = 0; k < n && candidates.size() < candidateCap; ++k) {
                    if ((k & 4095) == 0 && isCancelled()) return {};
                    const uint32_t ei = static_cast<uint32_t>(n - 1 - k);
                    if (vol.entries[ei].category != targetCat) continue;
                    tryCollect(vi, ei, 100);
                }
            }
        } else {
            // 场景 B：含关键词 / 扩展名 / 通配符 / 路径的全盘极速扫描
            const uint8_t targetCat = static_cast<uint8_t>(category);
            const bool filterCat = (category != FileCategory::All);
            std::string fullPathUtf8;
            std::string parentDirUtf8;

            // 先将各卷实时最新条目建立快速小表以加权
            for (size_t vi = 0; vi < m_volumes.size(); ++vi) {
                const VolumeIndex& vol = m_volumes[vi];
                const char* pool = vol.namePool.data();
                const size_t n = vol.entries.size();

                int minKeptScore = -100000;
                for (size_t ei = 0; ei < n; ++ei) {
                    if ((ei & 4095) == 0 && isCancelled()) return {};

                    const CompactEntry& e = vol.entries[ei];
                    if ((e.flags & kFlagDeleted) != 0) continue;
                    if (filterCat && e.category != targetCat) continue;

                    const std::string_view nameUtf8(pool + e.nameOffset, e.nameLen);
                    const bool isDir = (e.flags & kFlagDir) != 0;
                    if (!MatchesExtFilter(nameUtf8, isDir, parsed)) continue;

                    int score = 0;
                    if (!MatchesNameOnlyTerms(nameUtf8, parsed, score)) continue;

                    // 如果候选已满且文件名基础分明显低于门槛，直接跳过昂贵的路径重建
                    if (candidates.size() >= candidateCap && !parsed.hasPathTerms &&
                        (score + 120) < minKeptScore) {
                        continue;
                    }

                    if (!BuildFullPathUtf8(vol, e, fullPathUtf8, parentDirUtf8)) continue;
                    if (!MatchesPathTerms(fullPathUtf8, parsed, score)) continue;

                    score += PathRelevanceBonusUtf8(fullPathUtf8);

                    if (candidates.size() < candidateCap) {
                        candidates.push_back({vi, static_cast<uint32_t>(ei), score, fullPathUtf8, parentDirUtf8});
                        if (candidates.size() == candidateCap) {
                            std::sort(candidates.begin(), candidates.end(),
                                      [](const RawCandidate& a, const RawCandidate& b) { return a.score > b.score; });
                            minKeptScore = candidates.back().score;
                        }
                    } else if (score > minKeptScore) {
                        candidates.back() = {vi, static_cast<uint32_t>(ei), score, fullPathUtf8, parentDirUtf8};
                        // 仅将新元素向前冒泡至有序位置（极快）
                        for (size_t j = candidates.size() - 1; j > 0 && candidates[j].score > candidates[j - 1].score;
                             --j) {
                            std::swap(candidates[j], candidates[j - 1]);
                        }
                        minKeptScore = candidates.back().score;
                    }
                }
            }
        }

        if (isCancelled()) return {};

        std::sort(candidates.begin(), candidates.end(),
                  [](const RawCandidate& a, const RawCandidate& b) { return a.score > b.score; });

        const size_t takeCount = std::min(candidates.size(), parsed.isEmpty ? std::min<size_t>(candidateCap, 220) : maxResults);
        results.reserve(takeCount);
        for (size_t i = 0; i < takeCount; ++i) {
            const auto& c = candidates[i];
            const VolumeIndex& vol = m_volumes[c.volIdx];
            const CompactEntry& e = vol.entries[c.entryIdx];
            const std::string_view nameUtf8(vol.namePool.data() + e.nameOffset, e.nameLen);

            FileSearchHit hit{};
            hit.name = Str::FromUtf8(std::string(nameUtf8));
            hit.parentDir = Str::FromUtf8(c.parentDirUtf8);
            hit.fullPath = Str::FromUtf8(c.fullPathUtf8);
            hit.category = static_cast<FileCategory>(e.category);
            hit.isDir = (e.flags & kFlagDir) != 0;
            hit.score = c.score;
            results.push_back(std::move(hit));
        }
    }

    if (isCancelled()) return {};

    // 在锁外快速补齐结果条目的真实文件大小与修改时间（空查询分类浏览按最近修改时间倒序，复刻截图 2！）
    PopulateMetadata(results, parsed.isEmpty);
    if (results.size() > maxResults) {
        results.resize(maxResults);
    }
    return results;
}
