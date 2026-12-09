#include "pch.h"

#include <unordered_set>

#include "core/Log.h"
#include "core/MathUtil.h"
#include "core/PerfState.h"
#include "core/StringUtil.h"
#include "render/CompositionHost.h"
#include "render/FontManager.h"
#include "render/GraphicsDevice.h"
#include "render/LiquidGlass.h"
#include "shell/Launcher.h"
#include "ui/ContextMenuWindow.h"
#include "ui/DesktopBoxesWindow.h"
#include "ui/DesktopZOrder.h"
#include "ui/LaunchpadLogic.h"
#include "ui/MacAppIcons.h"

#ifndef DWMWA_USE_HOSTBACKDROPBRUSH
#define DWMWA_USE_HOSTBACKDROPBRUSH 17
#endif

namespace {

std::unordered_map<HWND, bool> g_renameHadForeground;

constexpr wchar_t kDesktopBoxClass[] = L"MacDockDesktopOrganizerBox";
constexpr wchar_t kBoxMarkerFile[] = L".macdock_box";
constexpr float kShadowPadDip = 12.0f;
constexpr float kHeaderHeightDip = 40.0f;
constexpr float kCellHeightDip = 88.0f;
constexpr UINT_PTR kTimerBoxSync = 401;
constexpr UINT_PTR kTimerBoxCaret = 402;
constexpr UINT kMsgBoxRenameFailed = WM_APP + 191;

constexpr int kCmdItemOpen = 1;
constexpr int kCmdItemReveal = 2;
constexpr int kCmdItemMoveDesktop = 3;
constexpr int kCmdItemTrash = 4;

constexpr int kCmdBoxOpenFolder = 10;
constexpr int kCmdBoxAddFiles = 11;
constexpr int kCmdBoxAutoOrganize = 12;
constexpr int kCmdBoxNewBox = 13;
constexpr int kCmdBoxToggleCollapse = 14;
constexpr int kCmdBoxRename = 15;
constexpr int kCmdBoxAccentBlue = 20;
constexpr int kCmdBoxAccentAmber = 21;
constexpr int kCmdBoxAccentEmerald = 22;
constexpr int kCmdBoxAccentPurple = 23;
constexpr int kCmdBoxAccentGraphite = 24;
constexpr int kCmdBoxDissolve = 30;
constexpr int kCmdBoxSettings = 31;
constexpr int kCmdBoxDissolveAll = 32;
constexpr int kCmdBoxSortName = 40;
constexpr int kCmdBoxSortTime = 41;
constexpr int kCmdBoxSortType = 42;

D2D1_COLOR_F AccentColorForName(const std::wstring& accent, float alpha = 0.95f) {
    if (accent == L"amber") return D2D1::ColorF(1.0f, 0.64f, 0.16f, alpha);
    if (accent == L"emerald") return D2D1::ColorF(0.20f, 0.80f, 0.50f, alpha);
    if (accent == L"purple") return D2D1::ColorF(0.68f, 0.44f, 0.98f, alpha);
    if (accent == L"graphite") return D2D1::ColorF(0.62f, 0.66f, 0.74f, alpha);
    return D2D1::ColorF(0.18f, 0.58f, 1.0f, alpha);  // default macOS Sequoia Blue
}

LPCWSTR CursorForResizeEdge(desktop_box_logic::BoxResizeEdge edge) {
    using desktop_box_logic::BoxResizeEdge;
    switch (edge) {
        case BoxResizeEdge::TopLeft:
        case BoxResizeEdge::BottomRight:
            return IDC_SIZENWSE;
        case BoxResizeEdge::TopRight:
        case BoxResizeEdge::BottomLeft:
            return IDC_SIZENESW;
        case BoxResizeEdge::Left:
        case BoxResizeEdge::Right:
            return IDC_SIZEWE;
        case BoxResizeEdge::Top:
        case BoxResizeEdge::Bottom:
            return IDC_SIZENS;
        default:
            return IDC_ARROW;
    }
}

uint64_t FileTimeKey(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t ComputeDirectorySignature(const std::wstring& folderPath) {
    if (folderPath.empty()) return 0;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((folderPath + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    uint64_t hash = 14695981039346656037ull;
    auto mix = [&](uint64_t v) {
        hash ^= v;
        hash *= 1099511628211ull;
    };
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0 || _wcsicmp(fd.cFileName, kBoxMarkerFile) == 0) continue;
        for (const wchar_t* p = fd.cFileName; *p; ++p) mix(static_cast<uint64_t>(*p));
        mix(FileTimeKey(fd.ftLastWriteTime));
        mix(fd.dwFileAttributes);
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return hash;
}

bool PathExistsAny(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring NormalizePathForCompare(const std::wstring& p) {
    if (p.empty()) return L"";
    std::error_code ec;
    std::filesystem::path fp = std::filesystem::weakly_canonical(std::filesystem::path(p), ec);
    std::wstring s = ec ? p : fp.wstring();
    for (auto& ch : s) {
        if (ch == L'/') ch = L'\\';
    }
    while (s.size() > 3 && s.back() == L'\\') {
        s.pop_back();
    }
    return Str::ToLower(s);
}

bool IsSameOrSubPath(const std::wstring& ancestor, const std::wstring& candidate) {
    const std::wstring a = NormalizePathForCompare(ancestor);
    const std::wstring c = NormalizePathForCompare(candidate);
    if (a.empty() || c.empty()) return false;
    if (a == c) return true;
    return c.size() > a.size() && c.compare(0, a.size(), a) == 0 && c[a.size()] == L'\\';
}

bool MovePathSafe(const std::wstring& src, const std::wstring& dst) {
    if (src.empty() || dst.empty()) return false;
    const DWORD srcAttr = GetFileAttributesW(src.c_str());
    if (srcAttr == INVALID_FILE_ATTRIBUTES) return false;
    // 防祖先目录向自身或子目录自递归移动，杜绝目录结构损毁
    if (IsSameOrSubPath(src, dst)) return false;
    // 目标已存在时直接拒绝，确保绝不误覆盖且跨卷复制失败回滚仅清理本次新建目标
    if (PathExistsAny(dst)) return false;

    const bool isDir = (srcAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool isReparsePoint = (srcAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

    // 符号链接/联接仅允许同卷原子重命名，严禁跨卷递归深拷贝外部目录
    if (isReparsePoint) {
        return MoveFileExW(src.c_str(), dst.c_str(), 0) != FALSE;
    }

    // 目录同卷原子瞬移（不走跨卷破坏性半移）；文件支持跨卷安全复制移动
    const DWORD moveFlags = isDir ? 0u : (MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
    if (MoveFileExW(src.c_str(), dst.c_str(), moveFlags)) {
        return true;
    }

    const DWORD err = GetLastError();
    if (!isDir || err != ERROR_NOT_SAME_DEVICE) {
        return false;
    }

    // 跨卷普通目录：仅当 dst 确认尚不存在时执行只读递归复制；
    // 100% 复制成功才删源目录；复制失败时源目录毫发无损，仅安全清理本次新建的半截 dst
    if (PathExistsAny(dst)) return false;
    std::error_code ec;
    std::filesystem::copy(std::filesystem::path(src), std::filesystem::path(dst),
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::copy_symlinks,
                          ec);
    if (!ec && PathExistsAny(dst)) {
        std::error_code rmEc;
        std::filesystem::remove_all(std::filesystem::path(src), rmEc);
        if (!rmEc && !PathExistsAny(src)) {
            return true;
        }
        LOG(L"MovePathSafe: copied dir to dst but failed to remove src: %s", src.c_str());
        return false;
    }
    if (PathExistsAny(dst)) {
        std::error_code cleanEc;
        std::filesystem::remove_all(std::filesystem::path(dst), cleanEc);
    }
    return false;
}

bool HasBoxMarkerFile(const std::wstring& dir) {
    if (dir.empty()) return false;
    return PathExistsAny(dir + L"\\" + kBoxMarkerFile);
}

void EnsureBoxMarkerFile(const std::wstring& dir) {
    if (dir.empty()) return;
    const std::wstring marker = dir + L"\\" + kBoxMarkerFile;
    if (PathExistsAny(marker)) return;
    HANDLE h = CreateFileW(marker.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const char kTag[] = "MacDockBox\n";
        DWORD written = 0;
        WriteFile(h, kTag, static_cast<DWORD>(sizeof(kTag) - 1), &written, nullptr);
        CloseHandle(h);
    }
}

void RemoveBoxMarkerFile(const std::wstring& dir) {
    if (dir.empty()) return;
    const std::wstring marker = dir + L"\\" + kBoxMarkerFile;
    if (PathExistsAny(marker)) {
        SetFileAttributesW(marker.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(marker.c_str());
    }
}

void DrawMacFolderBadge(ID2D1DeviceContext* ctx, float x, float y, float sz, const D2D1_COLOR_F& col) {
    winrt::com_ptr<ID2D1SolidColorBrush> backB, frontB, tabB;
    D2D1_COLOR_F backCol = col;
    backCol.r *= 0.80f;
    backCol.g *= 0.80f;
    backCol.b *= 0.84f;
    ctx->CreateSolidColorBrush(backCol, backB.put());
    ctx->CreateSolidColorBrush(col, frontB.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.28f), tabB.put());

    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(x, y + sz * 0.10f, x + sz * 0.46f, y + sz * 0.44f), sz * 0.12f, sz * 0.12f),
        backB.get());
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(x, y + sz * 0.22f, x + sz, y + sz * 0.90f), sz * 0.18f, sz * 0.18f),
        backB.get());
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(x, y + sz * 0.32f, x + sz, y + sz * 0.92f), sz * 0.18f, sz * 0.18f),
        frontB.get());
    ctx->DrawLine(D2D1::Point2F(x + sz * 0.12f, y + sz * 0.36f),
                  D2D1::Point2F(x + sz * 0.88f, y + sz * 0.36f), tabB.get(), std::max(1.0f, sz * 0.06f));
}

// 绘制收起态 1:1 macOS Sequoia / iOS 26 液态玻璃文件夹小图标（含内部 2×2 微缩文件预览 + 顶部棱镜折光 + 悬浮阴影）
void DrawCollapsedMacIosFolderIcon(ID2D1DeviceContext* ctx, float cx, float topY, float iconW, float iconH,
                                   const D2D1_COLOR_F& accentCol, bool hovered, bool dropHighlight,
                                   float s) {
    const float lift = hovered ? -2.0f * s : 0.0f;
    const float x = cx - iconW * 0.5f;
    const float y = topY + lift;

    // 1. 柔和多层悬浮阴影（无矩形外框）
    for (int sh = 0; sh < 3; ++sh) {
        const float exp = (1.5f + sh * 2.2f) * s;
        const float shA = 0.14f - sh * 0.038f;
        winrt::com_ptr<ID2D1SolidColorBrush> shB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.02f, 0.04f, 0.10f, shA), shB.put());
        if (shB) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x - exp * 0.4f, y + iconH * 0.20f + exp * 0.7f,
                                              x + iconW + exp * 0.4f, y + iconH + exp),
                                  iconW * 0.24f, iconW * 0.24f),
                shB.get());
        }
    }

    // 2. macOS 经典圆润文件夹后背页耳（Back Tab）
    {
        const D2D1_COLOR_F backTop = D2D1::ColorF(accentCol.r * 0.78f, accentCol.g * 0.80f,
                                                  std::min(1.0f, accentCol.b * 0.90f), 0.96f);
        const D2D1_COLOR_F backBot = D2D1::ColorF(accentCol.r * 0.62f, accentCol.g * 0.64f,
                                                  accentCol.b * 0.76f, 0.98f);
        const D2D1_GRADIENT_STOP stops[2] = {{0.0f, backTop}, {1.0f, backBot}};
        winrt::com_ptr<ID2D1GradientStopCollection> col;
        winrt::com_ptr<ID2D1LinearGradientBrush> backGrad;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, col.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x, y + iconH)),
                col.get(), backGrad.put()))) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x + iconW * 0.02f, y + iconH * 0.04f, x + iconW * 0.46f,
                                              y + iconH * 0.44f),
                                  iconW * 0.13f, iconW * 0.13f),
                backGrad.get());
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x, y + iconH * 0.15f, x + iconW, y + iconH * 0.96f),
                                  iconW * 0.22f, iconW * 0.22f),
                backGrad.get());
        }
    }

    // 3. 内部洁白微透纸张衬页（增强真实 macOS 文件夹立体层次）
    {
        winrt::com_ptr<ID2D1SolidColorBrush> paperB;
        ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.86f), paperB.put());
        if (paperB) {
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x + iconW * 0.09f, y + iconH * 0.19f, x + iconW * 0.91f,
                                              y + iconH * 0.56f),
                                  iconW * 0.10f, iconW * 0.10f),
                paperB.get());
        }
    }

    // 4. iOS 26 液态玻璃感前袋盖（Front Liquid Glass Pocket）
    const D2D1_RECT_F frontRc = D2D1::RectF(x, y + iconH * 0.27f, x + iconW, y + iconH);
    const float frontRad = iconW * 0.22f;
    {
        const D2D1_COLOR_F fTop = D2D1::ColorF(std::min(1.0f, accentCol.r * 1.16f + 0.14f),
                                               std::min(1.0f, accentCol.g * 1.14f + 0.14f),
                                               std::min(1.0f, accentCol.b * 1.08f + 0.10f), 0.95f);
        const D2D1_COLOR_F fBot = D2D1::ColorF(accentCol.r * 0.88f, accentCol.g * 0.90f,
                                               std::min(1.0f, accentCol.b * 0.98f), 0.98f);
        const D2D1_GRADIENT_STOP fStops[2] = {{0.0f, fTop}, {1.0f, fBot}};
        winrt::com_ptr<ID2D1GradientStopCollection> fCol;
        winrt::com_ptr<ID2D1LinearGradientBrush> fGrad;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(fStops, 2, fCol.put())) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(frontRc.left, frontRc.top),
                                                    D2D1::Point2F(frontRc.left, frontRc.bottom)),
                fCol.get(), fGrad.put()))) {
            ctx->FillRoundedRectangle(D2D1::RoundedRect(frontRc, frontRad, frontRad), fGrad.get());
        }
    }

    // 5. 液态玻璃高光唇边与拖放激活光环
    LiquidGlass::DrawGlassShell(ctx, frontRc, frontRad, false, s, dropHighlight || hovered);
}

