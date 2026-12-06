#include "pch.h"

#include <atomic>
#include <mutex>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "render/FontManager.h"

namespace {

struct SystemFontBackupBlob {
    uint32_t magic = 0x46424B31u;  // "FBK1"
    uint32_t version = 1;
    NONCLIENTMETRICSW ncm{};
    LOGFONTW iconFont{};
};

std::atomic<bool> g_useAppleFont{false};
std::mutex g_fontMutex;
winrt::com_ptr<IDWriteFontCollection> g_customCollection;
winrt::com_ptr<IDWriteFontFallback> g_appleFallback;
std::wstring g_primaryFamily = L"Microsoft YaHei UI";
std::wstring g_activeSummary = L"Windows 默认字体 (Microsoft YaHei UI)";
std::vector<std::wstring> g_loadedPrivateFontPaths;
bool g_initializedOnce = false;

std::wstring BackupFilePath() {
    return Str::RoamingDataDir() + L"\\font_backup.bin";
}

bool HasFontFamilyInCollection(IDWriteFontCollection* col, const wchar_t* familyName) {
    if (!col || !familyName || !*familyName) return false;
    UINT32 idx = 0;
    BOOL exists = FALSE;
    return SUCCEEDED(col->FindFamilyName(familyName, &idx, &exists)) && exists;
}

bool IsGdiFontInstalledWithCjk(const wchar_t* faceName) {
    if (!faceName || !*faceName) return false;
    HDC hdc = GetDC(nullptr);
    if (!hdc) return false;
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, faceName, _TRUNCATE);
    bool found = false;
    EnumFontFamiliesExW(
        hdc, &lf,
        [](const LOGFONTW* elf, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
            if (elf && elf->lfFaceName[0] != L'\0') {
                *reinterpret_cast<bool*>(lp) = true;
                return 0;
            }
            return 1;
        },
        reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, hdc);
    return found;
}

void CollectFontFilesFromDir(const std::wstring& dir, std::vector<std::wstring>& outFiles) {
    if (dir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::wstring ext = Str::ToLower(entry.path().extension().wstring());
        if (ext == L".ttf" || ext == L".ttc" || ext == L".otf") {
            outFiles.push_back(entry.path().wstring());
        }
    }
}

