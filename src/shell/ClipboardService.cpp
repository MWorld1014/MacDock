#include "pch.h"

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/ClipboardService.h"

namespace {

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;
using winrt::Windows::Data::Json::JsonValueType;

constexpr wchar_t kClipboardListenerClass[] = L"MacDockClipboardListenerWnd";

std::wstring ClipboardDir() {
    return Str::LocalDataDir() + L"\\clipboard";
}

std::wstring ClipboardHistoryPath() {
    return ClipboardDir() + L"\\history.json";
}

std::wstring FormatBytesFriendly(uint64_t bytes) {
    wchar_t buf[64]{};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.0f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::wstring MakeTimeBadgeNow() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32]{};
    swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
    return buf;
}

std::wstring CollapseSingleLine(const std::wstring& s, size_t maxLen) {
    std::wstring out;
    out.reserve(std::min(s.size(), maxLen + 4));
    bool lastSpace = true;
    for (wchar_t ch : s) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
        if (iswspace(ch)) {
            if (!lastSpace) {
                out.push_back(L' ');
                lastSpace = true;
            }
        } else {
            out.push_back(ch);
            lastSpace = false;
        }
        if (out.size() >= maxLen) break;
    }
    while (!out.empty() && iswspace(out.back())) out.pop_back();
    return out;
}

uint64_t HashBytesFnv64(const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::wstring ReadJsonStr(const JsonObject& obj, const wchar_t* k, const std::wstring& def = L"") {
    if (!obj.HasKey(k)) return def;
    const auto v = obj.Lookup(k);
    if (v.ValueType() == JsonValueType::String) return std::wstring(v.GetString());
    return def;
}

bool IsClipboardContentSensitiveLocked() {
    static const UINT cfExcludeMonitor =
        RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static const UINT cfCanIncludeHistory =
        RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    static const UINT cfViewerIgnore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");

    if (cfExcludeMonitor != 0 && IsClipboardFormatAvailable(cfExcludeMonitor)) {
        return true;
    }
    if (cfViewerIgnore != 0 && IsClipboardFormatAvailable(cfViewerIgnore)) {
        return true;
    }
    if (cfCanIncludeHistory != 0 && IsClipboardFormatAvailable(cfCanIncludeHistory)) {
        bool exclude = false;
        if (HANDLE h = GetClipboardData(cfCanIncludeHistory)) {
            const SIZE_T sz = GlobalSize(h);
            if (sz >= sizeof(DWORD)) {
                if (const auto* pVal = static_cast<const DWORD*>(GlobalLock(h))) {
                    if (*pVal == 0) exclude = true;
                    GlobalUnlock(h);
                }
            }
        }
        if (exclude) return true;
    }
    return false;
}

void CleanupEvictedClipboardItemsLocked(
    const std::vector<clipboard_logic::ClipboardItem>& liveItems,
    const std::vector<clipboard_logic::ClipboardItem>& evicted,
    std::unordered_map<std::wstring, IconBitmap>& thumbCache) {
    for (const auto& old : evicted) {
        thumbCache.erase(old.id);
        if (!old.imageCachePath.empty() && old.filePaths.empty()) {
            bool stillReferenced = false;
            for (const auto& cur : liveItems) {
                if (!cur.imageCachePath.empty() &&
                    _wcsicmp(cur.imageCachePath.c_str(), old.imageCachePath.c_str()) == 0) {
                    stillReferenced = true;
                    break;
                }
            }
            if (!stillReferenced) {
                DeleteFileW(old.imageCachePath.c_str());
            }
        }
    }
}

}  // namespace

ClipboardService::~ClipboardService() {
    Shutdown();
}