// UX-05：标准 OLE IDropSource + Shell32 IDataObject（完整支持拖进微信/浏览器/资源管理器/另一收纳盒）
class BoxOleDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return static_cast<ULONG>(r);
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override {
        if (fEscapePressed) return DRAGDROP_S_CANCEL;
        if ((grfKeyState & MK_LBUTTON) == 0) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    LONG m_ref = 1;
};

winrt::com_ptr<IDataObject> CreateShellDataObjectForPath(HWND ownerHwnd, const std::wstring& fullPath) {
    winrt::com_ptr<IDataObject> out;
    PIDLIST_ABSOLUTE absPidl = nullptr;
    if (FAILED(SHParseDisplayName(fullPath.c_str(), nullptr, &absPidl, 0, nullptr)) || !absPidl) {
        return out;
    }
    winrt::com_ptr<IShellFolder> parentFolder;
    PCUITEMID_CHILD childPidl = nullptr;
    if (SUCCEEDED(SHBindToParent(absPidl, IID_PPV_ARGS(parentFolder.put()), &childPidl)) && parentFolder &&
        childPidl) {
        parentFolder->GetUIObjectOf(ownerHwnd, 1, &childPidl, IID_IDataObject, nullptr,
                                    reinterpret_cast<void**>(out.put()));
    }
    CoTaskMemFree(absPidl);
    return out;
}

}  // namespace

void DesktopBoxesWindow::EnsureAboveDesktopLayer() {
    if (!m_enabled) return;
    for (auto& b : m_boxes) {
        if (b && b->hwnd && !b->renaming) {
            desktop_zorder::EnsureWindowAnchoredAboveDesktop(b->hwnd);
        }
    }
}

void DesktopBoxesWindow::ReleaseSurfaces() {
    for (auto& b : m_boxes) {
        if (b) b->glass.ReleaseSurfaces();
    }
}

DesktopBoxesWindow::~DesktopBoxesWindow() {
    DestroyAllBoxes();
}

std::wstring DesktopBoxesWindow::DesktopRootDir() {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &raw)) && raw) {
        std::wstring res(raw);
        CoTaskMemFree(raw);
        return res;
    }
    wchar_t buf[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf))) {
        return buf;
    }
    return Str::ExpandEnv(L"%USERPROFILE%\\Desktop");
}

std::wstring DesktopBoxesWindow::BoxesStorageRootDir() {
    if (const std::wstring overrideDir = Str::EnvVar(L"MACDOCK_DATA_DIR"); !overrideDir.empty()) {
        return overrideDir + L"\\boxes_storage";
    }
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &raw)) && raw) {
        std::wstring res = std::wstring(raw) + L"\\MacDock 桌面收纳";
        CoTaskMemFree(raw);
        return res;
    }
    return Str::ExpandEnv(L"%USERPROFILE%\\MacDock 桌面收纳");
}

DesktopBoxesWindow::BoxInstance* DesktopBoxesWindow::FindBoxById(const std::wstring& boxId) {
    if (boxId.empty()) return nullptr;
    for (auto& b : m_boxes) {
        if (b && b->cfg.id == boxId) return b.get();
    }
    return nullptr;
}

std::wstring DesktopBoxesWindow::AllocateUniqueBoxFolderName(const std::wstring& rawTitle,
                                                             const std::wstring& excludeBoxId) const {
    const std::wstring baseName = desktop_box_logic::SanitizeBoxFolderName(rawTitle);
    const std::wstring storageRoot = BoxesStorageRootDir();

    auto isConflict = [&](const std::wstring& candName) -> bool {
        const std::wstring candPath = NormalizePathForCompare(storageRoot + L"\\" + candName);
        for (const auto& b : m_boxes) {
            if (!b || b->cfg.id == excludeBoxId) continue;
            if (NormalizePathForCompare(b->folderPath) == candPath) return true;
        }
        return false;
    };

    if (!isConflict(baseName)) return baseName;
    for (int idx = 2; idx < 1000; ++idx) {
        const std::wstring cand = baseName + L" (" + std::to_wstring(idx) + L")";
        if (!isConflict(cand)) return cand;
    }
    return baseName + L"_" + std::to_wstring(GetTickCount64() & 0xFFFFu);
}

std::wstring DesktopBoxesWindow::ResolveAndMigrateBoxStorageFolder(const std::wstring& title) {
    const std::wstring cleanName = desktop_box_logic::SanitizeBoxFolderName(title);
    const std::wstring storageRoot = BoxesStorageRootDir();
    SHCreateDirectoryExW(nullptr, storageRoot.c_str(), nullptr);

    const std::wstring targetDir = storageRoot + L"\\" + cleanName;
    SHCreateDirectoryExW(nullptr, targetDir.c_str(), nullptr);
    EnsureBoxMarkerFile(targetDir);

    // BUG-P0-10 安全红线：严禁劫持或隐藏用户桌面已有原生同名文件夹！
    // 仅当桌面同名目录内显式存在 MacDock 专属标记文件 (.macdock_box) 时，才视为旧版收纳框执行安全迁移。
    const std::wstring deskRoot = DesktopRootDir();
    const std::wstring legacyDeskDir = deskRoot + L"\\" + cleanName;
    const DWORD legacyAttr = GetFileAttributesW(legacyDeskDir.c_str());
    if (legacyAttr != INVALID_FILE_ATTRIBUTES && (legacyAttr & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
        _wcsicmp(legacyDeskDir.c_str(), targetDir.c_str()) != 0 && HasBoxMarkerFile(legacyDeskDir)) {
        bool allMoved = true;
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((legacyDeskDir + L"\\*").c_str(), &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                if (_wcsicmp(fd.cFileName, kBoxMarkerFile) == 0) continue;
                const std::wstring srcFile = legacyDeskDir + L"\\" + fd.cFileName;
                const std::wstring dstFile =
                    desktop_box_logic::ResolveUniqueDestPath(targetDir, fd.cFileName, PathExistsAny);
                if (!MovePathSafe(srcFile, dstFile)) {
                    allMoved = false;
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        if (allMoved) {
            RemoveBoxMarkerFile(legacyDeskDir);
            if (RemoveDirectoryW(legacyDeskDir.c_str())) {
                SHChangeNotify(SHCNE_RMDIR, SHCNF_PATHW, legacyDeskDir.c_str(), nullptr);
                SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, deskRoot.c_str(), nullptr);
            }
        }
    }
    return targetDir;
}

std::vector<DesktopBoxConfig> DesktopBoxesWindow::DefaultBoxes(float monWidthDip) {
    constexpr float kStdW = 280.0f;
    const float rightX = std::max(320.0f, monWidthDip - kStdW - 20.0f);

    DesktopBoxConfig workBox;
    workBox.id = L"box_work";
    workBox.title = L"工作收纳框";
    workBox.x = rightX;
    workBox.y = 56.0f;
    workBox.width = kStdW;
    workBox.height = 244.0f;
    workBox.accent = L"blue";

    DesktopBoxConfig docBox;
    docBox.id = L"box_docs";
    docBox.title = L"常用文档";
    docBox.x = rightX;
    docBox.y = 316.0f;
    docBox.width = kStdW;
    docBox.height = 228.0f;
    docBox.accent = L"amber";

    return {workBox, docBox};
}

void DesktopBoxesWindow::Initialize(HINSTANCE hInst, CompositionHost& host, GraphicsDevice& gfx,
                                    ContextMenuWindow& contextMenu, Callbacks callbacks) {
    m_hInst = hInst;
    m_host = &host;
    m_gfx = &gfx;
    m_contextMenu = &contextMenu;
    m_callbacks = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = &DesktopBoxesWindow::WndProc;
    wc.lpszClassName = kDesktopBoxClass;
    RegisterClassExW(&wc);
}

void DesktopBoxesWindow::DestroyAllBoxes() {
    for (auto& b : m_boxes) {
        if (!b) continue;
        if (b->dropTarget) {
            if (b->hwnd) RevokeDragDrop(b->hwnd);
            b->dropTarget->Release();
            b->dropTarget = nullptr;
        }
        if (b->hwnd) {
            KillTimer(b->hwnd, kTimerBoxSync);
            DestroyWindow(b->hwnd);
            b->hwnd = nullptr;
        }
    }
    m_boxes.clear();
}

void DesktopBoxesWindow::SyncDockGlassStyle(const DockConfig& config, const Theme& sysTheme) {
    m_sysThemeDark = sysTheme.dark;
    // 与桌面文件夹映射/剪贴板小组件采用完全一致的 macOS 毛玻璃参数与底色保底，统一桌面组件视觉
    m_resolvedTheme = sysTheme.ResolveDockStyle(config.dockTheme, config.dockTintStyle,
                                                std::max(config.glassOpacity, 0.22f));
    m_glassEnabled = config.dockGlassEnabled;
    // 严格保留系统透明/节能状态：Win11 节能模式下必须关闭 HostBackdrop 避免变纯黑，同时保持半透明玻璃着底
    m_resolvedTheme.transparency = m_glassEnabled && sysTheme.transparency;
    m_auroraStyle = (config.dockTheme == L"aurora_neon");
    m_pureLiquidStyle = (config.dockTheme == L"lume_liquid");
    m_cornerRadiusDip = 24.0f;
    if (m_pureLiquidStyle && m_glassEnabled) {
        m_blurSigmaDip = 9.5f;
        RgbaColor activeTint = m_resolvedTheme.tint;
        if (!m_resolvedTheme.transparency) {
            activeTint.a = static_cast<uint8_t>(std::clamp<int>(activeTint.a, 44, 128));
        }
        m_resolvedTheme.tint = activeTint;
        m_tintAlpha = m_resolvedTheme.transparency
                          ? std::clamp(config.glassOpacity * 0.16f, 0.038f, 0.14f)
                          : 0.20f;
        return;
    }
    m_blurSigmaDip = m_glassEnabled ? 26.0f : 0.0f;
    RgbaColor activeTint = m_glassEnabled ? m_resolvedTheme.tint : m_resolvedTheme.solidTint;
    if (m_glassEnabled && !m_resolvedTheme.transparency) {
        activeTint.a = static_cast<uint8_t>(std::clamp<int>(activeTint.a, 62, 184));
    }
    m_resolvedTheme.tint = activeTint;
    m_tintAlpha = std::clamp(static_cast<float>(activeTint.a) / 255.0f,
                             m_resolvedTheme.transparency ? 0.16f : 0.24f, 0.72f);
}

void DesktopBoxesWindow::SetWallpaperLuma(std::shared_ptr<const wallpaper_luma::Grid> grid) {
    m_wallpaperLuma = std::move(grid);
    for (auto& box : m_boxes) {
        if (box) RefreshBoxAdaptiveContrast(*box, true);
    }
}

bool DesktopBoxesWindow::RefreshBoxAdaptiveContrast(BoxInstance& box, bool allowRedraw) {
    if (!box.hwnd || !IsWindow(box.hwnd)) return false;

    // 统一跟随已解析的 Dock/小组件毛玻璃主题明暗，不再在浅色毛玻璃下被系统深色模式强行反转为暗灰底；
    // 有壁纸亮度网格时，再按框体所在屏幕区域的壁纸亮度 + 玻璃着色做自适应（亮壁纸用深色字）。
    bool nextDark = m_resolvedTheme.dark;
    if (m_wallpaperLuma && m_wallpaperLuma->Valid()) {
        RECT wr{};
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        const HMONITOR mon = m_monitor ? m_monitor : MonitorFromWindow(box.hwnd, MONITOR_DEFAULTTONEAREST);
        if (GetWindowRect(box.hwnd, &wr) && GetMonitorInfoW(mon, &mi)) {
            float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
            if (wallpaper_luma::NormalizeScreenRect(wr.left, wr.top, wr.right, wr.bottom,
                                                    mi.rcMonitor.left, mi.rcMonitor.top,
                                                    mi.rcMonitor.right, mi.rcMonitor.bottom,
                                                    u0, v0, u1, v1)) {
                uint8_t br = 0, bg = 0, bb = 0;
                if (wallpaper_luma::SampleRect(*m_wallpaperLuma, u0, v0, u1, v1, br, bg, bb)) {
                    const bool pureBackdrop = m_tintAlpha <= 0.05f;
                    nextDark = wallpaper_luma::ShouldUseLightText(
                        br, bg, bb, m_resolvedTheme.tint.r, m_resolvedTheme.tint.g, m_resolvedTheme.tint.b,
                        pureBackdrop ? 0.0f : m_tintAlpha, pureBackdrop);
                }
            }
        }
    }
    if (nextDark == box.effectiveDark) return false;

    box.effectiveDark = nextDark;
    Theme boxTheme = m_resolvedTheme;
    boxTheme.dark = box.effectiveDark;
    box.glass.ApplyTheme(boxTheme, m_tintAlpha);
    if (allowRedraw) {
        RedrawBox(box);
    }
    return true;
}

void DesktopBoxesWindow::Configure(bool enabled, DockConfig& config, HMONITOR monitor, float dpiScale,
                                   const Theme& sysTheme) {
    m_enabled = enabled;
    m_useAppleFont = config.useAppleFont;
    m_monitor = monitor ? monitor : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    m_dpiScale = std::max(1.0f, dpiScale);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m_monitor, &mi);
    m_monLeftPx = mi.rcMonitor.left;
    m_monTopPx = mi.rcMonitor.top;
    m_monWidthDip = std::max(640.0f, static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left) / m_dpiScale);
    m_monHeightDip = std::max(480.0f, static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / m_dpiScale);

    SyncDockGlassStyle(config, sysTheme);

    DestroyAllBoxes();
    if (!m_enabled) return;

    if (config.desktopBoxes.empty()) {
        config.desktopBoxes = DefaultBoxes(m_monWidthDip);
        config.Save();
    }

    bool migrated = false;
    for (auto& bc : config.desktopBoxes) {
        if (bc.title.empty()) bc.title = L"工作收纳框";
        bc.width = std::clamp(bc.width, 196.0f, 1120.0f);
        bc.height = std::clamp(bc.height, 132.0f, 920.0f);
        // A′：anchor + margin 定位。anchor < 0 表示 legacy 绝对坐标，首次启动按 3×3 网格迁移一次。
        const float effW = EffectiveWidthDip(bc);
        const float effH = EffectiveHeightDip(bc);
        const float workW = std::max(640.0f, m_monWidthDip);
        const float workH = std::max(480.0f, m_monHeightDip);
        if (bc.anchorX < 0) {
            const float cx = bc.x + effW / 2.0f;
            if (cx < workW / 3.0f) {
                bc.anchorX = 0;
                bc.marginX = bc.x;
            } else if (cx > workW * 2.0f / 3.0f) {
                bc.anchorX = 2;
                bc.marginX = workW - bc.x - effW;
            } else {
                bc.anchorX = 1;
                bc.marginX = cx - workW / 2.0f;
            }
            migrated = true;
        }
        if (bc.anchorY < 0) {
            const float cy = bc.y + effH / 2.0f;
            if (cy < workH / 3.0f) {
                bc.anchorY = 0;
                bc.marginY = bc.y;
            } else if (cy > workH * 2.0f / 3.0f) {
                bc.anchorY = 2;
                bc.marginY = workH - bc.y - effH;
            } else {
                bc.anchorY = 1;
                bc.marginY = cy - workH / 2.0f;
            }
            migrated = true;
        }
        if (bc.anchorX == 0) bc.x = bc.marginX;
        else if (bc.anchorX == 1) bc.x = (workW - effW) / 2.0f + bc.marginX;
        else bc.x = workW - effW - bc.marginX;
        if (bc.anchorY == 0) bc.y = bc.marginY;
        else if (bc.anchorY == 1) bc.y = (workH - effH) / 2.0f + bc.marginY;
        else bc.y = workH - effH - bc.marginY;
        CreateBoxInstance(bc);
    }
    // 首次迁移后落盘锚点，避免每次重启按当前屏幕重推断导致换屏漂移。
    if (migrated) PersistAllBoxes();
}