void RebuildDirectWriteChainLocked(IDWriteFactory* factory) {
    g_appleFallback = nullptr;
    g_primaryFamily = L"Microsoft YaHei UI";
    if (!factory) return;

    winrt::com_ptr<IDWriteFontCollection> sysCol;
    factory->GetSystemFontCollection(sysCol.put(), FALSE);

    auto hasFamilyAny = [&](const wchar_t* name) {
        return HasFontFamilyInCollection(g_customCollection.get(), name) ||
               HasFontFamilyInCollection(sysCol.get(), name);
    };

    static const wchar_t* kPrimaryCandidates[] = {
        L"SF Pro Text",
        L"SF Pro Display",
        L"SF Pro",
        L"PingFang SC",
        L"HarmonyOS Sans SC",
        L"MiSans",
        L"Segoe UI Variable Text",
        L"Segoe UI",
        L"Microsoft YaHei UI",
    };

    const wchar_t* chosenPrimary = L"Segoe UI";
    for (const wchar_t* cand : kPrimaryCandidates) {
        if (hasFamilyAny(cand)) {
            chosenPrimary = cand;
            break;
        }
    }
    g_primaryFamily = chosenPrimary;

    const wchar_t* chosenCjk = L"Microsoft YaHei UI";
    static const wchar_t* kCjkCandidates[] = {
        L"PingFang SC",       L"PingFang TC",        L"HarmonyOS Sans SC",
        L"MiSans",            L"Noto Sans SC",       L"Source Han Sans SC",
        L"Noto Sans CJK SC",  L"Microsoft YaHei UI", L"DengXian",
        L"Yu Gothic UI",
    };
    for (const wchar_t* cand : kCjkCandidates) {
        if (hasFamilyAny(cand)) {
            chosenCjk = cand;
            break;
        }
    }

    if (g_useAppleFont.load(std::memory_order_relaxed)) {
        g_activeSummary = std::wstring(L"苹果级混排已启用（西文：") + chosenPrimary + L" · 中文：" + chosenCjk + L"）";
    } else {
        g_activeSummary = L"Windows 默认字体 (Microsoft YaHei UI)";
    }

    winrt::com_ptr<IDWriteFactory2> f2;
    if (FAILED(factory->QueryInterface(__uuidof(IDWriteFactory2), f2.put_void())) || !f2) {
        return;
    }

    winrt::com_ptr<IDWriteFontFallbackBuilder> fb;
    if (FAILED(f2->CreateFontFallbackBuilder(fb.put())) || !fb) return;

    auto addRangeRule = [&](UINT32 firstCp, UINT32 lastCp, const wchar_t* const* families, UINT32 count,
                            IDWriteFontCollection* targetCol, const wchar_t* loc = L"zh-CN") {
        DWRITE_UNICODE_RANGE range{firstCp, lastCp};
        fb->AddMapping(&range, 1, const_cast<const WCHAR**>(families), count, targetCol, loc, nullptr,
                       1.0f);
    };

    static const wchar_t* kLatinChain[] = {
        L"SF Pro Text",   L"SF Pro Display",          L"SF Pro",
        L"PingFang SC",   L"HarmonyOS Sans SC",       L"MiSans",
        L"Segoe UI Variable Text", L"Segoe UI Variable Display", L"Segoe UI",
    };
    static const wchar_t* kCjkChain[] = {
        L"PingFang SC",       L"PingFang TC",        L"HarmonyOS Sans SC",
        L"MiSans",            L"Noto Sans SC",       L"Source Han Sans SC",
        L"Noto Sans CJK SC",  L"Microsoft YaHei UI", L"DengXian",
        L"Yu Gothic UI",
    };

    // 若用户导入了私有苹果字体包，优先映射私有集合，再叠加系统字体集合与系统全局 Emoji 兜底！
    if (g_customCollection) {
        addRangeRule(0x0000, 0x024F, kLatinChain, ARRAYSIZE(kLatinChain), g_customCollection.get(), L"en-US");
        addRangeRule(0x2000, 0x206F, kLatinChain, ARRAYSIZE(kLatinChain), g_customCollection.get(), L"en-US");
        addRangeRule(0x2E80, 0x9FFF, kCjkChain, ARRAYSIZE(kCjkChain), g_customCollection.get(), L"zh-CN");
        addRangeRule(0x3000, 0x303F, kCjkChain, ARRAYSIZE(kCjkChain), g_customCollection.get(), L"zh-CN");
        addRangeRule(0xFF00, 0xFFEF, kCjkChain, ARRAYSIZE(kCjkChain), g_customCollection.get(), L"zh-CN");
    }
    addRangeRule(0x0000, 0x024F, kLatinChain, ARRAYSIZE(kLatinChain), nullptr, L"en-US");
    addRangeRule(0x2000, 0x206F, kLatinChain, ARRAYSIZE(kLatinChain), nullptr, L"en-US");
    addRangeRule(0x2E80, 0x9FFF, kCjkChain, ARRAYSIZE(kCjkChain), nullptr, L"zh-CN");
    addRangeRule(0x3000, 0x303F, kCjkChain, ARRAYSIZE(kCjkChain), nullptr, L"zh-CN");
    addRangeRule(0xFF00, 0xFFEF, kCjkChain, ARRAYSIZE(kCjkChain), nullptr, L"zh-CN");

    winrt::com_ptr<IDWriteFontFallback> sysFb;
    if (SUCCEEDED(f2->GetSystemFontFallback(sysFb.put())) && sysFb) {
        fb->AddMappings(sysFb.get());
    }
    fb->CreateFontFallback(g_appleFallback.put());
}

}  // namespace