void ClipboardService::Initialize(HINSTANCE hInst, ChangeCallback onChanged) {
    Shutdown();
    m_onChanged = std::move(onChanged);
    LoadFromDisk();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.lpfnWndProc = &ClipboardService::WndProc;
    wc.lpszClassName = kClipboardListenerClass;
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(0, kClipboardListenerClass, L"MacDockClipboardListener", 0,
                             0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, this);
    if (m_hwnd) {
        AddClipboardFormatListener(m_hwnd);
    }
}

void ClipboardService::Shutdown() {
    if (m_hwnd) {
        RemoveClipboardFormatListener(m_hwnd);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
}

LRESULT CALLBACK ClipboardService::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ClipboardService* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<ClipboardService*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ClipboardService*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ClipboardService::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLIPBOARDUPDATE) {
        const DWORD seq = GetClipboardSequenceNumber();
        if (m_ignoreNextSeq != 0 && seq == m_ignoreNextSeq) {
            m_ignoreNextSeq = 0;
            return 0;
        }
        CaptureCurrentClipboard();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool ClipboardService::SaveBitmapAsPngFile(HBITMAP hbm, std::wstring& outPath, int& outW, int& outH) {
    if (!hbm) return false;
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICBitmap> wicBmp;
    if (FAILED(wic->CreateBitmapFromHBITMAP(hbm, nullptr, WICBitmapIgnoreAlpha, wicBmp.put()))) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(wicBmp->GetSize(&w, &h)) || w == 0 || h == 0) return false;
    outW = static_cast<int>(w);
    outH = static_cast<int>(h);

    const std::wstring dir = ClipboardDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const uint64_t nowMs = GetTickCount64();
    outPath = dir + L"\\clip_" + std::to_wstring(nowMs) + L"_" + std::to_wstring(w) + L"x" + std::to_wstring(h) + L".png";

    winrt::com_ptr<IWICStream> stream;
    winrt::com_ptr<IWICBitmapEncoder> enc;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    auto failAndCleanup = [&]() -> bool {
        frame = nullptr;
        enc = nullptr;
        stream = nullptr;
        if (!outPath.empty()) {
            DeleteFileW(outPath.c_str());
            outPath.clear();
        }
        return false;
    };
    if (FAILED(wic->CreateStream(stream.put())) ||
        FAILED(stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.put())) ||
        FAILED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(frame.put(), nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h))) {
        return failAndCleanup();
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&pf);
    if (FAILED(frame->WriteSource(wicBmp.get(), nullptr)) ||
        FAILED(frame->Commit()) || FAILED(enc->Commit())) {
        return failAndCleanup();
    }
    return true;
}