void DesktopBoxesWindow::RebuildBoxFonts(BoxInstance& box) {
    IDWriteFactory* dw = m_gfx ? m_gfx->DWriteFactory() : nullptr;
    if (!dw) return;
    auto makeFmt = [&](float dipSize, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT hAlign, bool wrap,
                       bool ellipsis) {
        winrt::com_ptr<IDWriteTextFormat> fmt =
            m_useAppleFont ? FontManager::CreateAppleTextFormat(dw, dipSize * m_dpiScale, weight, hAlign, ellipsis)
                           : FontManager::CreateTextFormat(dw, dipSize * m_dpiScale, weight);
        if (fmt) {
            fmt->SetTextAlignment(hAlign);
            fmt->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            if (ellipsis) {
                winrt::com_ptr<IDWriteInlineObject> sign;
                if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(fmt.get(), sign.put()))) {
                    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    fmt->SetTrimming(&trim, sign.get());
                }
            }
        }
        return fmt;
    };

    box.titleFmt = makeFmt(12.8f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, false, true);
    box.titleEditFmt = makeFmt(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, false, false);
    box.badgeFmt = makeFmt(11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, false, false);
    box.itemFmt = makeFmt(11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true, true);
    box.hintFmt = makeFmt(11.8f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, true, false);
    if (box.hintFmt) {
        box.hintFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

void DesktopBoxesWindow::ApplyTheme(const DockConfig& config, const Theme& sysTheme) {
    m_useAppleFont = config.useAppleFont;
    SyncDockGlassStyle(config, sysTheme);

    for (auto& b : m_boxes) {
        if (!b || !b->hwnd) continue;
        b->hasBgSample = false;
        RebuildBoxFonts(*b);
        ApplyBoxWindowGeometry(*b, true);
    }
}

void DesktopBoxesWindow::CreateBoxInstance(const DesktopBoxConfig& cfg) {
    if (!m_hInst || !m_host || !m_gfx) return;
    // BUG-P0-10 修复：确保物理存储目录唯一不与其他收纳框冲突，并只迁移带 .macdock_box 标记的旧版目录
    const std::wstring uniqueFolderName = AllocateUniqueBoxFolderName(cfg.title, cfg.id);
    const std::wstring folderPath = ResolveAndMigrateBoxStorageFolder(uniqueFolderName);

    auto inst = std::make_unique<BoxInstance>();
    inst->owner = this;
    inst->cfg = cfg;
    inst->folderPath = folderPath;
    inst->effectiveDark = m_resolvedTheme.dark;

    inst->hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kDesktopBoxClass,
        (L"MacDockBox_" + cfg.id).c_str(), WS_POPUP, 100, 100, 340, 250, nullptr, nullptr, m_hInst,
        inst.get());
    if (!inst->hwnd) return;

    const BOOL enableBackdrop = TRUE;
    DwmSetWindowAttribute(inst->hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enableBackdrop, sizeof(enableBackdrop));
    inst->glass.Attach(inst->hwnd, *m_host, *m_gfx, true);
    RebuildBoxFonts(*inst);

    // 注册 OLE 拖放接收器：按 boxId 安全查找实例，杜绝悬垂指针风险
    const std::wstring dropBoxId = cfg.id;
    DropCallbacks dcbs;
    dcbs.onDragOver = [this, dropBoxId](POINT, const std::vector<std::wstring>& paths) -> DWORD {
        if (paths.empty()) return DROPEFFECT_NONE;
        if (BoxInstance* b = FindBoxById(dropBoxId)) {
            if (!b->dropHighlight) {
                b->dropHighlight = true;
                RedrawBox(*b);
            }
            return DROPEFFECT_MOVE;
        }
        return DROPEFFECT_NONE;
    };
    dcbs.onDragLeave = [this, dropBoxId]() {
        if (BoxInstance* b = FindBoxById(dropBoxId)) {
            if (b->dropHighlight) {
                b->dropHighlight = false;
                RedrawBox(*b);
            }
        }
    };
    dcbs.onDrop = [this, dropBoxId](POINT, const std::vector<std::wstring>& paths) {
        if (BoxInstance* b = FindBoxById(dropBoxId)) {
            b->dropHighlight = false;
            MoveFilesIntoBox(*b, paths);
        }
    };
    inst->dropTarget = new DockDropTarget(std::move(dcbs));
    if (FAILED(RegisterDragDrop(inst->hwnd, inst->dropTarget))) {
        inst->dropTarget->Release();
        inst->dropTarget = nullptr;
    }

    RefreshBoxDirectory(*inst, true);
    ApplyBoxWindowGeometry(*inst, true);
    SetTimer(inst->hwnd, kTimerBoxSync, 2200, nullptr);
    m_boxes.push_back(std::move(inst));
}

void DesktopBoxesWindow::ApplyBoxWindowGeometry(BoxInstance& box, bool redraw) {
    if (!box.hwnd) return;
    const float effW = EffectiveWidthDip(box.cfg);
    const float effH = EffectiveHeightDip(box.cfg);
    // UX-19：所有收纳盒几何同步均钳制在当前显示器有效可见区域内，拔掉副屏或改缩放绝不掉到屏外失踪！
    const float safeMonW = std::max(640.0f, m_monWidthDip);
    const float safeMonH = std::max(480.0f, m_monHeightDip);
    box.cfg.x = std::clamp(box.cfg.x, 6.0f, std::max(6.0f, safeMonW - effW - 6.0f));
    box.cfg.y = std::clamp(box.cfg.y, 28.0f, std::max(28.0f, safeMonH - effH - 12.0f));
    const float cardRadius = box.cfg.collapsed ? 15.0f : m_cornerRadiusDip;
    Theme boxTheme = m_resolvedTheme;
    boxTheme.dark = box.effectiveDark;
    box.glass.ConfigureCard(effW, effH, kShadowPadDip, cardRadius, m_dpiScale, boxTheme,
                            m_blurSigmaDip, m_tintAlpha, true);
    const int padPx = static_cast<int>(box.glass.ShadowPadPx());
    const int winX = m_monLeftPx + static_cast<int>(std::lround(box.cfg.x * m_dpiScale)) - padPx;
    const int winY = m_monTopPx + static_cast<int>(std::lround(box.cfg.y * m_dpiScale)) - padPx;
    SetWindowPos(box.hwnd, desktop_zorder::ComputeDesktopAnchorInsertAfter(box.hwnd), winX, winY,
                 box.glass.WindowWidthPx(), box.glass.WindowHeightPx(),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!box.resizing) {
        RefreshBoxAdaptiveContrast(box, false);
    }
    if (redraw) {
        RedrawBox(box);
    }
}

void DesktopBoxesWindow::UpdateBoxAnchorFromPosition(BoxInstance& box) {
    // A′：由拖拽/缩放后的绝对坐标反推 3×3 锚点与边距，保证换屏/重启后仍吸附同一边。
    const float effW = EffectiveWidthDip(box.cfg);
    const float effH = EffectiveHeightDip(box.cfg);
    const float workW = std::max(640.0f, m_monWidthDip);
    const float workH = std::max(480.0f, m_monHeightDip);
    const float cx = box.cfg.x + effW / 2.0f;
    if (cx < workW / 3.0f) {
        box.cfg.anchorX = 0;
        box.cfg.marginX = box.cfg.x;
    } else if (cx > workW * 2.0f / 3.0f) {
        box.cfg.anchorX = 2;
        box.cfg.marginX = workW - box.cfg.x - effW;
    } else {
        box.cfg.anchorX = 1;
        box.cfg.marginX = cx - workW / 2.0f;
    }
    const float cy = box.cfg.y + effH / 2.0f;
    if (cy < workH / 3.0f) {
        box.cfg.anchorY = 0;
        box.cfg.marginY = box.cfg.y;
    } else if (cy > workH * 2.0f / 3.0f) {
        box.cfg.anchorY = 2;
        box.cfg.marginY = workH - box.cfg.y - effH;
    } else {
        box.cfg.anchorY = 1;
        box.cfg.marginY = cy - workH / 2.0f;
    }
}