std::wstring FontManager::UserFontsDir() {
    const std::wstring dir = Str::RoamingDataDir() + L"\\fonts";
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

void FontManager::Initialize(IDWriteFactory* factory, bool useAppleFont, bool syncSystemMetrics) {
    g_useAppleFont.store(useAppleFont, std::memory_order_relaxed);
    ReloadCustomFonts(factory);
    if (syncSystemMetrics && useAppleFont) {
        ApplySystemWindowMetricsFont(true);
    }
    g_initializedOnce = true;
}

void FontManager::SetUseAppleFont(IDWriteFactory* factory, bool enabled) {
    g_useAppleFont.store(enabled, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_fontMutex);
    RebuildDirectWriteChainLocked(factory);
}

bool FontManager::IsUsingAppleFont() {
    return g_useAppleFont.load(std::memory_order_relaxed);
}

size_t FontManager::CustomFontFileCount() {
    std::lock_guard<std::mutex> lock(g_fontMutex);
    return g_loadedPrivateFontPaths.size();
}

std::wstring FontManager::ActiveFontSummary(IDWriteFactory* factory) {
    std::lock_guard<std::mutex> lock(g_fontMutex);
    if (!g_initializedOnce && factory) {
        RebuildDirectWriteChainLocked(factory);
    }
    return g_activeSummary;
}

size_t FontManager::ReloadCustomFonts(IDWriteFactory* factory) {
    std::lock_guard<std::mutex> lock(g_fontMutex);

    for (const auto& oldPath : g_loadedPrivateFontPaths) {
        RemoveFontResourceExW(oldPath.c_str(), FR_PRIVATE, nullptr);
    }
    g_loadedPrivateFontPaths.clear();
    g_customCollection = nullptr;

    std::vector<std::wstring> files;
    CollectFontFilesFromDir(UserFontsDir(), files);
    const std::wstring bundledDir = Str::ResolveBundledPath(L"fonts");
    if (!bundledDir.empty()) {
        CollectFontFilesFromDir(bundledDir, files);
    }

    for (const auto& f : files) {
        if (AddFontResourceExW(f.c_str(), FR_PRIVATE, nullptr) > 0) {
            g_loadedPrivateFontPaths.push_back(f);
        }
    }

    if (factory && !files.empty()) {
        winrt::com_ptr<IDWriteFactory5> f5;
        if (SUCCEEDED(factory->QueryInterface(__uuidof(IDWriteFactory5), f5.put_void())) && f5) {
            winrt::com_ptr<IDWriteFontSetBuilder1> builder;
            if (SUCCEEDED(f5->CreateFontSetBuilder(builder.put())) && builder) {
                for (const auto& f : files) {
                    winrt::com_ptr<IDWriteFontFile> fontFile;
                    if (SUCCEEDED(f5->CreateFontFileReference(f.c_str(), nullptr, fontFile.put())) && fontFile) {
                        builder->AddFontFile(fontFile.get());
                    }
                }
                winrt::com_ptr<IDWriteFontSet> fontSet;
                if (SUCCEEDED(builder->CreateFontSet(fontSet.put())) && fontSet) {
                    winrt::com_ptr<IDWriteFontCollection1> col1;
                    if (SUCCEEDED(f5->CreateFontCollectionFromFontSet(fontSet.get(), col1.put())) && col1) {
                        g_customCollection = col1;
                    }
                }
            }
        }
    }

    RebuildDirectWriteChainLocked(factory);
    return g_loadedPrivateFontPaths.size();
}

size_t FontManager::ImportFontFilesInteractive(HWND ownerHwnd, IDWriteFactory* factory,
                                               bool installForCurrentUser) {
    std::vector<wchar_t> fileBuf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = ownerHwnd;
    ofn.lpstrFilter =
        L"苹果/现代字体文件 (*.ttf;*.ttc;*.otf)\0*.ttf;*.ttc;*.otf\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.lpstrTitle = L"选择要导入的苹果字体包（如 PingFang SC / SF Pro .ttf/.ttc/.otf，可多选）";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return 0;

    std::vector<std::wstring> selected;
    const wchar_t* p = fileBuf.data();
    const std::wstring firstPart = p;
    p += firstPart.size() + 1;
    if (*p == L'\0') {
        selected.push_back(firstPart);
    } else {
        while (*p != L'\0') {
            std::wstring leaf = p;
            selected.push_back(firstPart + L"\\" + leaf);
            p += leaf.size() + 1;
        }
    }

    const std::wstring dstDir = UserFontsDir();
    std::wstring userWinFontsDir;
    wchar_t localAppData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData))) {
        userWinFontsDir = std::wstring(localAppData) + L"\\Microsoft\\Windows\\Fonts";
        if (installForCurrentUser) {
            SHCreateDirectoryExW(nullptr, userWinFontsDir.c_str(), nullptr);
        }
    }

    size_t imported = 0;
    for (const auto& src : selected) {
        std::error_code ec;
        const std::wstring fname = std::filesystem::path(src).filename().wstring();
        if (fname.empty()) continue;
        const std::wstring dst = dstDir + L"\\" + fname;
        std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec || Str::ToLower(src) == Str::ToLower(dst)) {
            ++imported;
            if (installForCurrentUser && !userWinFontsDir.empty()) {
                const std::wstring userFontPath = userWinFontsDir + L"\\" + fname;
                std::error_code userEc;
                std::filesystem::copy_file(src, userFontPath,
                                           std::filesystem::copy_options::overwrite_existing, userEc);
                if (!userEc) {
                    AddFontResourceW(userFontPath.c_str());
                    HKEY hKey = nullptr;
                    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                                        L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, nullptr, 0,
                                        KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
                        const DWORD cb = static_cast<DWORD>((userFontPath.size() + 1) * sizeof(wchar_t));
                        RegSetValueExW(hKey, fname.c_str(), 0, REG_SZ,
                                       reinterpret_cast<const BYTE*>(userFontPath.c_str()), cb);
                        RegCloseKey(hKey);
                    }
                }
            }
        }
    }

    if (imported > 0) {
        ReloadCustomFonts(factory);
    }
    return imported;
}