void ClipboardService::CaptureCurrentClipboard() {
    if (!OpenClipboard(m_hwnd)) return;

    // 尊重 Windows 剪贴板隐私标记（密码管理器 / 隐私输入框），绝不将敏感凭据明文采集或落盘
    if (IsClipboardContentSensitiveLocked()) {
        CloseClipboard();
        return;
    }

    std::vector<std::wstring> dropPaths;
    HBITMAP copiedBmp = nullptr;
    std::wstring clipText;

    if (IsClipboardFormatAvailable(CF_HDROP)) {
        if (HDROP hDrop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) {
            const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            const UINT cap = std::min<UINT>(count, 32);
            for (UINT i = 0; i < cap; ++i) {
                const UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len == 0 || len > 2048) continue;
                std::wstring p(len + 1, L'\0');
                if (DragQueryFileW(hDrop, i, p.data(), len + 1) > 0) {
                    p.resize(wcslen(p.c_str()));
                    if (!p.empty()) dropPaths.push_back(std::move(p));
                }
            }
        }
    } else {
        // UX-12：从 Excel / Word / 浏览器复制单元格或富文本时，系统剪贴板会同时放入 CF_UNICODETEXT 与 CF_BITMAP 预览图；
        // 必须优先采集非空文本，仅在无文本时才作为纯截图/位图保存，防止文字复制被劫持成 PNG 图片！
        if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                const size_t maxChars = std::min<size_t>(65536, GlobalSize(h) / sizeof(wchar_t));
                if (maxChars > 0) {
                    if (const auto* txt = static_cast<const wchar_t*>(GlobalLock(h))) {
                        const size_t n = wcsnlen(txt, maxChars);
                        clipText.assign(txt, n);
                        GlobalUnlock(h);
                    }
                }
            }
        }
        const bool hasNonWhitespaceText = std::any_of(clipText.begin(), clipText.end(), [](wchar_t ch) {
            return ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n';
        });
        if (!hasNonWhitespaceText) {
            clipText.clear();
            if (IsClipboardFormatAvailable(CF_BITMAP)) {
                if (HANDLE h = GetClipboardData(CF_BITMAP)) {
                    copiedBmp = static_cast<HBITMAP>(CopyImage(h, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
                }
            }
        }
    }
    CloseClipboard();

    if (!dropPaths.empty()) {
        AddDroppedFiles(dropPaths);
        return;
    }

    const uint64_t nowMs = GetTickCount64();
    const std::wstring timeStr = MakeTimeBadgeNow();

    if (copiedBmp) {
        std::wstring pngPath;
        int iw = 0, ih = 0;
        const bool saved = SaveBitmapAsPngFile(copiedBmp, pngPath, iw, ih);
        DIBSECTION ds{};
        uint64_t pixHash = nowMs;
        if (GetObjectW(copiedBmp, sizeof(ds), &ds) > 0 && ds.dsBm.bmBits) {
            const size_t sampleBytes = std::min<size_t>(
                static_cast<size_t>(std::abs(ds.dsBm.bmWidthBytes)) * std::abs(ds.dsBm.bmHeight), 65536);
            pixHash = HashBytesFnv64(ds.dsBm.bmBits, sampleBytes) ^ (static_cast<uint64_t>(iw) << 32) ^ ih;
        }
        DeleteObject(copiedBmp);
        if (!saved || pngPath.empty()) return;

        clipboard_logic::ClipboardItem item;
        item.id = L"cb_img_" + std::to_wstring(nowMs);
        item.category = clipboard_logic::ClipboardCategory::Image;
        item.imageCachePath = pngPath;
        item.title = L"剪贴板截图 (" + std::to_wstring(iw) + L"×" + std::to_wstring(ih) + L")";
        item.subtitle = L"图片 · " + timeStr;
        item.signature = L"img:" + std::to_wstring(pixHash);
        item.timestampMs = nowMs;

        {
            std::lock_guard<std::mutex> lk(m_mutex);
            const auto evicted = clipboard_logic::UpsertClipboardItem(m_items, std::move(item), 80);
            CleanupEvictedClipboardItemsLocked(m_items, evicted, m_thumbCache);
            ++m_revision;
        }
        SaveToDisk();
        NotifyChanged();
        return;
    }

    const std::wstring trimmed = clipboard_logic::TrimCopy(clipText);
    if (trimmed.empty()) return;

    const auto cat = clipboard_logic::ClassifyTextCategory(trimmed);
    clipboard_logic::ClipboardItem item;
    item.id = L"cb_txt_" + std::to_wstring(nowMs);
    item.category = cat;
    item.text = (clipText.size() > 16384) ? clipText.substr(0, 16384) : clipText;
    item.title = CollapseSingleLine(trimmed, 72);
    item.subtitle = std::wstring(clipboard_logic::CategoryLabel(cat)) + L" · " +
                    std::to_wstring(trimmed.size()) + L" 字 · " + timeStr;
    item.signature = clipboard_logic::CategoryKey(cat) + L":" +
                     std::to_wstring(HashBytesFnv64(trimmed.data(), trimmed.size() * sizeof(wchar_t)));
    item.timestampMs = nowMs;

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        const auto evicted = clipboard_logic::UpsertClipboardItem(m_items, std::move(item), 80);
        CleanupEvictedClipboardItemsLocked(m_items, evicted, m_thumbCache);
        ++m_revision;
    }
    SaveToDisk();
    NotifyChanged();
}