void DesktopBoxesWindow::BeginBoxRename(BoxInstance& box) {
    if (!box.hwnd) return;
    const std::wstring targetId = box.cfg.id;
    // 先收集其他处于重命名态的收纳筐 ID，避免在遍历 m_boxes 期间发生重建导致悬空引用
    std::vector<std::wstring> otherRenamingIds;
    for (const auto& other : m_boxes) {
        if (other && other->cfg.id != targetId && other->renaming) {
            otherRenamingIds.push_back(other->cfg.id);
        }
    }
    for (const auto& oid : otherRenamingIds) {
        if (BoxInstance* other = FindBoxById(oid)) {
            CommitBoxRename(*other, true);
        }
    }
    BoxInstance* liveBox = FindBoxById(targetId);
    if (!liveBox || !liveBox->hwnd) return;
    BoxInstance& target = *liveBox;

    target.renaming = true;
    target.selectingRename = false;
    target.renameCaretOn = true;
    target.renameDraft = target.cfg.title;
    target.renameImeComp.clear();
    target.renameEdit = {};
    text_edit::SelectAll(target.renameDraft, target.renameEdit);
    if (!target.titleEditFmt) {
        RebuildBoxFonts(target);
    }
    target.hoverHeaderBtn = 0;
    target.draggingMove = false;
    target.resizing = false;
    if (GetCapture() == target.hwnd) ReleaseCapture();

    // 彻底解决 WS_EX_NOACTIVATE + 前台锁导致的无法打字与卡死：
    // 1. 解除 WS_EX_NOACTIVATE 并立即 SWP_FRAMECHANGED 提至前景层；
    // 2. 临时 AttachThreadInput 到当前前台线程突破 Windows 前台锁，确保 SetForegroundWindow + SetFocus 100% 成功；
    // 3. 绑定默认中文 IME 上下文！
    target.enteringRename = true;
    LONG_PTR ex = GetWindowLongPtrW(target.hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(target.hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    SetWindowPos(target.hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    HWND curFg = GetForegroundWindow();
    const DWORD fgTid = curFg ? GetWindowThreadProcessId(curFg, nullptr) : 0;
    const DWORD myTid = GetCurrentThreadId();
    bool attached = false;
    if (fgTid != 0 && fgTid != myTid) {
        attached = (AttachThreadInput(fgTid, myTid, TRUE) != FALSE);
    }
    AllowSetForegroundWindow(ASFW_ANY);
    SetForegroundWindow(target.hwnd);
    SetActiveWindow(target.hwnd);
    SetFocus(target.hwnd);
    if (attached) {
        AttachThreadInput(fgTid, myTid, FALSE);
    }
    target.enteringRename = false;
    g_renameHadForeground[target.hwnd] = (GetForegroundWindow() == target.hwnd);
    ImmAssociateContextEx(target.hwnd, nullptr, IACE_DEFAULT);

    SetTimer(target.hwnd, kTimerBoxCaret, 500, nullptr);
    RedrawBox(target);
}

void DesktopBoxesWindow::CommitBoxRename(BoxInstance& box, bool apply) {
    if (!box.renaming) return;
    box.renaming = false;
    box.selectingRename = false;
    box.renameImeComp.clear();
    box.hoverHeaderBtn = 0;
    if (box.hwnd) {
        if (GetCapture() == box.hwnd) ReleaseCapture();
        KillTimer(box.hwnd, kTimerBoxCaret);
        LONG_PTR ex = GetWindowLongPtrW(box.hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(box.hwnd, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
        SetWindowPos(box.hwnd, desktop_zorder::ComputeDesktopAnchorInsertAfter(box.hwnd), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    if (apply) {
        const std::wstring clean = desktop_box_logic::SanitizeBoxFolderName(box.renameDraft);
        if (!clean.empty() && clean != box.cfg.title) {
            const std::wstring uniqueFolderName = AllocateUniqueBoxFolderName(clean, box.cfg.id);
            const std::wstring newDir = BoxesStorageRootDir() + L"\\" + uniqueFolderName;
            bool folderRelocatedOk = true;
            if (NormalizePathForCompare(box.folderPath) != NormalizePathForCompare(newDir)) {
                if (!PathExistsAny(newDir) && MovePathSafe(box.folderPath, newDir)) {
                    EnsureBoxMarkerFile(newDir);
                    box.folderPath = newDir;
                } else {
                    const bool newDirExistedBefore = PathExistsAny(newDir);
                    SHCreateDirectoryExW(nullptr, newDir.c_str(), nullptr);
                    EnsureBoxMarkerFile(newDir);
                    size_t failedCount = 0;
                    std::vector<std::pair<std::wstring, std::wstring>> movedEntries;
                    // 遍历真实物理目录全量条目（含 .git / .env 等隐藏文件），杜绝遗漏
                    WIN32_FIND_DATAW fd{};
                    HANDLE hFind = FindFirstFileW((box.folderPath + L"\\*").c_str(), &fd);
                    if (hFind != INVALID_HANDLE_VALUE) {
                        do {
                            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                            if (_wcsicmp(fd.cFileName, kBoxMarkerFile) == 0) continue;
                            const std::wstring src = box.folderPath + L"\\" + fd.cFileName;
                            const std::wstring dst =
                                desktop_box_logic::ResolveUniqueDestPath(newDir, fd.cFileName, PathExistsAny);
                            if (MovePathSafe(src, dst)) {
                                movedEntries.emplace_back(src, dst);
                            } else {
                                ++failedCount;
                                LOG(L"CommitBoxRename: failed to move %s -> %s", src.c_str(), dst.c_str());
                            }
                        } while (FindNextFileW(hFind, &fd));
                        FindClose(hFind);
                    }
                    if (failedCount == 0) {
                        RemoveBoxMarkerFile(box.folderPath);
                        RemoveDirectoryW(box.folderPath.c_str());
                        box.folderPath = newDir;
                    } else {
                        folderRelocatedOk = false;
                        // 原子性回滚：把本次已移入 newDir 的条目全部反向移回原目录，杜绝文件分裂失联
                        for (auto it = movedEntries.rbegin(); it != movedEntries.rend(); ++it) {
                            const std::wstring& origSrc = it->first;
                            const std::wstring& movedDst = it->second;
                            std::wstring restoreDst = origSrc;
                            if (PathExistsAny(restoreDst)) {
                                const std::wstring leaf = std::filesystem::path(origSrc).filename().wstring();
                                restoreDst = desktop_box_logic::ResolveUniqueDestPath(
                                    box.folderPath, leaf, PathExistsAny);
                            }
                            if (!MovePathSafe(movedDst, restoreDst)) {
                                LOG(L"CommitBoxRename: rollback failed %s -> %s",
                                    movedDst.c_str(), restoreDst.c_str());
                            }
                        }
                        if (!newDirExistedBefore) {
                            RemoveBoxMarkerFile(newDir);
                            RemoveDirectoryW(newDir.c_str());
                        }
                        RefreshBoxDirectory(box, true);
                        RedrawBox(box);
                        // 非阻塞异步通知，杜绝在 CommitBoxRename 调用栈内重入模态消息泵导致外部 BoxInstance& 悬空
                        if (box.hwnd && IsWindow(box.hwnd)) {
                            PostMessageW(box.hwnd, kMsgBoxRenameFailed, 0, 0);
                        }
                        return;
                    }
                }
            }
            if (folderRelocatedOk) {
                box.cfg.title = clean;
                RefreshBoxDirectory(box, true);
                PersistAllBoxes();
            }
        }
    }
    RedrawBox(box);
}

void DesktopBoxesWindow::ToggleBoxCollapsed(BoxInstance& box) {
    const std::wstring boxId = box.cfg.id;
    if (box.renaming) {
        CommitBoxRename(box, true);
    }
    BoxInstance* liveBox = FindBoxById(boxId);
    if (!liveBox) return;
    // Pecofence 经典原地标题栏卷起/展开：固定当前左上角 (x, y) 与宽度，仅将高度在完整收纳盒与毛玻璃标题胶囊条间切换！
    liveBox->cfg.collapsed = !liveBox->cfg.collapsed;
    liveBox->hoverHeaderBtn = 0;
    liveBox->hoverItemIdx = -1;
    liveBox->hoverCollapsed = false;
    ApplyBoxWindowGeometry(*liveBox, true);
    PersistAllBoxes();
}

void DesktopBoxesWindow::SortBoxItems(BoxInstance& box) {
    const int mode = box.sortMode;
    std::sort(box.items.begin(), box.items.end(), [mode](const FileItem& a, const FileItem& b) {
        if (a.isDirectory != b.isDirectory) return a.isDirectory > b.isDirectory;
        if (mode == 1) {
            if (a.writeTimeKey != b.writeTimeKey) return a.writeTimeKey > b.writeTimeKey;
        } else if (mode == 2) {
            const int extCmp = _wcsicmp(a.extLower.c_str(), b.extLower.c_str());
            if (extCmp != 0) return extCmp < 0;
        }
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });
}

void DesktopBoxesWindow::PersistAllBoxes() {
    if (!m_callbacks.onBoxesChanged) return;
    std::vector<DesktopBoxConfig> list;
    list.reserve(m_boxes.size());
    for (const auto& b : m_boxes) {
        if (b) list.push_back(b->cfg);
    }
    m_callbacks.onBoxesChanged(list);
}

void DesktopBoxesWindow::RefreshBoxDirectory(BoxInstance& box, bool forceReloadIcons) {
    if (box.folderPath.empty()) {
        const std::wstring uniqueName = AllocateUniqueBoxFolderName(box.cfg.title, box.cfg.id);
        box.folderPath = ResolveAndMigrateBoxStorageFolder(uniqueName);
    }
    SHCreateDirectoryExW(nullptr, box.folderPath.c_str(), nullptr);
    EnsureBoxMarkerFile(box.folderPath);
    const uint64_t sig = ComputeDirectorySignature(box.folderPath);
    if (!forceReloadIcons && sig == box.dirSignature) return;
    box.dirSignature = sig;

    std::unordered_map<std::wstring, FileItem> prevByPath;
    for (auto& old : box.items) {
        prevByPath.emplace(Str::ToLower(old.fullPath), std::move(old));
    }

    std::vector<FileItem> fresh;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((box.folderPath + L"\\*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        const int iconPx = std::clamp(static_cast<int>(std::ceil(44.0f * m_dpiScale)), 64, 128);
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0 || _wcsicmp(fd.cFileName, L"thumbs.db") == 0 ||
                _wcsicmp(fd.cFileName, kBoxMarkerFile) == 0)
                continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0) continue;

            FileItem item;
            item.name = fd.cFileName;
            const std::wstring rawLower = Str::ToLower(fd.cFileName);
            const size_t dotPos = rawLower.find_last_of(L'.');
            item.extLower = (dotPos != std::wstring::npos) ? rawLower.substr(dotPos) : L"";
            // 隐藏 .lnk 后缀使展示如同真实桌面图标般清爽
            if (item.name.size() > 4 && item.extLower == L".lnk") {
                item.name.resize(item.name.size() - 4);
            }
            item.fullPath = box.folderPath + L"\\" + fd.cFileName;
            item.isDirectory = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            item.writeTimeKey = FileTimeKey(fd.ftLastWriteTime);

            auto itOld = prevByPath.find(Str::ToLower(item.fullPath));
            if (!forceReloadIcons && itOld != prevByPath.end() &&
                itOld->second.writeTimeKey == item.writeTimeKey && !itOld->second.icon.Empty()) {
                item.icon = std::move(itOld->second.icon);
                item.gpuBmp = std::move(itOld->second.gpuBmp);
            } else {
                if (item.isDirectory) {
                    item.icon = MacAppIcons::TryRenderForTarget(item.fullPath, item.name, iconPx, true);
                }
                if (item.icon.Empty()) {
                    item.icon = IconExtractor::Extract(item.fullPath, iconPx);
                }
            }
            fresh.push_back(std::move(item));
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    box.items = std::move(fresh);
    SortBoxItems(box);
}

int DesktopBoxesWindow::HitTestHeaderButton(const BoxInstance& box, float localX, float localY) const {
    if (localY < 5.0f || localY > kHeaderHeightDip - 3.0f) return 0;
    const float w = EffectiveWidthDip(box.cfg);
    // macOS Tahoe 极简标题栏：常态仅保留 2 枚微按钮 [⋯ 更多菜单 1] [▴/▾ 卷起展开 3]，释放 +100 DIP 完整展示收纳筐名称！
    // 重命名态原地复用 2 枚操作微按钮：[✓ 确认 7] [× 取消 8]，永不锁死！
    if (box.renaming) {
        if (localX >= w - 32.0f && localX <= w - 9.0f) return 8;
        if (localX >= w - 58.0f && localX <= w - 35.0f) return 7;
        return 0;
    }
    if (localX >= w - 32.0f && localX <= w - 9.0f) return 3;
    if (localX >= w - 58.0f && localX <= w - 35.0f) return 1;
    return 0;
}

int DesktopBoxesWindow::HitTestFileItem(const BoxInstance& box, float localX, float localY) const {
    if (box.cfg.collapsed) return -1;
    const float bodyTop = kHeaderHeightDip + 4.0f;
    const float bodyBottom = box.cfg.height - 8.0f;
    if (localX < 8.0f || localX > box.cfg.width - 8.0f || localY < bodyTop || localY > bodyBottom) {
        return -1;
    }

    const int cols = desktop_box_logic::ComputeGridColumns(box.cfg.width);
    const float gridW = box.cfg.width - 20.0f;
    const float cellW = gridW / static_cast<float>(cols);
    const float contentY = (localY - bodyTop) + box.scrollDip;
    if (contentY < 0.0f) return -1;

    const int col = std::clamp(static_cast<int>( (localX - 10.0f) / cellW ), 0, cols - 1);
    const int row = static_cast<int>(contentY / kCellHeightDip);
    const int idx = row * cols + col;
    if (idx < 0 || static_cast<size_t>(idx) >= box.items.size()) return -1;
    return idx;
}

void DesktopBoxesWindow::RedrawBox(BoxInstance& box) {
    const float s = m_dpiScale;
    const float wDip = EffectiveWidthDip(box.cfg);
    const float hDip = EffectiveHeightDip(box.cfg);
    const float wPx = box.glass.CardWidthPx();
    const float hPx = box.glass.CardHeightPx();
    const float rPx = std::round((box.cfg.collapsed ? 15.0f : m_cornerRadiusDip) * s);
    const D2D1_COLOR_F accentCol = AccentColorForName(box.cfg.accent, 0.96f);
    const auto bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    const int cols = desktop_box_logic::ComputeGridColumns(wDip);
    const int totalRows = static_cast<int>((box.items.size() + cols - 1) / cols);
    const float bodyH = box.cfg.collapsed ? 0.0f : std::max(0.0f, hDip - kHeaderHeightDip - 12.0f);
    box.maxScrollDip = box.cfg.collapsed ? 0.0f : std::max(0.0f, totalRows * kCellHeightDip - bodyH);
    box.scrollDip = mathx::Clamp(box.scrollDip, 0.0f, box.maxScrollDip);

    box.glass.DrawForeground([&](ID2D1DeviceContext* ctx) {
        ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const bool darkFg = box.effectiveDark;

        if (m_pureLiquidStyle && m_glassEnabled && !box.renaming && !box.dropHighlight) {
            LiquidGlass::DrawLumeLiquidGlassFrame(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, darkFg, s);
        } else {
            // 统一使用与文件夹映射、剪贴板小组件一致的经典 macOS 柔雾毛玻璃外壳（DrawGlassShell）
            LiquidGlass::DrawGlassShell(ctx, D2D1::RectF(0.0f, 0.0f, wPx, hPx), rPx, darkFg, s,
                                        box.renaming || box.dropHighlight);
        }

        winrt::com_ptr<ID2D1SolidColorBrush> textB, textShadowB, subB, sepB, accentB, accentSoftB, hoverB,
            btnHoverB, delHoverB, gripB;
        const D2D1_COLOR_F fgCol = m_resolvedTheme.tooltipText.ToD2D();
        ctx->CreateSolidColorBrush(fgCol, textB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.36f)
                   : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.38f),
            textShadowB.put());
        D2D1_COLOR_F subCol = fgCol;
        subCol.a *= 0.68f;
        ctx->CreateSolidColorBrush(subCol, subB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.12f) : D2D1::ColorF(0, 0, 0, 0.08f), sepB.put());
        ctx->CreateSolidColorBrush(accentCol, accentB.put());
        ctx->CreateSolidColorBrush(AccentColorForName(box.cfg.accent, 0.22f), accentSoftB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.08f), hoverB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0, 0, 0, 0.12f),
            btnHoverB.put());
        ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.27f, 0.23f, 0.88f), delHoverB.put());
        ctx->CreateSolidColorBrush(
            darkFg ? D2D1::ColorF(1, 1, 1, 0.30f) : D2D1::ColorF(0, 0, 0, 0.22f), gripB.put());

        auto drawCrispText = [&](const std::wstring& txt, IDWriteTextFormat* fmt, const D2D1_RECT_F& rawRc,
                                 ID2D1Brush* fgB, D2D1_DRAW_TEXT_OPTIONS opts = D2D1_DRAW_TEXT_OPTIONS_CLIP) {
            if (!fmt || txt.empty()) return;
            const D2D1_RECT_F rc =
                D2D1::RectF(std::round(rawRc.left), std::round(rawRc.top), std::round(rawRc.right),
                            std::round(rawRc.bottom));
            if (textShadowB) {
                const D2D1_RECT_F shRc =
                    D2D1::RectF(rc.left, rc.top + std::max(0.7f, 0.75f * s), rc.right,
                                rc.bottom + std::max(0.7f, 0.75f * s));
                ctx->DrawText(txt.c_str(), static_cast<UINT32>(txt.size()), fmt, shRc, textShadowB.get(), opts);
            }
            ctx->DrawText(txt.c_str(), static_cast<UINT32>(txt.size()), fmt, rc, fgB, opts);
        };

        if (box.dropHighlight || box.magnetSnapped) {
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(1.5f * s, 1.5f * s, wPx - 1.5f * s, hPx - 1.5f * s), rPx, rPx),
                accentB.get(), (box.dropHighlight ? 2.2f : 1.7f) * s);
        }

        DrawMacFolderBadge(ctx, 14.0f * s, 11.0f * s, 18.5f * s, accentCol);

        if (box.renaming) {
            const float rightLimitDip = std::max(96.0f, wDip - 64.0f);
            const D2D1_RECT_F editRc = D2D1::RectF(38.0f * s, 7.5f * s, rightLimitDip * s, 32.5f * s);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(editRc, 7.5f * s, 7.5f * s), hoverB.get());
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(editRc, 7.5f * s, 7.5f * s), accentB.get(), 1.4f * s);
            IDWriteTextFormat* editFmt = box.titleEditFmt ? box.titleEditFmt.get() : box.titleFmt.get();
            if (editFmt && m_gfx && m_gfx->DWriteFactory()) {
                const D2D1_RECT_F tr = D2D1::RectF(44.0f * s, 7.5f * s, (rightLimitDip - 4.0f) * s, 32.5f * s);
                box.renameEdit.imeComp = box.renameImeComp;
                box.renameCaretRes = text_edit::DrawEditableText(
                    ctx, m_gfx->DWriteFactory(), editFmt, tr, box.renameDraft, L"输入收纳筐名称…",
                    box.renameEdit, true, box.renameCaretOn, false, box.effectiveDark, s, textB.get(), subB.get());
            }
        } else {
            const std::wstring countStr = std::to_wstring(box.items.size());
            const std::wstring headerTitle = box.cfg.title + L" (" + countStr + L")";
            if (box.titleFmt) {
                const float rightLimitDip = std::max(96.0f, wDip - 64.0f);
                D2D1_RECT_F tr = D2D1::RectF(39.0f * s, 6.0f * s, rightLimitDip * s, 35.0f * s);
                drawCrispText(headerTitle, box.titleFmt.get(), tr, textB.get());
            }
        }

        auto drawHdrBtn = [&](int btnId, float rightOffDip, const wchar_t* glyph, bool active = false,
                              bool danger = false, bool confirm = false) {
            const D2D1_RECT_F br = D2D1::RectF(std::round((wDip - rightOffDip) * s), std::round(9.5f * s),
                                               std::round((wDip - rightOffDip + 21.0f) * s),
                                               std::round(31.5f * s));
            const bool isHov = (box.hoverHeaderBtn == btnId);
            // macOS Tahoe 轻盈玻璃微按钮：常态无厚重底块，悬停/激活时柔和亮起，视觉高度纯净
            if (isHov || active || confirm) {
                ID2D1Brush* bg = btnHoverB.get();
                if (isHov && danger && delHoverB) bg = delHoverB.get();
                else if (confirm) bg = accentB.get();
                else if (active && !isHov) bg = accentSoftB.get();
                ctx->FillRoundedRectangle(D2D1::RoundedRect(br, 7.0f * s, 7.0f * s), bg);
            }
            if (box.badgeFmt) {
                ctx->DrawText(glyph, static_cast<UINT32>(wcslen(glyph)), box.badgeFmt.get(), br,
                              (isHov || confirm || active) ? textB.get() : subB.get());
            }
        };
        if (box.renaming) {
            drawHdrBtn(7, 57.0f, L"✓", false, false, true);
            drawHdrBtn(8, 32.0f, L"×", false, true, false);
        } else {
            drawHdrBtn(1, 57.0f, L"⋯");
            drawHdrBtn(3, 32.0f, box.cfg.collapsed ? L"▾" : L"▴", box.cfg.collapsed);
        }

        if (box.cfg.collapsed) {
            return;
        }

        // 极轻柔和发丝分隔线，避免厚重暗色隔断感
        ctx->DrawLine(D2D1::Point2F(14.0f * s, kHeaderHeightDip * s),
                      D2D1::Point2F((wDip - 14.0f) * s, kHeaderHeightDip * s), sepB.get(), std::max(0.8f, 0.75f * s));

        // 2. 文件图标自适应网格区（带严格裁剪）
        const D2D1_RECT_F clipRc =
            D2D1::RectF(8.0f * s, (kHeaderHeightDip + 3.0f) * s, (wDip - 8.0f) * s, (hDip - 8.0f) * s);
        ctx->PushAxisAlignedClip(clipRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (box.items.empty()) {
            const std::wstring hint = L"拖入桌面文件归档 · 双击标题栏卷起 · 点击「⋯」管理与整理";
            if (box.hintFmt) {
                D2D1_RECT_F hr = D2D1::RectF(18.0f * s, (kHeaderHeightDip + 16.0f) * s, (wDip - 18.0f) * s,
                                             (hDip - 16.0f) * s);
                drawCrispText(hint, box.hintFmt.get(), hr, subB.get());
            }
        } else {
            const float gridW = wDip - 20.0f;
            const float cellW = gridW / static_cast<float>(cols);

            for (size_t i = 0; i < box.items.size(); ++i) {
                const int col = static_cast<int>(i % cols);
                const int row = static_cast<int>(i / cols);
                const float cellX = 10.0f + col * cellW;
                const float cellY = (kHeaderHeightDip + 4.0f) + row * kCellHeightDip - box.scrollDip;
                if (cellY + kCellHeightDip < kHeaderHeightDip || cellY > hDip) continue;

                const bool isHov = (static_cast<int>(i) == box.hoverItemIdx);
                const bool isSel = (static_cast<int>(i) == box.selectedItemIdx);
                const float iconDip = 40.0f;
                constexpr float kNameGapDip = 4.0f;
                constexpr float kNameHeightDip = 28.0f;
                constexpr float kContentHDip = 40.0f + kNameGapDip + kNameHeightDip;
                const float symPadYDip = std::max(4.0f, (kCellHeightDip - kContentHDip) * 0.5f);

                const float liftDip = isHov ? -1.8f : 0.0f;
                const float ix = std::round((cellX + (cellW - iconDip) * 0.5f) * s);
                const float iy = std::round((cellY + symPadYDip + liftDip) * s);
                const float nameTop = std::round((cellY + symPadYDip + iconDip + kNameGapDip) * s);
                const float nameBot = std::round(nameTop + kNameHeightDip * s);

                if (isHov || isSel) {
                    const float pillPadY = 4.0f * s;
                    const D2D1_RECT_F cellRc = D2D1::RectF((cellX + 4.0f) * s, (cellY + symPadYDip) * s - pillPadY,
                                                           (cellX + cellW - 4.0f) * s, nameBot + pillPadY);
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(cellRc, 10.0f * s, 10.0f * s), hoverB.get());
                    if (isSel) {
                        ctx->DrawRoundedRectangle(D2D1::RoundedRect(cellRc, 10.0f * s, 10.0f * s), accentB.get(),
                                                  1.4f * s);
                    }
                }

                auto& item = box.items[i];
                if (!item.gpuBmp && !item.icon.Empty()) {
                    ctx->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(item.icon.width),
                                                  static_cast<UINT32>(item.icon.height)),
                                      item.icon.bgra.data(), static_cast<UINT32>(item.icon.width) * 4,
                                      bmpProps, item.gpuBmp.put());
                }

                if (item.gpuBmp) {
                    ctx->DrawBitmap(item.gpuBmp.get(),
                                    D2D1::RectF(ix, iy, ix + std::round(iconDip * s), iy + std::round(iconDip * s)),
                                    1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                } else {
                    DrawMacFolderBadge(ctx, ix, iy, iconDip * s, accentCol);
                }

                if (box.itemFmt) {
                    const D2D1_RECT_F nameRc =
                        D2D1::RectF(std::round((cellX + 3.0f) * s), nameTop,
                                    std::round((cellX + cellW - 3.0f) * s), nameBot);
                    drawCrispText(item.name, box.itemFmt.get(), nameRc, textB.get(),
                                  D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                }
            }
        }

        ctx->PopAxisAlignedClip();

        // 3. 滚动条与右下角可自由拖拽缩放斜纹指示器
        if (box.maxScrollDip > 1.0f) {
            const float trackTop = (kHeaderHeightDip + 8.0f) * s;
            const float trackBot = (hDip - 16.0f) * s;
            const float trackLen = std::max(20.0f, trackBot - trackTop);
            const float thumbLen =
                std::max(18.0f * s, trackLen * (bodyH / (bodyH + box.maxScrollDip)));
            const float thumbY =
                trackTop + (trackLen - thumbLen) * (box.scrollDip / box.maxScrollDip);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF((wDip - 6.5f) * s, thumbY, (wDip - 3.5f) * s, thumbY + thumbLen),
                                  1.5f * s, 1.5f * s),
                gripB.get());
        }

        // 右下角精致双斜线缩放手柄，直观提示可自由拖拽调整大小
        ctx->DrawLine(D2D1::Point2F((wDip - 13.0f) * s, (hDip - 5.5f) * s),
                      D2D1::Point2F((wDip - 5.5f) * s, (hDip - 13.0f) * s), gripB.get(), 1.3f * s);
        ctx->DrawLine(D2D1::Point2F((wDip - 9.0f) * s, (hDip - 5.5f) * s),
                      D2D1::Point2F((wDip - 5.5f) * s, (hDip - 9.0f) * s), gripB.get(), 1.3f * s);
    });
}