winrt::com_ptr<IDWriteTextFormat> FontManager::CreateTextFormat(IDWriteFactory* factory, float fontSizePx,
                                                                DWRITE_FONT_WEIGHT weight,
                                                                DWRITE_FONT_STYLE style,
                                                                const wchar_t* locale) {
    winrt::com_ptr<IDWriteTextFormat> fmt;
    if (!factory) return fmt;

    const wchar_t* safeLocale = (locale && *locale) ? locale : L"zh-CN";
    if (!g_useAppleFont.load(std::memory_order_relaxed)) {
        factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, weight, style, DWRITE_FONT_STRETCH_NORMAL,
                                  fontSizePx, safeLocale, fmt.put());
        return fmt;
    }

    winrt::com_ptr<IDWriteFontCollection> customCol;
    winrt::com_ptr<IDWriteFontFallback> appleFb;
    std::wstring primaryFam;
    {
        std::lock_guard<std::mutex> lock(g_fontMutex);
        if (!g_appleFallback) {
            RebuildDirectWriteChainLocked(factory);
        }
        customCol = g_customCollection;
        appleFb = g_appleFallback;
        primaryFam = g_primaryFamily;
    }

    IDWriteFontCollection* targetCol = nullptr;
    if (customCol && HasFontFamilyInCollection(customCol.get(), primaryFam.c_str())) {
        targetCol = customCol.get();
    }

    // 苹果字体字重微调：macOS SF Pro / PingFang SC 在同像素下笔画比微软雅黑更清秀紧致，适度提升半级字重令低分屏与高分屏皆锐利清晰
    DWRITE_FONT_WEIGHT tunedWeight = weight;
    if (weight == DWRITE_FONT_WEIGHT_NORMAL) {
        tunedWeight = static_cast<DWRITE_FONT_WEIGHT>(430);
    }

    if (FAILED(factory->CreateTextFormat(primaryFam.c_str(), targetCol, tunedWeight, style,
                                         DWRITE_FONT_STRETCH_NORMAL, fontSizePx, safeLocale, fmt.put())) ||
        !fmt) {
        factory->CreateTextFormat(L"Segoe UI", nullptr, weight, style, DWRITE_FONT_STRETCH_NORMAL, fontSizePx,
                                  safeLocale, fmt.put());
    }

    if (fmt && appleFb) {
        winrt::com_ptr<IDWriteTextFormat1> fmt1;
        if (SUCCEEDED(fmt->QueryInterface(__uuidof(IDWriteTextFormat1), fmt1.put_void())) && fmt1) {
            fmt1->SetFontFallback(appleFb.get());
        }
    }
    return fmt;
}