void ClipboardService::AddDroppedFiles(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    const auto cat = clipboard_logic::ClassifyFilesCategory(paths);
    const uint64_t nowMs = GetTickCount64();

    uint64_t totalBytes = 0;
    std::wstring sig = clipboard_logic::CategoryKey(cat) + L":";
    for (const auto& p : paths) {
        sig += clipboard_logic::ToLowerCopy(p) + L"|";
        std::error_code ec;
        if (std::filesystem::is_regular_file(std::filesystem::path(p), ec)) {
            totalBytes += std::filesystem::file_size(std::filesystem::path(p), ec);
        }
    }

    std::wstring firstName = std::filesystem::path(paths[0]).filename().wstring();
    if (firstName.empty()) firstName = paths[0];

    clipboard_logic::ClipboardItem item;
    item.id = L"cb_file_" + std::to_wstring(nowMs);
    item.category = cat;
    item.filePaths = paths;
    if (cat == clipboard_logic::ClipboardCategory::Image && !paths.empty()) {
        item.imageCachePath = paths[0];
    }
    item.title = (paths.size() == 1)
                     ? firstName
                     : (firstName + L" 等 " + std::to_wstring(paths.size()) + L" 项");
    item.subtitle = std::wstring(clipboard_logic::CategoryLabel(cat)) +
                    (totalBytes > 0 ? (L" · " + FormatBytesFriendly(totalBytes)) : L"") +
                    L" · " + MakeTimeBadgeNow();
    item.signature = sig;
    item.timestampMs = nowMs;

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        const auto evicted = clipboard_logic::UpsertClipboardItem(m_items, std::move(item), 80);
        CleanupEvictedClipboardItemsLocked(m_items, evicted, m_thumbCache);
        ++m_revision;
    }
    SaveToDisk();
    NotifyChanged();
}

std::vector<clipboard_logic::ClipboardItem> ClipboardService::Items(clipboard_logic::ClipboardCategory cat) const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return clipboard_logic::FilterClipboardItems(m_items, cat);
}

size_t ClipboardService::TotalCount() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_items.size();
}

bool ClipboardService::WriteTextToClipboard(const std::wstring& text) {
    if (!OpenClipboard(m_hwnd)) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (hMem) {
        if (void* p = GlobalLock(hMem)) {
            std::memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hMem);
            ok = (SetClipboardData(CF_UNICODETEXT, hMem) != nullptr);
        }
        if (!ok) GlobalFree(hMem);
    }
    m_ignoreNextSeq = GetClipboardSequenceNumber();
    CloseClipboard();
    return ok;
}

bool ClipboardService::WriteFilesToClipboardDrop(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return false;
    size_t chars = 1;  // 末尾双 '\0'
    for (const auto& p : paths) chars += p.size() + 1;
    const size_t totalBytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);

    if (!OpenClipboard(m_hwnd)) return false;
    EmptyClipboard();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
    bool ok = false;
    if (hMem) {
        if (auto* df = static_cast<DROPFILES*>(GlobalLock(hMem))) {
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            auto* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
            for (const auto& p : paths) {
                std::memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
                dst += p.size() + 1;
            }
            *dst = L'\0';
            GlobalUnlock(hMem);
            ok = (SetClipboardData(CF_HDROP, hMem) != nullptr);
        }
        if (!ok) GlobalFree(hMem);
    }
    m_ignoreNextSeq = GetClipboardSequenceNumber();
    CloseClipboard();
    return ok;
}