size_t DesktopBoxesWindow::MoveFilesIntoBox(BoxInstance& box, const std::vector<std::wstring>& paths) {
    if (paths.empty()) return 0;
    SHCreateDirectoryExW(nullptr, box.folderPath.c_str(), nullptr);
    EnsureBoxMarkerFile(box.folderPath);
    const std::wstring dstNorm = NormalizePathForCompare(box.folderPath);

    size_t moved = 0;
    for (const auto& src : paths) {
        if (src.empty()) continue;
        if (IsSameOrSubPath(src, box.folderPath)) continue;
        if (NormalizePathForCompare(Str::ParentDirectory(src)) == dstNorm) continue;

        const std::wstring fileName = std::filesystem::path(src).filename().wstring();
        if (fileName.empty()) continue;

        const std::wstring uniqueDst =
            desktop_box_logic::ResolveUniqueDestPath(box.folderPath, fileName, PathExistsAny);
        if (MovePathSafe(src, uniqueDst)) {
            ++moved;
        }
    }

    if (moved > 0) {
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, DesktopRootDir().c_str(), nullptr);
        RefreshBoxDirectory(box, true);
        RedrawBox(box);
    }
    return moved;
}

void DesktopBoxesWindow::MoveItemBackToDesktopByPath(BoxInstance& box, const std::wstring& srcPath) {
    if (srcPath.empty() || !PathExistsAny(srcPath)) return;
    const std::wstring desk = DesktopRootDir();
    const std::wstring fileName = std::filesystem::path(srcPath).filename().wstring();
    if (fileName.empty()) return;
    const std::wstring dst = desktop_box_logic::ResolveUniqueDestPath(desk, fileName, PathExistsAny);
    if (MovePathSafe(srcPath, dst)) {
        RefreshBoxDirectory(box, true);
        RedrawBox(box);
    }
}

void DesktopBoxesWindow::MoveItemBackToDesktop(BoxInstance& box, size_t itemIdx) {
    if (itemIdx >= box.items.size()) return;
    const std::wstring src = box.items[itemIdx].fullPath;
    MoveItemBackToDesktopByPath(box, src);
}

void DesktopBoxesWindow::CreateNewBox(DockConfig& config) {
    const int nextNum = static_cast<int>(config.desktopBoxes.size()) + 1;
    std::wstring title = (nextNum == 3) ? L"图片与素材" : (L"桌面收纳框 " + std::to_wstring(nextNum));
    static const wchar_t* kAccents[] = {L"blue", L"amber", L"emerald", L"purple", L"graphite"};

    DesktopBoxConfig nb;
    nb.id = L"box_" + std::to_wstring(GetTickCount64() & 0xFFFFFFu);
    nb.title = title;
    nb.width = 280.0f;
    nb.height = 236.0f;
    nb.x = std::max(80.0f, m_monWidthDip - 300.0f - static_cast<float>((nextNum - 1) % 3) * 296.0f);
    nb.y = 64.0f + static_cast<float>((nextNum - 1) / 3) * 256.0f;
    nb.accent = kAccents[(nextNum - 1) % ARRAYSIZE(kAccents)];

    config.desktopBoxesEnabled = true;
    config.desktopBoxes.push_back(nb);
    config.Save();

    if (m_enabled) {
        CreateBoxInstance(nb);
    }
}