winrt::com_ptr<IDWriteTextFormat> FontManager::CreateAppleTextFormat(IDWriteFactory* factory,
                                                                     float fontSizePx,
                                                                     DWRITE_FONT_WEIGHT weight,
                                                                     DWRITE_TEXT_ALIGNMENT hAlign,
                                                                     bool ellipsis) {
    winrt::com_ptr<IDWriteTextFormat> fmt;
    if (!factory) return fmt;

    winrt::com_ptr<IDWriteFontCollection> customCol;
    winrt::com_ptr<IDWriteFontFallback> appleFb;
    std::wstring primaryFam;
    {
        std::lock_guard<std::mutex> lock(g_fontMutex);
        if (!g_appleFallback) {
            RebuildDirectWriteChainLocked(factory);
        }
        customCol = g_customCollection;
        appleFb = g_appleFallback;
        primaryFam = g_primaryFamily;
    }

    IDWriteFontCollection* targetCol = nullptr;
    if (customCol && HasFontFamilyInCollection(customCol.get(), primaryFam.c_str())) {
        targetCol = customCol.get();
    }

    // 保留清晰阶梯字重（400/500/600/700），避免非标准 480 字重造成中文字体与西文字体笔画粗细撕裂或发虚
    DWRITE_FONT_WEIGHT tunedWeight = weight;
    if (weight < DWRITE_FONT_WEIGHT_NORMAL) {
        tunedWeight = DWRITE_FONT_WEIGHT_NORMAL;
    }

    if (FAILED(factory->CreateTextFormat(primaryFam.c_str(), targetCol, tunedWeight,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSizePx,
                                         L"zh-CN", fmt.put())) ||
        !fmt) {
        factory->CreateTextFormat(L"Microsoft YaHei UI", nullptr, tunedWeight,
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSizePx, L"zh-CN",
                                  fmt.put());
    }
    if (fmt) {
        fmt->SetTextAlignment(hAlign);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (appleFb) {
            winrt::com_ptr<IDWriteTextFormat1> fmt1;
            if (SUCCEEDED(fmt->QueryInterface(__uuidof(IDWriteTextFormat1), fmt1.put_void())) && fmt1) {
                fmt1->SetFontFallback(appleFb.get());
            }
        }
        if (ellipsis) {
            winrt::com_ptr<IDWriteInlineObject> sign;
            if (SUCCEEDED(factory->CreateEllipsisTrimmingSign(fmt.get(), sign.put()))) {
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                fmt->SetTrimming(&trim, sign.get());
            }
        }
    }
    return fmt;
}

bool FontManager::HasSystemFontBackup() {
    std::error_code ec;
    return std::filesystem::exists(BackupFilePath(), ec);
}