bool ClipboardService::WriteImageFileToClipboardDib(const std::wstring& imagePath) {
    if (imagePath.empty()) return false;
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapDecoder> dec;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateDecoderFromFilename(imagePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnLoad, dec.put())) ||
        FAILED(dec->GetFrame(0, frame.put())) ||
        FAILED(wic->CreateFormatConverter(conv.put())) ||
        FAILED(conv->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0) return false;

    const size_t stride = static_cast<size_t>(w) * 4;
    std::vector<uint8_t> topDown(stride * h);
    if (FAILED(conv->CopyPixels(nullptr, static_cast<UINT>(stride),
                                static_cast<UINT>(topDown.size()), topDown.data()))) {
        return false;
    }

    const size_t dibBytes = sizeof(BITMAPINFOHEADER) + topDown.size();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, dibBytes);
    if (!hMem) return false;

    auto* hdr = static_cast<BITMAPINFOHEADER*>(GlobalLock(hMem));
    if (!hdr) {
        GlobalFree(hMem);
        return false;
    }
    ZeroMemory(hdr, sizeof(BITMAPINFOHEADER));
    hdr->biSize = sizeof(BITMAPINFOHEADER);
    hdr->biWidth = static_cast<LONG>(w);
    hdr->biHeight = static_cast<LONG>(h);  // 标准自底向上 DIB 兼容所有微信/QQ/PS/浏览器粘贴！
    hdr->biPlanes = 1;
    hdr->biBitCount = 32;
    hdr->biCompression = BI_RGB;
    hdr->biSizeImage = static_cast<DWORD>(topDown.size());
    auto* dst = reinterpret_cast<uint8_t*>(hdr + 1);
    for (UINT y = 0; y < h; ++y) {
        std::memcpy(dst + static_cast<size_t>(h - 1 - y) * stride,
                    topDown.data() + static_cast<size_t>(y) * stride, stride);
    }
    GlobalUnlock(hMem);

    if (!OpenClipboard(m_hwnd)) {
        GlobalFree(hMem);
        return false;
    }
    EmptyClipboard();
    const bool ok = (SetClipboardData(CF_DIB, hMem) != nullptr);
    if (!ok) GlobalFree(hMem);
    m_ignoreNextSeq = GetClipboardSequenceNumber();
    CloseClipboard();
    return ok;
}

bool ClipboardService::CopyItemToClipboard(const std::wstring& itemId) {
    clipboard_logic::ClipboardItem target;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (const auto& it : m_items) {
            if (it.id == itemId) {
                target = it;
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    if (!target.filePaths.empty()) {
        if (target.category == clipboard_logic::ClipboardCategory::Image && target.filePaths.size() == 1) {
            // 图片文件优先以 CF_DIB 回写，若失败回退 CF_HDROP
            if (WriteImageFileToClipboardDib(target.filePaths[0])) return true;
        }
        return WriteFilesToClipboardDrop(target.filePaths);
    }
    if (target.category == clipboard_logic::ClipboardCategory::Image && !target.imageCachePath.empty()) {
        return WriteImageFileToClipboardDib(target.imageCachePath);
    }
    if (!target.text.empty()) {
        return WriteTextToClipboard(target.text);
    }
    return false;
}

bool ClipboardService::OpenItem(const std::wstring& itemId) {
    clipboard_logic::ClipboardItem target;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (const auto& it : m_items) {
            if (it.id == itemId) {
                target = it;
                found = true;
                break;
            }
        }
    }
    if (!found) return false;

    if (target.category == clipboard_logic::ClipboardCategory::Link && !target.text.empty()) {
        std::wstring url = clipboard_logic::TrimCopy(target.text);
        const std::wstring low = clipboard_logic::ToLowerCopy(url);
        if (low.rfind(L"www.", 0) == 0) url = L"https://" + url;
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    if (!target.filePaths.empty()) {
        ShellExecuteW(nullptr, L"open", target.filePaths[0].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    if (!target.imageCachePath.empty()) {
        ShellExecuteW(nullptr, L"open", target.imageCachePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    return CopyItemToClipboard(itemId);
}

void ClipboardService::TogglePin(const std::wstring& itemId) {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto& it : m_items) {
            if (it.id == itemId) {
                it.pinned = !it.pinned;
                break;
            }
        }
        std::stable_sort(m_items.begin(), m_items.end(),
                         [](const clipboard_logic::ClipboardItem& a, const clipboard_logic::ClipboardItem& b) {
                             if (a.pinned != b.pinned) return a.pinned > b.pinned;
                             return a.timestampMs > b.timestampMs;
                         });
        ++m_revision;
    }
    SaveToDisk();
    NotifyChanged();
}

void ClipboardService::RemoveItem(const std::wstring& itemId) {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto it = m_items.begin(); it != m_items.end(); ++it) {
            if (it->id == itemId) {
                if (!it->imageCachePath.empty() && it->filePaths.empty()) {
                    DeleteFileW(it->imageCachePath.c_str());
                }
                m_thumbCache.erase(it->id);
                m_items.erase(it);
                ++m_revision;
                break;
            }
        }
    }
    SaveToDisk();
    NotifyChanged();
}

void ClipboardService::ClearCategory(clipboard_logic::ClipboardCategory cat) {
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto it = m_items.begin(); it != m_items.end();) {
            const bool match = (cat == clipboard_logic::ClipboardCategory::All || it->category == cat);
            if (match && !it->pinned) {
                if (!it->imageCachePath.empty() && it->filePaths.empty()) {
                    DeleteFileW(it->imageCachePath.c_str());
                }
                m_thumbCache.erase(it->id);
                it = m_items.erase(it);
            } else {
                ++it;
            }
        }
        ++m_revision;
    }
    SaveToDisk();
    NotifyChanged();
}