size_t DesktopBoxesWindow::AutoOrganizeDesktopFiles(DockConfig& config) {
    const std::wstring desk = DesktopRootDir();
    if (desk.empty()) return 0;

    if (config.desktopBoxes.empty()) {
        config.desktopBoxes = DefaultBoxes(m_monWidthDip);
    }

    // 搜集所有收纳框文件夹名（防止误把收纳框目录本身移入其他收纳框）
    std::unordered_set<std::wstring> boxNamesLower;
    BoxInstance* workBox = nullptr;
    BoxInstance* docsBox = nullptr;
    BoxInstance* mediaBox = nullptr;
    for (auto& b : m_boxes) {
        if (!b) continue;
        boxNamesLower.insert(Str::ToLower(std::filesystem::path(b->folderPath).filename().wstring()));
        boxNamesLower.insert(Str::ToLower(desktop_box_logic::SanitizeBoxFolderName(b->cfg.title)));
        if (b->cfg.title.find(L"文档") != std::wstring::npos || b->cfg.id == L"box_docs") docsBox = b.get();
        else if (b->cfg.title.find(L"图") != std::wstring::npos ||
                 b->cfg.title.find(L"素材") != std::wstring::npos)
            mediaBox = b.get();
        else if (!workBox) workBox = b.get();
    }
    if (!workBox && !m_boxes.empty()) workBox = m_boxes.front().get();
    if (!workBox) return 0;

    size_t totalMoved = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((desk + L"\\*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0) continue;
            const std::wstring fname = fd.cFileName;
            if (desktop_box_logic::ShouldSkipDesktopAutoOrganize(fname, boxNamesLower)) continue;

            // 保留桌面上的应用程序快捷方式 (.lnk / .url) 在原位，仅自动归类散落文档、图片、压缩包、源码等工作文件！
            const std::wstring lower = Str::ToLower(fname);
            if ((lower.size() > 4 && lower.substr(lower.size() - 4) == L".lnk") ||
                (lower.size() > 4 && lower.substr(lower.size() - 4) == L".url")) {
                continue;
            }

            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const std::wstring cat = desktop_box_logic::ClassifyDesktopFileCategory(fname, isDir);
            BoxInstance* targetBox = workBox;
            if (cat == L"docs" && docsBox) targetBox = docsBox;
            else if (cat == L"media" && mediaBox) targetBox = mediaBox;

            SHCreateDirectoryExW(nullptr, targetBox->folderPath.c_str(), nullptr);
            EnsureBoxMarkerFile(targetBox->folderPath);
            const std::wstring src = desk + L"\\" + fname;
            const std::wstring dst =
                desktop_box_logic::ResolveUniqueDestPath(targetBox->folderPath, fname, PathExistsAny);
            if (MovePathSafe(src, dst)) {
                ++totalMoved;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    for (auto& b : m_boxes) {
        if (b) {
            RefreshBoxDirectory(*b, true);
            RedrawBox(*b);
        }
    }
    return totalMoved;
}

void DesktopBoxesWindow::DissolveBoxToDesktop(const std::wstring& boxId) {
    const std::wstring desk = DesktopRootDir();
    for (size_t i = 0; i < m_boxes.size(); ++i) {
        auto& b = m_boxes[i];
        if (!b || b->cfg.id != boxId) continue;

        size_t failedCount = 0;
        if (!b->folderPath.empty() && GetFileAttributesW(b->folderPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            WIN32_FIND_DATAW fd{};
            HANDLE hFind = FindFirstFileW((b->folderPath + L"\\*").c_str(), &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    const std::wstring srcPath = b->folderPath + L"\\" + fd.cFileName;
                    if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0 ||
                        _wcsicmp(fd.cFileName, L"thumbs.db") == 0 ||
                        _wcsicmp(fd.cFileName, kBoxMarkerFile) == 0) {
                        continue;
                    }
                    const std::wstring dst =
                        desktop_box_logic::ResolveUniqueDestPath(desk, fd.cFileName, PathExistsAny);
                    if (!MovePathSafe(srcPath, dst)) {
                        ++failedCount;
                        LOG(L"DissolveBoxToDesktop: failed to move %s -> %s", srcPath.c_str(), dst.c_str());
                    }
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
            if (failedCount == 0) {
                const std::wstring ini = b->folderPath + L"\\desktop.ini";
                const std::wstring thumbs = b->folderPath + L"\\thumbs.db";
                if (PathExistsAny(ini)) {
                    SetFileAttributesW(ini.c_str(), FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(ini.c_str());
                }
                if (PathExistsAny(thumbs)) {
                    SetFileAttributesW(thumbs.c_str(), FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(thumbs.c_str());
                }
                RemoveBoxMarkerFile(b->folderPath);
                RemoveDirectoryW(b->folderPath.c_str());
            }
        }
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, desk.c_str(), nullptr);

        // BUG-P0-09 铁律：若有文件/文件夹未能移回桌面（如跨卷失败或文件被占用），严禁删除收纳盒配置与窗口！
        if (failedCount > 0) {
            const HWND ownerHwnd = b->hwnd;
            const std::wstring msg = L"有 " + std::to_wstring(failedCount) +
                                     L" 个文件或文件夹正被占用或无法移回桌面，已中止解散此收纳筐以确保零文件丢失。\n"
                                     L"请关闭占用程序后再试，或右键打开收纳筐目录手动处理。";
            MessageBoxW(ownerHwnd, msg.c_str(), L"MacDock 桌面收纳筐", MB_OK | MB_ICONWARNING);
            if (BoxInstance* live = FindBoxById(boxId)) {
                RefreshBoxDirectory(*live, true);
                RedrawBox(*live);
            }
            return;
        }

        if (b->dropTarget) {
            if (b->hwnd) RevokeDragDrop(b->hwnd);
            b->dropTarget->Release();
            b->dropTarget = nullptr;
        }
        if (b->hwnd) {
            KillTimer(b->hwnd, kTimerBoxSync);
            DestroyWindow(b->hwnd);
            b->hwnd = nullptr;
        }
        m_boxes.erase(m_boxes.begin() + static_cast<ptrdiff_t>(i));
        PersistAllBoxes();
        if (m_boxes.empty() && m_callbacks.onAllBoxesDeleted) {
            m_enabled = false;
            m_callbacks.onAllBoxesDeleted();
        }
        return;
    }
}

void DesktopBoxesWindow::DissolveAllBoxesToDesktop() {
    std::vector<std::wstring> allIds;
    allIds.reserve(m_boxes.size());
    for (const auto& b : m_boxes) {
        if (b) allIds.push_back(b->cfg.id);
    }
    if (allIds.empty()) {
        m_enabled = false;
        if (m_callbacks.onAllBoxesDeleted) m_callbacks.onAllBoxesDeleted();
        return;
    }
    for (const auto& id : allIds) {
        DissolveBoxToDesktop(id);
    }
}

void DesktopBoxesWindow::ShowBoxContextMenu(BoxInstance& box, int itemIdx, int screenX, int screenY) {
    if (!m_contextMenu) return;

    std::vector<ContextMenuItem> menu;
    if (itemIdx >= 0 && static_cast<size_t>(itemIdx) < box.items.size()) {
        const auto& it = box.items[itemIdx];
        menu = {
            {kCmdItemOpen, L"打开「" + it.name + L"」", true, false, false, false},
            {kCmdItemReveal, L"在资源管理器中显示", true, false, false, false},
            {kCmdItemMoveDesktop, L"移回桌面原处", true, false, false, false},
            ContextMenuItem::Separator(),
            {kCmdItemTrash, L"移到废纸篓", true, false, true, false},
        };
    } else {
        menu = {
            {kCmdBoxRename, L"✏️ 自定义重命名收纳筐…", true, false, false, false},
            {kCmdBoxToggleCollapse,
             box.cfg.collapsed ? L"▾ 原地展开文件夹收纳筐" : L"▴ 原地卷起为毛玻璃标题栏胶囊 (Pecofence)", true,
             box.cfg.collapsed, false, false},
            {kCmdBoxOpenFolder, L"在资源管理器打开「" + box.cfg.title + L"」", true, false, false, false},
            {kCmdBoxAddFiles, L"选择文件放入此收纳筐…", true, false, false, false},
            {kCmdBoxAutoOrganize, L"✦ 一键归类桌面散落文件", true, false, false, false},
            {kCmdBoxNewBox, L"➕ 新建桌面文件收纳筐", true, false, false, false},
            ContextMenuItem::Separator(),
            {kCmdBoxSortName, L"⇅ 排序：按名称 (A → Z)", true, box.sortMode == 0, false, false},
            {kCmdBoxSortTime, L"⇅ 排序：按修改时间 (最新优先)", true, box.sortMode == 1, false, false},
            {kCmdBoxSortType, L"⇅ 排序：按文件类型归类", true, box.sortMode == 2, false, false},
            ContextMenuItem::Separator(),
            {kCmdBoxAccentBlue, L"配色：Sequoia 海湾蓝", true, box.cfg.accent == L"blue", false, false},
            {kCmdBoxAccentAmber, L"配色：Sonoma 琥珀金", true, box.cfg.accent == L"amber", false, false},
            {kCmdBoxAccentEmerald, L"配色：翡翠森林绿", true, box.cfg.accent == L"emerald", false, false},
            {kCmdBoxAccentPurple, L"配色：极光星云紫", true, box.cfg.accent == L"purple", false, false},
            {kCmdBoxAccentGraphite, L"配色：深空石墨灰", true, box.cfg.accent == L"graphite", false, false},
            ContextMenuItem::Separator(),
            {kCmdBoxSettings, L"桌面收纳筐与小组件设置…", true, false, false, false},
            // 支持随时删除单个或最后一个桌面文件收纳筐，所有文件 100% 无损移回桌面！
            {kCmdBoxDissolve, L"🗑 删除此收纳筐（文件无损放回桌面）", true, false, true, false},
        };
        if (m_boxes.size() > 1) {
            menu.push_back(
                {kCmdBoxDissolveAll, L"🗑 删除全部桌面收纳筐（关闭收纳筐）", true, false, true, false});
        }
    }

    const std::wstring boxId = box.cfg.id;
    const std::wstring itemPath =
        (itemIdx >= 0 && static_cast<size_t>(itemIdx) < box.items.size()) ? box.items[itemIdx].fullPath : L"";
    const Theme menuTheme = box.effectiveDark ? Theme::Dark(true) : Theme::Light(true);
    m_contextMenu->Show(screenX, screenY, menu, menuTheme, m_dpiScale,
                        [this, boxId, itemPath](int cmd) {
                            BoxInstance* boxPtr = FindBoxById(boxId);
                            if (!boxPtr) return;

                            switch (cmd) {
                                case kCmdItemOpen:
                                    if (!itemPath.empty() && PathExistsAny(itemPath)) {
                                        Launcher::Launch(itemPath);
                                    }
                                    break;
                                case kCmdItemReveal:
                                    if (!itemPath.empty() && PathExistsAny(itemPath)) {
                                        Launcher::OpenFileLocation(itemPath);
                                    }
                                    break;
                                case kCmdItemMoveDesktop:
                                    if (!itemPath.empty()) {
                                        MoveItemBackToDesktopByPath(*boxPtr, itemPath);
                                        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, DesktopRootDir().c_str(),
                                                       nullptr);
                                    }
                                    break;
                                case kCmdItemTrash:
                                    if (!itemPath.empty() && PathExistsAny(itemPath)) {
                                        const HWND ownerHwnd = boxPtr->hwnd;
                                        Launcher::MoveFilesToRecycleBin({itemPath}, ownerHwnd);
                                        // BUG-P0-13：SHFileOperationW 模态返回后必须重新按 boxId 校验存活，绝不解引用旧指针！
                                        if (BoxInstance* live = FindBoxById(boxId)) {
                                            RefreshBoxDirectory(*live, true);
                                            RedrawBox(*live);
                                        }
                                    }
                                    break;
                                case kCmdBoxOpenFolder:
                                    Launcher::Launch(boxPtr->folderPath);
                                    break;
                                case kCmdBoxAddFiles: {
                                    std::vector<wchar_t> buf(16384, L'\0');
                                    OPENFILENAMEW ofn{};
                                    ofn.lStructSize = sizeof(ofn);
                                    ofn.hwndOwner = boxPtr->hwnd;
                                    ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
                                    ofn.lpstrFile = buf.data();
                                    ofn.nMaxFile = static_cast<DWORD>(buf.size());
                                    ofn.lpstrTitle = L"选择要移入此收纳框的文件（可多选）";
                                    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT |
                                                OFN_EXPLORER | OFN_NOCHANGEDIR;
                                    if (GetOpenFileNameW(&ofn)) {
                                        std::vector<std::wstring> sel;
                                        const wchar_t* p = buf.data();
                                        std::wstring first = p;
                                        p += first.size() + 1;
                                        if (*p == L'\0') {
                                            sel.push_back(first);
                                        } else {
                                            while (*p != L'\0') {
                                                std::wstring leaf = p;
                                                sel.push_back(first + L"\\" + leaf);
                                                p += leaf.size() + 1;
                                            }
                                        }
                                        // BUG-P0-13：GetOpenFileNameW 模态返回后必须重新按 boxId 查找存活实例！
                                        if (BoxInstance* live = FindBoxById(boxId)) {
                                            MoveFilesIntoBox(*live, sel);
                                        }
                                    }
                                    break;
                                }
                                case kCmdBoxAutoOrganize: {
                                    DockConfig dummy;
                                    for (const auto& b : m_boxes) {
                                        if (b) dummy.desktopBoxes.push_back(b->cfg);
                                    }
                                    AutoOrganizeDesktopFiles(dummy);
                                    break;
                                }
                                case kCmdBoxNewBox: {
                                    const int nextNum = static_cast<int>(m_boxes.size()) + 1;
                                    static const wchar_t* kAccs[] = {L"blue", L"amber", L"emerald", L"purple", L"graphite"};
                                    DesktopBoxConfig nb;
                                    nb.id = L"box_" + std::to_wstring(GetTickCount64() & 0xFFFFFFu);
                                    nb.title = L"桌面收纳筐 " + std::to_wstring(nextNum);
                                    nb.width = 280.0f;
                                    nb.height = 236.0f;
                                    nb.x = std::max(80.0f, m_monWidthDip - 300.0f - static_cast<float>((nextNum - 1) % 3) * 296.0f);
                                    nb.y = 64.0f + static_cast<float>((nextNum - 1) / 3) * 256.0f;
                                    nb.accent = kAccs[(nextNum - 1) % ARRAYSIZE(kAccs)];
                                    CreateBoxInstance(nb);
                                    PersistAllBoxes();
                                    break;
                                }
                                case kCmdBoxRename:
                                    BeginBoxRename(*boxPtr);
                                    break;
                                case kCmdBoxToggleCollapse:
                                    ToggleBoxCollapsed(*boxPtr);
                                    break;
                                case kCmdBoxSortName:
                                case kCmdBoxSortTime:
                                case kCmdBoxSortType:
                                    boxPtr->sortMode = cmd - kCmdBoxSortName;
                                    SortBoxItems(*boxPtr);
                                    RedrawBox(*boxPtr);
                                    break;
                                case kCmdBoxAccentBlue:
                                case kCmdBoxAccentAmber:
                                case kCmdBoxAccentEmerald:
                                case kCmdBoxAccentPurple:
                                case kCmdBoxAccentGraphite: {
                                    static const wchar_t* kNames[] = {L"blue", L"amber", L"emerald", L"purple",
                                                                      L"graphite"};
                                    boxPtr->cfg.accent = kNames[cmd - kCmdBoxAccentBlue];
                                    RedrawBox(*boxPtr);
                                    PersistAllBoxes();
                                    break;
                                }
                                case kCmdBoxDissolve:
                                    DissolveBoxToDesktop(boxId);
                                    break;
                                case kCmdBoxDissolveAll: {
                                    std::vector<std::wstring> allIds;
                                    for (const auto& b : m_boxes) {
                                        if (b) allIds.push_back(b->cfg.id);
                                    }
                                    for (const auto& id : allIds) {
                                        DissolveBoxToDesktop(id);
                                    }
                                    break;
                                }
                                case kCmdBoxSettings:
                                    if (m_callbacks.onOpenBoxSettings) m_callbacks.onOpenBoxSettings();
                                    break;
                            }
                        }, ContextMenuSource::DesktopBox);
}

LRESULT CALLBACK DesktopBoxesWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    BoxInstance* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<BoxInstance*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<BoxInstance*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return (self && self->owner) ? self->owner->HandleMessage(hwnd, *self, msg, wParam, lParam)
                                 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DesktopBoxesWindow::HandleMessage(HWND hwnd, BoxInstance& box, UINT msg, WPARAM wParam, LPARAM lParam) {
    const float padDip = box.glass.ShadowPadPx() / m_dpiScale;
    switch (msg) {
        case kMsgBoxRenameFailed:
            MessageBoxW(hwnd,
                        L"部分文件或文件夹正在被占用，未能完成收纳筐目录迁移，已完整回滚并保留原目录确保零数据丢失。",
                        L"MacDock 桌面收纳筐", MB_OK | MB_ICONWARNING);
            return 0;

        case WM_APP + 20: {
            if (wParam == 1 && !box.renaming) {
                BeginBoxRename(box);
            }
            const int padInt = static_cast<int>(std::lround(box.glass.ShadowPadPx())) & 0xFF;
            const int s0 = static_cast<int>(box.renameEdit.SelStart()) & 0xFF;
            const int s1 = static_cast<int>(box.renameEdit.SelEnd()) & 0xFF;
            return static_cast<LRESULT>((box.renaming ? 1 : 0) | (s0 << 8) | (s1 << 16) | (padInt << 24));
        }

        case WM_MOUSEACTIVATE:
            return box.renaming ? MA_ACTIVATE : MA_NOACTIVATE;

        case WM_KILLFOCUS:
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE && box.renaming) {
                if (GetForegroundWindow() == hwnd) {
                    g_renameHadForeground[hwnd] = true;
                }
            } else if (LOWORD(wParam) == WA_INACTIVE && box.renaming && !box.enteringRename) {
                const HWND nextActive = reinterpret_cast<HWND>(lParam);
                const bool switchedToSameThreadWnd = (nextActive != nullptr && nextActive != hwnd);
                const auto itFg = g_renameHadForeground.find(hwnd);
                const bool hadRealFg = (itFg != g_renameHadForeground.end() && itFg->second);
                if (switchedToSameThreadWnd || (hadRealFg && GetForegroundWindow() != hwnd)) {
                    CommitBoxRename(box, true);
                }
            }
            return 0;

        case WM_CAPTURECHANGED:
            box.selectingRename = false;
            box.draggingMove = false;
            box.movedDuringDrag = false;
            box.resizing = false;
            box.resizeEdge = desktop_box_logic::BoxResizeEdge::None;
            box.pressedItemIdx = -1;
            box.draggingItem = false;
            if (box.magnetSnapped) {
                box.magnetSnapped = false;
                RedrawBox(box);
            }
            return 0;

        case WM_WINDOWPOSCHANGING: {
            // UX-02：抗 Win+D 精确锚定在桌面层正上方、所有普通应用窗口下方（重命名焦点态除外）
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (wp && !box.renaming) {
                wp->hwndInsertAfter = desktop_zorder::ComputeDesktopAnchorInsertAfter(hwnd);
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerBoxSync) {
                if (perf_state::ShouldSkipBackgroundTick()) return 0;
                const uint64_t prevSig = box.dirSignature;
                RefreshBoxDirectory(box, false);
                const bool contrastChanged = RefreshBoxAdaptiveContrast(box, false);
                if (box.dirSignature != prevSig || contrastChanged) {
                    RedrawBox(box);
                }
            } else if (wParam == kTimerBoxCaret && box.renaming) {
                box.renameCaretOn = !box.renameCaretOn;
                RedrawBox(box);
            }
            return 0;

        case WM_IME_STARTCOMPOSITION:
            if (box.renaming) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    const float padPx = box.glass.ShadowPadPx();
                    const LONG cx = static_cast<LONG>(std::lround(padPx + 44.0f * m_dpiScale + box.renameCaretRes.caretRelX));
                    const LONG cy = static_cast<LONG>(std::lround(padPx + 34.0f * m_dpiScale));
                    COMPOSITIONFORM cf{};
                    cf.dwStyle = CFS_POINT;
                    cf.ptCurrentPos = {cx, cy};
                    ImmSetCompositionWindow(himc, &cf);
                    CANDIDATEFORM cand{};
                    cand.dwIndex = 0;
                    cand.dwStyle = CFS_CANDIDATEPOS;
                    cand.ptCurrentPos = {cx, cy};
                    ImmSetCandidateWindow(himc, &cand);
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;

        case WM_IME_COMPOSITION:
            if (box.renaming) {
                if (HIMC himc = ImmGetContext(hwnd)) {
                    if (lParam & GCS_COMPSTR) {
                        const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
                        if (bytes > 0) {
                            std::wstring comp(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
                            ImmGetCompositionStringW(himc, GCS_COMPSTR, comp.data(), static_cast<DWORD>(bytes));
                            while (!comp.empty() && comp.back() == L'\0') comp.pop_back();
                            box.renameImeComp = std::move(comp);
                        } else {
                            box.renameImeComp.clear();
                        }
                        box.renameCaretOn = true;
                        RedrawBox(box);
                    }
                    if (lParam & GCS_RESULTSTR) {
                        box.renameImeComp.clear();
                    }
                    ImmReleaseContext(hwnd, himc);
                }
            }
            break;

        case WM_IME_ENDCOMPOSITION:
            if (box.renaming && !box.renameImeComp.empty()) {
                box.renameImeComp.clear();
                RedrawBox(box);
            }
            break;

        case WM_KEYDOWN:
            if (box.renaming) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                auto resetBoxCaret = [&]() {
                    box.renameCaretOn = true;
                    SetTimer(hwnd, kTimerBoxCaret, 520, nullptr);
                };
                if (wParam == VK_RETURN) {
                    CommitBoxRename(box, true);
                } else if (wParam == VK_ESCAPE) {
                    CommitBoxRename(box, false);
                } else if (ctrl && wParam == 'A') {
                    text_edit::SelectAll(box.renameDraft, box.renameEdit);
                    resetBoxCaret();
                    RedrawBox(box);
                } else if (ctrl && (wParam == 'C' || wParam == 'X') && box.renameEdit.HasSelection()) {
                    const std::wstring sel = text_edit::GetSelectedText(box.renameDraft, box.renameEdit);
                    if (!sel.empty() && OpenClipboard(hwnd)) {
                        EmptyClipboard();
                        const size_t bytes = (sel.size() + 1) * sizeof(wchar_t);
                        if (HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                            if (void* ptr = GlobalLock(hMem)) {
                                std::memcpy(ptr, sel.c_str(), bytes);
                                GlobalUnlock(hMem);
                                if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                                    GlobalFree(hMem);
                                }
                            } else {
                                GlobalFree(hMem);
                            }
                        }
                        CloseClipboard();
                    }
                    if (wParam == 'X' && text_edit::DeleteSelection(box.renameDraft, box.renameEdit)) {
                        resetBoxCaret();
                        RedrawBox(box);
                    }
                } else if (wParam == VK_LEFT) {
                    text_edit::MoveLeft(box.renameDraft, box.renameEdit, shift);
                    resetBoxCaret();
                    RedrawBox(box);
                } else if (wParam == VK_RIGHT) {
                    text_edit::MoveRight(box.renameDraft, box.renameEdit, shift);
                    resetBoxCaret();
                    RedrawBox(box);
                } else if (wParam == VK_HOME) {
                    text_edit::MoveHome(box.renameDraft, box.renameEdit, shift, false);
                    resetBoxCaret();
                    RedrawBox(box);
                } else if (wParam == VK_END) {
                    text_edit::MoveEnd(box.renameDraft, box.renameEdit, shift, false);
                    resetBoxCaret();
                    RedrawBox(box);
                } else if (wParam == VK_DELETE) {
                    if (text_edit::DeleteForward(box.renameDraft, box.renameEdit)) {
                        resetBoxCaret();
                        RedrawBox(box);
                    }
                } else if (wParam == VK_BACK) {
                    if (text_edit::Backspace(box.renameDraft, box.renameEdit)) {
                        resetBoxCaret();
                        RedrawBox(box);
                    }
                } else if (wParam == 'V' && ctrl) {
                    if (OpenClipboard(hwnd)) {
                        std::wstring piece;
                        if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
                            if (const auto* wtxt = static_cast<const wchar_t*>(GlobalLock(hData))) {
                                for (size_t i = 0; wtxt[i] && piece.size() < 28; ++i) {
                                    if (wtxt[i] >= 32 && wtxt[i] != L'\r' && wtxt[i] != L'\n') {
                                        piece.push_back(wtxt[i]);
                                    }
                                }
                                GlobalUnlock(hData);
                            }
                        }
                        CloseClipboard();
                        if (!piece.empty() && text_edit::InsertText(box.renameDraft, box.renameEdit, piece, 28)) {
                            resetBoxCaret();
                            RedrawBox(box);
                        }
                    }
                }
                return 0;
            }
            break;

        case WM_CHAR:
            if (box.renaming) {
                const wchar_t ch = static_cast<wchar_t>(wParam);
                if (ch >= 32 && ch != 127) {
                    box.renameImeComp.clear();
                    if (text_edit::InsertText(box.renameDraft, box.renameEdit, std::wstring(1, ch), 28)) {
                        box.renameCaretOn = true;
                        SetTimer(hwnd, kTimerBoxCaret, 520, nullptr);
                        RedrawBox(box);
                    }
                }
                return 0;
            }
            break;

        case WM_MOUSEWHEEL: {
            if (!box.cfg.collapsed && box.maxScrollDip > 0.5f) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                box.scrollDip =
                    mathx::Clamp(box.scrollDip - static_cast<float>(delta) * 0.42f, 0.0f, box.maxScrollDip);
                RedrawBox(box);
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (box.selectingRename && box.renaming) {
                const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
                const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
                const float effW = EffectiveWidthDip(box.cfg);
                const float rightLimitDip = std::max(96.0f, effW - 64.0f);
                IDWriteTextFormat* editFmt = box.titleEditFmt ? box.titleEditFmt.get() : box.titleFmt.get();
                if (m_gfx && m_gfx->DWriteFactory() && editFmt) {
                    const float relX = std::max(0.0f, (localX - 44.0f) * m_dpiScale + box.renameEdit.scrollX);
                    const float relY = std::max(0.0f, (localY - 7.5f) * m_dpiScale);
                    const float layW = std::max(32.0f, (rightLimitDip - 48.0f) * m_dpiScale);
                    const size_t hitPos = text_edit::HitTestCaretIndex(
                        m_gfx->DWriteFactory(), editFmt, box.renameDraft, layW, 25.0f * m_dpiScale, relX, relY, false);
                    if (box.renameEdit.caret != hitPos) {
                        box.renameEdit.caret = hitPos;
                        box.renameCaretOn = true;
                        SetTimer(hwnd, kTimerBoxCaret, 520, nullptr);
                        RedrawBox(box);
                    }
                }
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                return 0;
            }
            if (box.resizing) {
                POINT pt{};
                GetCursorPos(&pt);
                const float dxDip = static_cast<float>(pt.x - box.dragStartScreen.x) / m_dpiScale;
                const float dyDip = static_cast<float>(pt.y - box.dragStartScreen.y) / m_dpiScale;
                auto nextRc = desktop_box_logic::ApplyBoxResizeDelta(
                    box.resizeStartDip, dxDip, dyDip, box.resizeEdge);
                const float safeMonW = std::max(320.0f, m_monWidthDip);
                const float safeMonH = std::max(240.0f, m_monHeightDip);
                nextRc.w = std::min(nextRc.w, std::max(200.0f, safeMonW - 12.0f));
                nextRc.h = std::min(nextRc.h, std::max(140.0f, safeMonH - 40.0f));
                nextRc.x = mathx::Clamp(nextRc.x, 6.0f, std::max(6.0f, safeMonW - nextRc.w - 6.0f));
                nextRc.y = mathx::Clamp(nextRc.y, 28.0f, std::max(28.0f, safeMonH - nextRc.h - 12.0f));
                if (std::fabs(nextRc.w - box.cfg.width) > 0.5f ||
                    std::fabs(nextRc.h - box.cfg.height) > 0.5f ||
                    std::fabs(nextRc.x - box.cfg.x) > 0.5f ||
                    std::fabs(nextRc.y - box.cfg.y) > 0.5f) {
                    box.cfg.x = nextRc.x;
                    box.cfg.y = nextRc.y;
                    box.cfg.width = nextRc.w;
                    if (!box.cfg.collapsed) box.cfg.height = nextRc.h;
                    ApplyBoxWindowGeometry(box, true);
                }
                SetCursor(LoadCursorW(nullptr, CursorForResizeEdge(box.resizeEdge)));
                return 0;
            }

            if (box.pressedItemIdx >= 0) {
                POINT pt{};
                GetCursorPos(&pt);
                if (!box.draggingItem &&
                    (std::abs(pt.x - box.dragStartScreen.x) >= 7 ||
                     std::abs(pt.y - box.dragStartScreen.y) >= 7)) {
                    const int dragIdx = box.pressedItemIdx;
                    box.pressedItemIdx = -1;
                    box.draggingItem = false;
                    if (GetCapture() == hwnd) ReleaseCapture();
                    if (dragIdx >= 0 && static_cast<size_t>(dragIdx) < box.items.size()) {
                        const std::wstring dragPath = box.items[dragIdx].fullPath;
                        const std::wstring selfBoxId = box.cfg.id;
                        // UX-05：走标准 OLE DoDragDrop(CF_HDROP)，完整支持拖进微信/浏览器/资源管理器/另一收纳盒！
                        winrt::com_ptr<IDataObject> dataObj = CreateShellDataObjectForPath(hwnd, dragPath);
                        if (dataObj) {
                            auto* dropSrc = new BoxOleDropSource();
                            DWORD effect = DROPEFFECT_NONE;
                            const HRESULT dragHr = DoDragDrop(dataObj.get(), dropSrc,
                                                              DROPEFFECT_COPY | DROPEFFECT_MOVE, &effect);
                            dropSrc->Release();

                            // DoDragDrop 内部泵消息期间可能重建列表，按 selfBoxId 重查存活实例
                            if (BoxInstance* liveSelf = FindBoxById(selfBoxId)) {
                                if (dragHr == DRAGDROP_S_DROP && effect == DROPEFFECT_NONE) {
                                    // 仅当未发生有效外部接收且松手明确落在 Windows 桌面层时，才移回桌面！
                                    POINT dropPt{};
                                    GetCursorPos(&dropPt);
                                    RECT myRc{};
                                    GetWindowRect(liveSelf->hwnd, &myRc);
                                    const bool outsideSelf =
                                        (dropPt.x < myRc.left || dropPt.x > myRc.right ||
                                         dropPt.y < myRc.top || dropPt.y > myRc.bottom);
                                    HWND hitWnd = WindowFromPoint(dropPt);
                                    HWND hitRoot = hitWnd ? GetAncestor(hitWnd, GA_ROOT) : nullptr;
                                    if (outsideSelf &&
                                        (desktop_zorder::IsDesktopLayerWindow(hitWnd) ||
                                         desktop_zorder::IsDesktopLayerWindow(hitRoot))) {
                                        MoveItemBackToDesktopByPath(*liveSelf, dragPath);
                                        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW,
                                                       DesktopRootDir().c_str(), nullptr);
                                    }
                                }
                                RefreshBoxDirectory(*liveSelf, true);
                                RedrawBox(*liveSelf);
                            }
                        }
                    }
                }
                return 0;
            }

            if (box.draggingMove) {
                POINT pt{};
                GetCursorPos(&pt);
                if (std::abs(pt.x - box.dragStartScreen.x) >= 5 ||
                    std::abs(pt.y - box.dragStartScreen.y) >= 5) {
                    box.movedDuringDrag = true;
                }
                if (box.movedDuringDrag) {
                    const int padPx = static_cast<int>(box.glass.ShadowPadPx());
                    int newWinX = pt.x - box.moveWindowOffset.x;
                    int newWinY = pt.y - box.moveWindowOffset.y;
                    float candX = static_cast<float>(newWinX + padPx - m_monLeftPx) / m_dpiScale;
                    float candY = static_cast<float>(newWinY + padPx - m_monTopPx) / m_dpiScale;

                    std::vector<desktop_box_logic::BoxRectDip> others;
                    for (const auto& ob : m_boxes) {
                        if (!ob || ob.get() == &box) continue;
                        others.push_back({ob->cfg.x, ob->cfg.y, EffectiveWidthDip(ob->cfg),
                                          EffectiveHeightDip(ob->cfg)});
                    }
                    const bool snapped = desktop_box_logic::SnapBoxMovePosition(
                        candX, candY, EffectiveWidthDip(box.cfg), EffectiveHeightDip(box.cfg),
                        m_monWidthDip, m_monHeightDip, others, 14.0f);
                    box.cfg.x = candX;
                    box.cfg.y = candY;
                    newWinX = m_monLeftPx + static_cast<int>(std::lround(candX * m_dpiScale)) - padPx;
                    newWinY = m_monTopPx + static_cast<int>(std::lround(candY * m_dpiScale)) - padPx;
                    SetWindowPos(hwnd, desktop_zorder::ComputeDesktopAnchorInsertAfter(hwnd), newWinX, newWinY, 0, 0,
                                 SWP_NOSIZE | SWP_NOACTIVATE);
                    if (box.magnetSnapped != snapped) {
                        box.magnetSnapped = snapped;
                        RedrawBox(box);
                    }
                }
                return 0;
            }

            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);

            const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;

            const float effW = EffectiveWidthDip(box.cfg);
            const float effH = EffectiveHeightDip(box.cfg);
            if (box.renaming) {
                const float rightLimitDip = std::max(96.0f, effW - 64.0f);
                const int hitHdrRen = HitTestHeaderButton(box, localX, localY);
                if (hitHdrRen != box.hoverHeaderBtn) {
                    box.hoverHeaderBtn = hitHdrRen;
                    RedrawBox(box);
                }
                if (hitHdrRen > 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                } else if (localX >= 36.0f && localX <= rightLimitDip && localY >= 5.0f && localY <= 35.0f) {
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                } else {
                    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                }
                return 0;
            }
            const auto edge =
                desktop_box_logic::HitTestResizeEdge(localX, localY, effW, effH, box.cfg.collapsed);

            if (edge != desktop_box_logic::BoxResizeEdge::None) {
                SetCursor(LoadCursorW(nullptr, CursorForResizeEdge(edge)));
                if (box.hoverItemIdx != -1 || box.hoverHeaderBtn != 0) {
                    box.hoverItemIdx = -1;
                    box.hoverHeaderBtn = 0;
                    RedrawBox(box);
                }
                return 0;
            }

            const int hitHdr = HitTestHeaderButton(box, localX, localY);
            const int hitItem = (hitHdr == 0 && !box.cfg.collapsed) ? HitTestFileItem(box, localX, localY) : -1;
            SetCursor(LoadCursorW(nullptr, (hitHdr > 0 || hitItem >= 0 || box.cfg.collapsed) ? IDC_HAND : IDC_ARROW));
            if (hitHdr != box.hoverHeaderBtn || hitItem != box.hoverItemIdx) {
                box.hoverHeaderBtn = hitHdr;
                box.hoverItemIdx = hitItem;
                RedrawBox(box);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (box.hoverItemIdx != -1 || box.hoverHeaderBtn != 0 || box.hoverCollapsed) {
                box.hoverItemIdx = -1;
                box.hoverHeaderBtn = 0;
                box.hoverCollapsed = false;
                RedrawBox(box);
            }
            return 0;

        case WM_LBUTTONDBLCLK: {
            const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            if (box.renaming) {
                const float effW = EffectiveWidthDip(box.cfg);
                const float rightLimitDip = std::max(96.0f, effW - 64.0f);
                if (localX >= 36.0f && localX <= rightLimitDip && localY >= 5.0f && localY <= 35.0f) {
                    text_edit::SelectAll(box.renameDraft, box.renameEdit);
                    box.renameCaretOn = true;
                    SetTimer(hwnd, kTimerBoxCaret, 520, nullptr);
                    SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                    RedrawBox(box);
                }
                return 0;
            }
            if (box.cfg.collapsed) {
                ToggleBoxCollapsed(box);
                return 0;
            }
            if (localY >= 0.0f && localY <= kHeaderHeightDip && HitTestHeaderButton(box, localX, localY) == 0) {
                ToggleBoxCollapsed(box);
                return 0;
            }
            // UX-05：桌面直觉——单击选中高亮，双击打开文件（避免单击误触连开或拖放手抖）
            const int hitItem = HitTestFileItem(box, localX, localY);
            if (hitItem >= 0 && static_cast<size_t>(hitItem) < box.items.size()) {
                box.selectedItemIdx = hitItem;
                Launcher::Launch(box.items[hitItem].fullPath);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const float effW = EffectiveWidthDip(box.cfg);
            const float effH = EffectiveHeightDip(box.cfg);

            // 重命名态防死锁：点击 ✓/× 按钮直接放行，点击输入框内精准定位/拖拽光标选区，点击框外立即保存退出！
            if (box.renaming) {
                const int hitHdrRen = HitTestHeaderButton(box, localX, localY);
                if (hitHdrRen == 7 || hitHdrRen == 8) return 0;
                const float rightLimitDip = std::max(96.0f, effW - 64.0f);
                if (localX >= 36.0f && localX <= rightLimitDip && localY >= 5.0f && localY <= 35.0f) {
                    box.enteringRename = true;
                    SetForegroundWindow(hwnd);
                    SetFocus(hwnd);
                    box.enteringRename = false;
                    if (GetForegroundWindow() == hwnd) {
                        g_renameHadForeground[hwnd] = true;
                    }
                    IDWriteTextFormat* editFmt = box.titleEditFmt ? box.titleEditFmt.get() : box.titleFmt.get();
                    if (m_gfx && m_gfx->DWriteFactory() && editFmt) {
                        const float relX = std::max(0.0f, (localX - 44.0f) * m_dpiScale + box.renameEdit.scrollX);
                        const float relY = std::max(0.0f, (localY - 7.5f) * m_dpiScale);
                        const float layW = std::max(32.0f, (rightLimitDip - 48.0f) * m_dpiScale);
                        const size_t hitPos = text_edit::HitTestCaretIndex(
                            m_gfx->DWriteFactory(), editFmt, box.renameDraft, layW, 25.0f * m_dpiScale, relX, relY,
                            false);
                        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                        box.renameEdit.caret = hitPos;
                        if (!shift) {
                            box.renameEdit.anchor = hitPos;
                        }
                        box.selectingRename = true;
                        box.renameCaretOn = true;
                        SetTimer(hwnd, kTimerBoxCaret, 520, nullptr);
                        if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
                            SetCapture(hwnd);
                        }
                        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                        RedrawBox(box);
                    }
                    return 0;
                }
                CommitBoxRename(box, true);
                return 0;
            }

            const auto edge =
                desktop_box_logic::HitTestResizeEdge(localX, localY, effW, effH, box.cfg.collapsed);

            if (edge != desktop_box_logic::BoxResizeEdge::None) {
                box.resizing = true;
                box.resizeEdge = edge;
                GetCursorPos(&box.dragStartScreen);
                box.resizeStartDip = {box.cfg.x, box.cfg.y, box.cfg.width, box.cfg.height};
                SetCapture(hwnd);
                SetCursor(LoadCursorW(nullptr, CursorForResizeEdge(edge)));
                return 0;
            }

            const int hitHdr = HitTestHeaderButton(box, localX, localY);
            if (hitHdr > 0) return 0;

            if (!box.cfg.collapsed) {
                const int hitItem = HitTestFileItem(box, localX, localY);
                if (hitItem >= 0 && static_cast<size_t>(hitItem) < box.items.size()) {
                    box.pressedItemIdx = hitItem;
                    box.draggingItem = false;
                    GetCursorPos(&box.dragStartScreen);
                    SetCapture(hwnd);
                    return 0;
                }
            }

            // 按住标题栏或空白处即可平滑拖动收纳盒位置（带 Pecofence 磁吸对齐）
            box.draggingMove = true;
            box.movedDuringDrag = false;
            SetCapture(hwnd);
            GetCursorPos(&box.dragStartScreen);
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            box.moveWindowOffset = {box.dragStartScreen.x - wr.left, box.dragStartScreen.y - wr.top};
            return 0;
        }

        case WM_LBUTTONUP: {
            if (box.selectingRename) {
                box.selectingRename = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            if (box.resizing) {
                box.resizing = false;
                box.resizeEdge = desktop_box_logic::BoxResizeEdge::None;
                if (GetCapture() == hwnd) ReleaseCapture();
                RefreshBoxAdaptiveContrast(box, true);
                UpdateBoxAnchorFromPosition(box);
                PersistAllBoxes();
                return 0;
            }
            if (box.pressedItemIdx >= 0) {
                const int idx = box.pressedItemIdx;
                box.pressedItemIdx = -1;
                box.draggingItem = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (idx >= 0 && static_cast<size_t>(idx) < box.items.size()) {
                    // UX-05：单击选中高亮（双击打开，拖动走标准 OLE DoDragDrop）
                    if (box.selectedItemIdx != idx) {
                        box.selectedItemIdx = idx;
                        RedrawBox(box);
                    }
                }
                return 0;
            }
            if (box.draggingMove) {
                const bool didMove = box.movedDuringDrag;
                box.draggingMove = false;
                box.movedDuringDrag = false;
                if (box.magnetSnapped) {
                    box.magnetSnapped = false;
                    RedrawBox(box);
                }
                if (GetCapture() == hwnd) ReleaseCapture();
                if (didMove) {
                    RefreshBoxAdaptiveContrast(box, true);
                    UpdateBoxAnchorFromPosition(box);
                    PersistAllBoxes();
                }
                return 0;
            }

            const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int hitHdr = HitTestHeaderButton(box, localX, localY);
            if (hitHdr == 7) {
                CommitBoxRename(box, true);
                return 0;
            }
            if (hitHdr == 8) {
                CommitBoxRename(box, false);
                return 0;
            }
            if (hitHdr == 3) {
                ToggleBoxCollapsed(box);
                return 0;
            }
            if (hitHdr == 1) {
                POINT spt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &spt);
                ShowBoxContextMenu(box, -1, spt.x, spt.y);
                return 0;
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            const float localX = static_cast<float>(GET_X_LPARAM(lParam)) / m_dpiScale - padDip;
            const float localY = static_cast<float>(GET_Y_LPARAM(lParam)) / m_dpiScale - padDip;
            const int hitItem = HitTestFileItem(box, localX, localY);
            POINT spt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &spt);
            ShowBoxContextMenu(box, hitItem, spt.x, spt.y);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