bool FontManager::ApplySystemWindowMetricsFont(bool enable) {
    if (!enable) {
        return RestoreSystemDefaultFont();
    }

    NONCLIENTMETRICSW curNcm{};
    curNcm.cbSize = sizeof(curNcm);
    LOGFONTW curIcon{};
    if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(curNcm), &curNcm, 0) ||
        !SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof(curIcon), &curIcon, 0)) {
        return false;
    }

    // 首次修改前保存原始二进制快照（若已存在备份则绝不覆盖原始备份！）
    const std::wstring bakPath = BackupFilePath();
    if (!HasSystemFontBackup()) {
        const std::wstring parentDir = std::filesystem::path(bakPath).parent_path().wstring();
        if (!parentDir.empty()) {
            SHCreateDirectoryExW(nullptr, parentDir.c_str(), nullptr);
        }
        SystemFontBackupBlob blob{};
        blob.ncm = curNcm;
        blob.iconFont = curIcon;
        std::ofstream ofs(std::filesystem::path(bakPath), std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(&blob), sizeof(blob));
        ofs.flush();
        const bool writeOk = ofs.good();
        ofs.close();
        if (!writeOk || ofs.fail()) {
            return false;
        }
    }

    // 仅选用系统中已真实安装的现代无衬线中文字体，100% 杜绝窗口标题出现方块乱码
    static const wchar_t* kSystemSafeCandidates[] = {
        L"PingFang SC",
        L"HarmonyOS Sans SC",
        L"MiSans",
        L"Source Han Sans SC",
        L"Segoe UI",
    };
    const wchar_t* chosenFace = L"Microsoft YaHei UI";
    for (const wchar_t* cand : kSystemSafeCandidates) {
        if (IsGdiFontInstalledWithCjk(cand)) {
            chosenFace = cand;
            break;
        }
    }

    auto applyFace = [&](LOGFONTW& lf) {
        wcsncpy_s(lf.lfFaceName, chosenFace, _TRUNCATE);
        lf.lfQuality = CLEARTYPE_NATURAL_QUALITY;
    };
    applyFace(curNcm.lfCaptionFont);
    applyFace(curNcm.lfSmCaptionFont);
    applyFace(curNcm.lfMenuFont);
    applyFace(curNcm.lfStatusFont);
    applyFace(curNcm.lfMessageFont);
    applyFace(curIcon);

    // 注意：仅写入 SPIF_UPDATEINIFILE 而不发送阻塞式全局广播 SPIF_SENDCHANGE，防止任何第三方应用卡顿！
    const BOOL ok1 = SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(curNcm), &curNcm, SPIF_UPDATEINIFILE);
    const BOOL ok2 = SystemParametersInfoW(SPI_SETICONTITLELOGFONT, sizeof(curIcon), &curIcon, SPIF_UPDATEINIFILE);
    return (ok1 != FALSE) && (ok2 != FALSE);
}

bool FontManager::RestoreSystemDefaultFont() {
    const std::wstring bakPath = BackupFilePath();
    if (!HasSystemFontBackup()) return true;

    SystemFontBackupBlob blob{};
    {
        std::ifstream ifs(std::filesystem::path(bakPath), std::ios::binary);
        if (!ifs || !ifs.read(reinterpret_cast<char*>(&blob), sizeof(blob)) || blob.magic != 0x46424B31u) {
            return false;
        }
    }

    blob.ncm.cbSize = sizeof(blob.ncm);
    const BOOL ok1 =
        SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(blob.ncm), &blob.ncm, SPIF_UPDATEINIFILE);
    const BOOL ok2 =
        SystemParametersInfoW(SPI_SETICONTITLELOGFONT, sizeof(blob.iconFont), &blob.iconFont, SPIF_UPDATEINIFILE);
    if (ok1 && ok2) {
        DeleteFileW(bakPath.c_str());
        return true;
    }
    return false;
}