IconBitmap ClipboardService::GetThumbnailForItem(const clipboard_logic::ClipboardItem& item) {
    if (item.imageCachePath.empty()) return {};
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (auto it = m_thumbCache.find(item.id); it != m_thumbCache.end()) {
            return it->second;
        }
    }

    IconBitmap bmp;
    winrt::com_ptr<IWICImagingFactory> wic;
    winrt::com_ptr<IWICBitmapDecoder> dec;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()))) &&
        SUCCEEDED(wic->CreateDecoderFromFilename(item.imageCachePath.c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnLoad, dec.put())) &&
        SUCCEEDED(dec->GetFrame(0, frame.put()))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0) {
            constexpr UINT kMaxThumb = 128;
            const double sc = std::min(1.0, static_cast<double>(kMaxThumb) / static_cast<double>(std::max(w, h)));
            const UINT tw = std::max<UINT>(1, static_cast<UINT>(std::lround(w * sc)));
            const UINT th = std::max<UINT>(1, static_cast<UINT>(std::lround(h * sc)));
            winrt::com_ptr<IWICBitmapScaler> scaler;
            winrt::com_ptr<IWICFormatConverter> conv;
            if (SUCCEEDED(wic->CreateBitmapScaler(scaler.put())) &&
                SUCCEEDED(scaler->Initialize(frame.get(), tw, th, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(wic->CreateFormatConverter(conv.put())) &&
                SUCCEEDED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA,
                                           WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                bmp.width = static_cast<int>(tw);
                bmp.height = static_cast<int>(th);
                bmp.bgra.resize(static_cast<size_t>(tw) * th * 4);
                if (FAILED(conv->CopyPixels(nullptr, tw * 4, static_cast<UINT>(bmp.bgra.size()), bmp.bgra.data()))) {
                    bmp = {};
                }
            }
        }
    }

    if (!bmp.Empty()) {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_thumbCache[item.id] = bmp;
    }
    return bmp;
}

void ClipboardService::LoadFromDisk() {
    std::ifstream ifs(std::filesystem::path(ClipboardHistoryPath()), std::ios::binary);
    if (!ifs.is_open()) return;
    std::string utf8((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (utf8.empty()) return;

    JsonObject root{nullptr};
    if (!JsonObject::TryParse(Str::FromUtf8(utf8), root) || !root.HasKey(L"items")) return;
    const auto arrVal = root.Lookup(L"items");
    if (arrVal.ValueType() != JsonValueType::Array) return;

    std::lock_guard<std::mutex> lk(m_mutex);
    m_items.clear();
    for (const auto& elem : arrVal.GetArray()) {
        if (elem.ValueType() != JsonValueType::Object) continue;
        const auto o = elem.GetObject();
        clipboard_logic::ClipboardItem it;
        it.id = ReadJsonStr(o, L"id");
        it.category = clipboard_logic::ParseCategoryKey(ReadJsonStr(o, L"category", L"text"));
        it.text = ReadJsonStr(o, L"text");
        it.imageCachePath = ReadJsonStr(o, L"imageCachePath");
        it.title = ReadJsonStr(o, L"title");
        it.subtitle = ReadJsonStr(o, L"subtitle");
        it.signature = ReadJsonStr(o, L"signature");
        if (o.HasKey(L"pinned") && o.Lookup(L"pinned").ValueType() == JsonValueType::Boolean) {
            it.pinned = o.Lookup(L"pinned").GetBoolean();
        }
        if (o.HasKey(L"timestampMs") && o.Lookup(L"timestampMs").ValueType() == JsonValueType::Number) {
            it.timestampMs = static_cast<uint64_t>(o.Lookup(L"timestampMs").GetNumber());
        }
        if (o.HasKey(L"filePaths") && o.Lookup(L"filePaths").ValueType() == JsonValueType::Array) {
            for (const auto& fp : o.Lookup(L"filePaths").GetArray()) {
                if (fp.ValueType() == JsonValueType::String) {
                    it.filePaths.push_back(std::wstring(fp.GetString()));
                }
            }
        }
        if (!it.id.empty()) m_items.push_back(std::move(it));
    }
}

void ClipboardService::SaveToDisk() const {
    JsonArray arr;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (const auto& it : m_items) {
            JsonObject o;
            o.Insert(L"id", JsonValue::CreateStringValue(it.id));
            o.Insert(L"category", JsonValue::CreateStringValue(clipboard_logic::CategoryKey(it.category)));
            o.Insert(L"text", JsonValue::CreateStringValue(it.text));
            o.Insert(L"imageCachePath", JsonValue::CreateStringValue(it.imageCachePath));
            o.Insert(L"title", JsonValue::CreateStringValue(it.title));
            o.Insert(L"subtitle", JsonValue::CreateStringValue(it.subtitle));
            o.Insert(L"signature", JsonValue::CreateStringValue(it.signature));
            o.Insert(L"pinned", JsonValue::CreateBooleanValue(it.pinned));
            o.Insert(L"timestampMs", JsonValue::CreateNumberValue(static_cast<double>(it.timestampMs)));
            JsonArray fps;
            for (const auto& p : it.filePaths) fps.Append(JsonValue::CreateStringValue(p));
            o.Insert(L"filePaths", fps);
            arr.Append(o);
        }
    }
    JsonObject root;
    root.Insert(L"items", arr);

    const std::wstring dir = ClipboardDir();
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    const std::string out = Str::ToUtf8(std::wstring(root.Stringify()));
    const std::wstring targetPath = ClipboardHistoryPath();
    const std::wstring tmpPath = targetPath + L".tmp." + std::to_wstring(GetCurrentThreadId());
    bool writeOk = false;
    {
        std::ofstream ofs(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(out.data(), static_cast<std::streamsize>(out.size()));
            ofs.flush();
            writeOk = ofs.good();
        }
    }
    if (writeOk) {
        if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(tmpPath.c_str());
            }
        }
    } else {
        DeleteFileW(tmpPath.c_str());
    }
}

void ClipboardService::NotifyChanged() {
    if (m_onChanged) m_onChanged();
}
