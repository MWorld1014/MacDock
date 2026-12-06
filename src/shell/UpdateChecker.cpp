#include "pch.h"

#include <wincrypt.h>

#include "app/Config.h"
#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/CompatRules.h"
#include "shell/UpdateChecker.h"

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

namespace {

struct DownloadProgressInfo {
    int pct = 0;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    double bytesPerSec = 0.0;
};

using ProgressFn = std::function<void(const DownloadProgressInfo&)>;

std::wstring FormatDownloadSizeMb(uint64_t bytes) {
    wchar_t buf[48]{};
    swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return buf;
}

std::wstring FormatDownloadSpeed(double bps) {
    wchar_t buf[48]{};
    if (bps >= 1024.0 * 1024.0) {
        swprintf_s(buf, L"%.2f MB/s", bps / (1024.0 * 1024.0));
    } else if (bps >= 1024.0) {
        swprintf_s(buf, L"%.0f KB/s", bps / 1024.0);
    } else {
        swprintf_s(buf, L"%.0f B/s", std::max(0.0, bps));
    }
    return buf;
}

std::wstring NormalizeUpperHex(std::wstring s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        if ((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') || (ch >= L'A' && ch <= L'F')) {
            out.push_back(static_cast<wchar_t>(towupper(ch)));
        }
    }
    return out;
}

bool IsStrictSha256Hex(const std::wstring& raw) {
    const std::wstring trimmed = Str::Trim(raw);
    if (trimmed.size() != 64) return false;
    return NormalizeUpperHex(trimmed).size() == 64;
}

// 严格构造安全版本号片段：仅允许 [0-9A-Za-z._-]，拒绝空串、含 ".." 或以点/横杠开头，杜绝 %TEMP% 路径穿越。
bool TryMakeSafeVersion(const std::wstring& rawVer, std::wstring& outSafeVer) {
    outSafeVer.clear();
    const std::wstring trimmed = Str::Trim(rawVer);
    if (trimmed.empty() || trimmed.size() > 64) return false;
    if (trimmed.find(L"..") != std::wstring::npos) return false;

    std::wstring clean;
    clean.reserve(trimmed.size());
    for (wchar_t ch : trimmed) {
        if ((ch >= L'0' && ch <= L'9') || (ch >= L'A' && ch <= L'Z') ||
            (ch >= L'a' && ch <= L'z') || ch == L'.' || ch == L'_' || ch == L'-') {
            clean.push_back(ch);
        }
    }
    if (clean.empty() || clean.find(L"..") != std::wstring::npos) return false;
    if (clean.front() == L'.' || clean.front() == L'-') return false;
    outSafeVer = std::move(clean);
    return true;
}

bool IsSafeHttpsUrl(const std::wstring& url, std::wstring* outLowerHost = nullptr) {
    if (url.size() < 10 || url.size() > 2048) return false;
    if (_wcsnicmp(url.c_str(), L"https://", 8) != 0) return false;
    for (wchar_t ch : url) {
        if (ch <= 0x20 || ch == 0x7F) return false;
    }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t user[64]{};
    wchar_t pass[64]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUserName = user;
    uc.dwUserNameLength = ARRAYSIZE(user);
    uc.lpszPassword = pass;
    uc.dwPasswordLength = ARRAYSIZE(pass);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) return false;
    if (uc.dwHostNameLength == 0 || uc.dwUserNameLength != 0 || uc.dwPasswordLength != 0) return false;

    std::wstring lowerHost(host, uc.dwHostNameLength);
    for (wchar_t& ch : lowerHost) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    if (outLowerHost) *outLowerHost = std::move(lowerHost);
    return true;
}

bool IsAllowedRemoteShellUrl(const std::wstring& url) {
    std::wstring host;
    if (!IsSafeHttpsUrl(url, &host)) return false;
    static constexpr const wchar_t* kAllowedHosts[] = {
        L"macdock-win.pages.dev",
        L"pan.quark.cn",
        L"github.com",
        L"www.github.com",
    };
    for (const wchar_t* allowed : kAllowedHosts) {
        if (host == allowed) return true;
    }
    return false;
}

void OpenSafeRemoteUrl(const std::wstring& url) {
    static constexpr wchar_t kOfficialDownloadUrl[] = L"https://macdock-win.pages.dev/#download";
    const wchar_t* target = IsAllowedRemoteShellUrl(url) ? url.c_str() : kOfficialDownloadUrl;
    ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
}

struct WinRtApartmentGuard {
    bool inited = false;
    WinRtApartmentGuard() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            inited = true;
        } catch (const winrt::hresult_error& e) {
            if (e.code() != RPC_E_CHANGED_MODE) throw;
        }
    }
    ~WinRtApartmentGuard() {
        if (inited) {
            winrt::uninit_apartment();
        }
    }
    WinRtApartmentGuard(const WinRtApartmentGuard&) = delete;
    WinRtApartmentGuard& operator=(const WinRtApartmentGuard&) = delete;
};

struct ComApartmentGuard {
    HRESULT hr = E_FAIL;
    ComApartmentGuard() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~ComApartmentGuard() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ComApartmentGuard(const ComApartmentGuard&) = delete;
    ComApartmentGuard& operator=(const ComApartmentGuard&) = delete;
};

HINTERNET OpenBestWinHttpSession(const std::wstring& uaStr, int modeIdx) {
    HINTERNET hSession = nullptr;
    if (modeIdx == 0) {
        hSession = WinHttpOpen(uaStr.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    } else if (modeIdx == 1) {
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ieCfg{};
        if (WinHttpGetIEProxyConfigForCurrentUser(&ieCfg)) {
            if (ieCfg.lpszAutoConfigUrl) GlobalFree(ieCfg.lpszAutoConfigUrl);
            if (ieCfg.lpszProxy && ieCfg.lpszProxy[0] != L'\0') {
                hSession = WinHttpOpen(uaStr.c_str(), WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                       ieCfg.lpszProxy, ieCfg.lpszProxyBypass, 0);
            }
            if (ieCfg.lpszProxy) GlobalFree(ieCfg.lpszProxy);
            if (ieCfg.lpszProxyBypass) GlobalFree(ieCfg.lpszProxyBypass);
        }
    } else {
        hSession = WinHttpOpen(uaStr.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (hSession) {
        WinHttpSetTimeouts(hSession, 5000, 8000, 15000, 30000);
        DWORD http2Opt = WINHTTP_PROTOCOL_FLAG_HTTP2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2Opt, sizeof(http2Opt));
        DWORD maxConns = 12;
        WinHttpSetOption(hSession, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &maxConns, sizeof(maxConns));
    }
    return hSession;
}

struct ParsedSemver {
    std::vector<int> core;
    std::vector<std::wstring> prerelease;  // 空表示正式发布版；非空表示预发布版（优先级低于同核心正式版）
};

ParsedSemver ParseVersionParts(const std::wstring& raw) {
    ParsedSemver out;
    std::wstring v = Str::Trim(raw);
    if (!v.empty() && (v[0] == L'v' || v[0] == L'V')) v.erase(0, 1);

    // 剥离 SemVer build metadata (+...)
    if (const size_t plusPos = v.find(L'+'); plusPos != std::wstring::npos) {
        v.resize(plusPos);
    }

    std::wstring coreStr = v;
    std::wstring preStr;
    if (const size_t dashPos = v.find(L'-'); dashPos != std::wstring::npos) {
        coreStr = v.substr(0, dashPos);
        preStr = v.substr(dashPos + 1);
    }

    int cur = -1;
    for (wchar_t ch : coreStr) {
        if (ch >= L'0' && ch <= L'9') {
            cur = (cur < 0 ? 0 : cur * 10) + (ch - L'0');
        } else if (ch == L'.' || ch == L'_') {
            if (cur >= 0) {
                out.core.push_back(cur);
                cur = -1;
            }
        }
    }
    if (cur >= 0) out.core.push_back(cur);
    while (out.core.size() < 3) out.core.push_back(0);

    if (!preStr.empty()) {
        size_t pos = 0;
        while (pos <= preStr.size()) {
            const size_t dot = preStr.find(L'.', pos);
            std::wstring seg = (dot == std::wstring::npos) ? preStr.substr(pos) : preStr.substr(pos, dot - pos);
            if (!seg.empty()) {
                for (wchar_t& ch : seg) {
                    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
                }
                out.prerelease.push_back(std::move(seg));
            }
            if (dot == std::wstring::npos) break;
            pos = dot + 1;
        }
    }
    return out;
}

bool IsAllAsciiDigits(const std::wstring& s) {
    if (s.empty()) return false;
    for (wchar_t ch : s) {
        if (ch < L'0' || ch > L'9') return false;
    }
    return true;
}

int ComparePrereleaseId(const std::wstring& a, const std::wstring& b) {
    const bool numA = IsAllAsciiDigits(a);
    const bool numB = IsAllAsciiDigits(b);
    if (numA && numB) {
        const uint64_t va = _wcstoui64(a.c_str(), nullptr, 10);
        const uint64_t vb = _wcstoui64(b.c_str(), nullptr, 10);
        if (va != vb) return va < vb ? -1 : 1;
        return 0;
    }
    if (numA != numB) return numA ? -1 : 1;
    if (a != b) return a < b ? -1 : 1;
    return 0;
}

std::string WinHttpGetUtf8(const wchar_t* host, const wchar_t* path) {
    auto fetchWithAccess = [&](DWORD accessType, const wchar_t* proxyName,
                               const wchar_t* proxyBypass) -> std::string {
        std::string body;
        const std::wstring uaStr =
            std::wstring(L"MacDock-Updater/") + kMacDockVersionStr + L" (+https://macdock-win.pages.dev)";
        HINTERNET hSession =
            WinHttpOpen(uaStr.c_str(), accessType,
                        proxyName ? proxyName : WINHTTP_NO_PROXY_NAME,
                        proxyBypass ? proxyBypass : WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) return body;

        WinHttpSetTimeouts(hSession, 4000, 5000, 6000, 8000);
        DWORD http2Opt = WINHTTP_PROTOCOL_FLAG_HTTP2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &http2Opt, sizeof(http2Opt));

        HINTERNET hConnect = WinHttpConnect(hSession, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (hConnect) {
            HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH);
            if (hReq) {
                DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
                WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

                const std::wstring hdrs =
                    std::wstring(L"Accept: application/json\r\nCache-Control: no-cache\r\nPragma: no-cache\r\nUser-Agent: MacDock-Updater/") +
                    kMacDockVersionStr + L"\r\n";
                if (WinHttpSendRequest(hReq, hdrs.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hReq, nullptr)) {
                    DWORD statusCode = 0;
                    DWORD scSize = sizeof(statusCode);
                    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize,
                                        WINHTTP_NO_HEADER_INDEX);
                    if (statusCode == 200) {
                        constexpr size_t kMaxJsonBytes = 512 * 1024;
                        constexpr DWORD kMaxChunk = 65536;
                        DWORD avail = 0;
                        bool readErr = false;
                        while (body.size() < kMaxJsonBytes) {
                            avail = 0;
                            if (!WinHttpQueryDataAvailable(hReq, &avail)) {
                                readErr = true;
                                break;
                            }
                            if (avail == 0) break;
                            const DWORD toRead = static_cast<DWORD>(
                                std::min<size_t>({avail, kMaxChunk, kMaxJsonBytes - body.size()}));
                            const size_t oldSz = body.size();
                            body.resize(oldSz + toRead);
                            DWORD readBytes = 0;
                            if (WinHttpReadData(hReq, body.data() + oldSz, toRead, &readBytes)) {
                                body.resize(oldSz + readBytes);
                                if (readBytes == 0) break;
                            } else {
                                body.resize(oldSz);
                                readErr = true;
                                break;
                            }
                        }
                        if (readErr) body.clear();
                    }
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hConnect);
        }
        WinHttpCloseHandle(hSession);
        return body;
    };

    std::string out = fetchWithAccess(WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr);
    if (!out.empty()) return out;

    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ieCfg{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ieCfg)) {
        if (ieCfg.lpszAutoConfigUrl) GlobalFree(ieCfg.lpszAutoConfigUrl);
        if (ieCfg.lpszProxy && ieCfg.lpszProxy[0] != L'\0') {
            out = fetchWithAccess(WINHTTP_ACCESS_TYPE_NAMED_PROXY, ieCfg.lpszProxy, ieCfg.lpszProxyBypass);
        }
        if (ieCfg.lpszProxy) GlobalFree(ieCfg.lpszProxy);
        if (ieCfg.lpszProxyBypass) GlobalFree(ieCfg.lpszProxyBypass);
        if (!out.empty()) return out;
    }

    return fetchWithAccess(WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr);
}

// 解析 "bytes 0-0/18654321" 提取完整文件字节数。
uint64_t ParseTotalFromContentRange(const wchar_t* hdr) {
    if (!hdr) return 0;
    const wchar_t* slash = wcschr(hdr, L'/');
    if (!slash || !*(slash + 1) || *(slash + 1) == L'*') return 0;
    return _wcstoui64(slash + 1, nullptr, 10);
}

bool DownloadSingleStreamFallback(HINTERNET hSession, const wchar_t* host, INTERNET_PORT port,
                                  const wchar_t* urlPath, DWORD flags, const std::wstring& dstPath,
                                  uint64_t expectedBytes, const ProgressFn& onProgress) {
    uint64_t totalBytes = expectedBytes;
    uint64_t downloaded = 0;
    const ULONGLONG startMs = GetTickCount64();

    // 最多 4 次支持断点续传的单流下载，绝不接受截断半残文件！
    for (int attempt = 0; attempt < 4; ++attempt) {
        HINTERNET hConn = WinHttpConnect(hSession, host, port, 0);
        if (!hConn) {
            Sleep(350);
            continue;
        }
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", urlPath, nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        bool attemptCompleted = false;
        if (hReq) {
            DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
            WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

            std::wstring hdrs = L"Accept-Encoding: identity\r\n";
            if (downloaded > 0) {
                wchar_t rb[96]{};
                swprintf_s(rb, L"Range: bytes=%llu-\r\n", static_cast<unsigned long long>(downloaded));
                hdrs += rb;
            }

            if (WinHttpSendRequest(hReq, hdrs.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0,
                                   0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD statusCode = 0, scSz = sizeof(statusCode);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz, WINHTTP_NO_HEADER_INDEX);

                if (statusCode == 200 || (statusCode == 206 && downloaded > 0)) {
                    if (statusCode == 200) {
                        downloaded = 0;
                        wchar_t lenBuf[64]{};
                        DWORD lenSz = sizeof(lenBuf);
                        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                                lenBuf, &lenSz, WINHTTP_NO_HEADER_INDEX)) {
                            const uint64_t cl = _wcstoui64(lenBuf, nullptr, 10);
                            if (cl > 0) totalBytes = cl;
                        }
                    } else if (statusCode == 206 && totalBytes == 0) {
                        wchar_t crBuf[128]{};
                        DWORD crSz = sizeof(crBuf);
                        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX,
                                                crBuf, &crSz, WINHTTP_NO_HEADER_INDEX)) {
                            const uint64_t crTotal = ParseTotalFromContentRange(crBuf);
                            if (crTotal > 0) totalBytes = crTotal;
                        }
                    }

                    const std::ios_base::openmode mode =
                        (statusCode == 206 && downloaded > 0)
                            ? (std::ios::binary | std::ios::app)
                            : (std::ios::binary | std::ios::trunc);
                    std::ofstream ofs(std::filesystem::path(dstPath), mode);
                    if (ofs.is_open()) {
                        DWORD avail = 0;
                        std::vector<char> chunk(131072);
                        bool readErr = false;
                        ULONGLONG lastEmitMs = 0;
                        for (;;) {
                            avail = 0;
                            if (!WinHttpQueryDataAvailable(hReq, &avail)) {
                                readErr = true;
                                break;
                            }
                            if (avail == 0) break;
                            const DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(chunk.size()));
                            DWORD got = 0;
                            if (!WinHttpReadData(hReq, chunk.data(), toRead, &got) || got == 0) {
                                readErr = true;
                                break;
                            }
                            ofs.write(chunk.data(), got);
                            if (!ofs.good()) {
                                readErr = true;
                                break;
                            }
                            downloaded += got;
                            const ULONGLONG nowMs = GetTickCount64();
                            if (onProgress && (nowMs - lastEmitMs >= 160)) {
                                lastEmitMs = nowMs;
                                const double elapsedSec = std::max(0.05, static_cast<double>(nowMs - startMs) / 1000.0);
                                DownloadProgressInfo info{};
                                info.downloaded = downloaded;
                                info.total = totalBytes;
                                info.bytesPerSec = static_cast<double>(downloaded) / elapsedSec;
                                info.pct = (totalBytes > 0)
                                               ? static_cast<int>(std::min<uint64_t>(99, downloaded * 100 / totalBytes))
                                               : 50;
                                onProgress(info);
                            }
                        }
                        ofs.flush();
                        ofs.close();

                        if (!readErr && downloaded > 512 * 1024 &&
                            (totalBytes == 0 || downloaded == totalBytes) &&
                            (expectedBytes == 0 || downloaded == expectedBytes)) {
                            attemptCompleted = true;
                        }
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConn);
        if (attemptCompleted) {
            if (onProgress) {
                const double elapsedSec =
                    std::max(0.05, static_cast<double>(GetTickCount64() - startMs) / 1000.0);
                onProgress({100, downloaded, totalBytes > 0 ? totalBytes : downloaded,
                            static_cast<double>(downloaded) / elapsedSec});
            }
            return true;
        }
        Sleep(450);
    }
    return false;
}

// 6 路并发 HTTP Range 分片断点续传极速下载引擎（每线程独立文件句柄无锁随机写 + 代理自适应 + 严格字节数校验）
bool DownloadHttpsToFile(const std::wstring& url, const std::wstring& dstPath, uint64_t expectedBytes,
                         const ProgressFn& onProgress) {
    if (!IsSafeHttpsUrl(url)) return false;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t urlPath[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = urlPath;
    uc.dwUrlPathLength = ARRAYSIZE(urlPath);
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) return false;
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) return false;

    const std::wstring uaStr =
        std::wstring(L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) MacDock/") + kMacDockVersionStr;
    const DWORD flags = WINHTTP_FLAG_SECURE;

    // 1. 依次探测 AUTOMATIC_PROXY -> IE_PROXY -> NO_PROXY，挑选首个可用通道并探测是否支持 206 Range
    HINTERNET hSession = nullptr;
    uint64_t totalBytes = expectedBytes;
    bool rangeSupported = false;

    for (int mode = 0; mode < 3; ++mode) {
        HINTERNET hCand = OpenBestWinHttpSession(uaStr, mode);
        if (!hCand) continue;

        bool probeResponded = false;
        if (HINTERNET hProbeConn = WinHttpConnect(hCand, host, uc.nPort, 0)) {
            if (HINTERNET hProbeReq = WinHttpOpenRequest(hProbeConn, L"GET", urlPath, nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, flags)) {
                DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
                WinHttpSetOption(hProbeReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy,
                                 sizeof(redirectPolicy));
                const wchar_t* probeHdr = L"Range: bytes=0-0\r\nAccept-Encoding: identity\r\n";
                if (WinHttpSendRequest(hProbeReq, probeHdr, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0,
                                       0) &&
                    WinHttpReceiveResponse(hProbeReq, nullptr)) {
                    DWORD statusCode = 0, scSz = sizeof(statusCode);
                    WinHttpQueryHeaders(hProbeReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz, WINHTTP_NO_HEADER_INDEX);
                    if (statusCode == 206) {
                        wchar_t crBuf[128]{};
                        DWORD crSz = sizeof(crBuf);
                        if (WinHttpQueryHeaders(hProbeReq, WINHTTP_QUERY_CONTENT_RANGE,
                                                WINHTTP_HEADER_NAME_BY_INDEX, crBuf, &crSz,
                                                WINHTTP_NO_HEADER_INDEX)) {
                            const uint64_t parsedTotal = ParseTotalFromContentRange(crBuf);
                            if (parsedTotal >= 512 * 1024) {
                                totalBytes = parsedTotal;
                                rangeSupported = true;
                            }
                        }
                        probeResponded = true;
                    } else if (statusCode == 200) {
                        probeResponded = true;
                    }
                }
                WinHttpCloseHandle(hProbeReq);
            }
            WinHttpCloseHandle(hProbeConn);
        }

        if (probeResponded) {
            hSession = hCand;
            break;
        }
        WinHttpCloseHandle(hCand);
    }

    if (!hSession) return false;

    if (!rangeSupported) {
        const bool ok =
            DownloadSingleStreamFallback(hSession, host, uc.nPort, urlPath, flags, dstPath, expectedBytes, onProgress);
        WinHttpCloseHandle(hSession);
        return ok;
    }

    // 2. 预分配目标文件并关闭预分配句柄，每个并发线程独立打开写入句柄 + SetFilePointerEx（彻底消除共享同步句柄竞态！）
    {
        HANDLE hPre = CreateFileW(dstPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hPre == INVALID_HANDLE_VALUE) {
            WinHttpCloseHandle(hSession);
            return false;
        }
        LARGE_INTEGER liEnd{};
        liEnd.QuadPart = static_cast<LONGLONG>(totalBytes);
        const bool allocOk = (SetFilePointerEx(hPre, liEnd, nullptr, FILE_BEGIN) && SetEndOfFile(hPre));
        CloseHandle(hPre);
        if (!allocOk) {
            WinHttpCloseHandle(hSession);
            return false;
        }
    }

    const auto slices = UpdateChecker::ComputeParallelByteRanges(totalBytes, 6);
    std::atomic<uint64_t> downloadedBytes{0};
    std::atomic<ULONGLONG> lastUiReportMs{0};
    std::atomic<bool> anyFailed{false};
    const ULONGLONG dlStartMs = GetTickCount64();
    std::vector<std::thread> workers;
    workers.reserve(slices.size());

    const std::wstring hostStr = host;
    const std::wstring pathStr = urlPath;
    const INTERNET_PORT port = uc.nPort;

    for (const auto& sl : slices) {
        workers.emplace_back([&, sl]() {
            HANDLE hWorkerFile = CreateFileW(dstPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hWorkerFile == INVALID_HANDLE_VALUE) {
                anyFailed.store(true);
                return;
            }

            uint64_t writeCursor = sl.start;
            const uint64_t sliceEnd = sl.end;
            std::vector<char> buf(131072);

            // 每个分片最多 5 次断点续传（直接从 writeCursor 续下，绝不丢弃已下载进度！）
            for (int attempt = 0; attempt < 5 && writeCursor <= sliceEnd && !anyFailed.load(); ++attempt) {
                if (attempt > 0) Sleep(250 * attempt);
                HINTERNET hConn = WinHttpConnect(hSession, hostStr.c_str(), port, 0);
                if (!hConn) continue;
                HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", pathStr.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
                if (hReq) {
                    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
                    WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy,
                                     sizeof(redirectPolicy));

                    wchar_t rangeHdr[128]{};
                    swprintf_s(rangeHdr, L"Range: bytes=%llu-%llu\r\nAccept-Encoding: identity\r\n",
                               static_cast<unsigned long long>(writeCursor),
                               static_cast<unsigned long long>(sliceEnd));

                    if (WinHttpSendRequest(hReq, rangeHdr, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0,
                                           0, 0) &&
                        WinHttpReceiveResponse(hReq, nullptr)) {
                        DWORD statusCode = 0, scSz = sizeof(statusCode);
                        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSz,
                                            WINHTTP_NO_HEADER_INDEX);
                        if (statusCode == 206) {
                            LARGE_INTEGER seekPos{};
                            seekPos.QuadPart = static_cast<LONGLONG>(writeCursor);
                            if (SetFilePointerEx(hWorkerFile, seekPos, nullptr, FILE_BEGIN)) {
                                DWORD avail = 0;
                                while (writeCursor <= sliceEnd && !anyFailed.load() &&
                                       WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                                    const uint64_t remaining = sliceEnd - writeCursor + 1;
                                    const DWORD want = static_cast<DWORD>(
                                        std::min<uint64_t>({avail, buf.size(), remaining}));
                                    DWORD got = 0;
                                    if (!WinHttpReadData(hReq, buf.data(), want, &got) || got == 0) {
                                        break;
                                    }
                                    DWORD written = 0;
                                    if (!WriteFile(hWorkerFile, buf.data(), got, &written, nullptr) ||
                                        written != got) {
                                        anyFailed.store(true);
                                        break;
                                    }
                                    writeCursor += got;
                                    const uint64_t curTotal =
                                        downloadedBytes.fetch_add(got, std::memory_order_relaxed) + got;
                                    if (onProgress) {
                                        const ULONGLONG nowMs = GetTickCount64();
                                        ULONGLONG prevMs = lastUiReportMs.load(std::memory_order_relaxed);
                                        if (nowMs - prevMs >= 160 &&
                                            lastUiReportMs.compare_exchange_weak(prevMs, nowMs)) {
                                            const double elapsedSec =
                                                std::max(0.05, static_cast<double>(nowMs - dlStartMs) / 1000.0);
                                            DownloadProgressInfo info{};
                                            info.downloaded = curTotal;
                                            info.total = totalBytes;
                                            info.bytesPerSec = static_cast<double>(curTotal) / elapsedSec;
                                            info.pct = static_cast<int>(
                                                std::min<uint64_t>(99, curTotal * 100 / totalBytes));
                                            onProgress(info);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    WinHttpCloseHandle(hReq);
                }
                WinHttpCloseHandle(hConn);
            }

            FlushFileBuffers(hWorkerFile);
            CloseHandle(hWorkerFile);

            if (writeCursor <= sliceEnd) {
                anyFailed.store(true);
            }
        });
    }

    for (auto& th : workers) {
        if (th.joinable()) th.join();
    }

    if (anyFailed.load() || downloadedBytes.load() != totalBytes) {
        // 若并发分片中途受阻，无缝回退至支持断点续传的单流下载兜底
        const bool fallbackOk =
            DownloadSingleStreamFallback(hSession, host, uc.nPort, urlPath, flags, dstPath, totalBytes, onProgress);
        WinHttpCloseHandle(hSession);
        return fallbackOk;
    }

    WinHttpCloseHandle(hSession);
    if (onProgress) {
        const double elapsedSec = std::max(0.05, static_cast<double>(GetTickCount64() - dlStartMs) / 1000.0);
        onProgress({100, totalBytes, totalBytes, static_cast<double>(totalBytes) / elapsedSec});
    }
    return true;
}

}  // namespace

UpdateChecker::UpdateChecker() : m_state(std::make_shared<SharedState>()) {
    m_state->status.currentVersion = kMacDockVersionStr;
    m_state->status.latestVersion = kMacDockVersionStr;
}

UpdateChecker::~UpdateChecker() {
    if (m_state) m_state->shuttingDown.store(true);
}

std::wstring UpdateChecker::ComputeFileSha256Hex(const std::wstring& filePath) {
    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return {};

    HCRYPTPROV hProv = 0;
    HCRYPTHASH hHash = 0;
    std::wstring hex;
    if (CryptAcquireContextW(&hProv, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
        if (CryptCreateHash(hProv, CALG_SHA_256, 0, 0, &hHash)) {
            std::vector<BYTE> buf(131072);
            DWORD readBytes = 0;
            bool ok = true;
            while (ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &readBytes, nullptr)) {
                if (readBytes == 0) break;
                if (!CryptHashData(hHash, buf.data(), readBytes, 0)) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                BYTE digest[32]{};
                DWORD digestLen = sizeof(digest);
                if (CryptGetHashParam(hHash, HP_HASHVAL, digest, &digestLen, 0) && digestLen == 32) {
                    static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
                    hex.reserve(64);
                    for (DWORD i = 0; i < digestLen; ++i) {
                        hex.push_back(kHex[(digest[i] >> 4) & 0xF]);
                        hex.push_back(kHex[digest[i] & 0xF]);
                    }
                }
            }
            CryptDestroyHash(hHash);
        }
        CryptReleaseContext(hProv, 0);
    }
    CloseHandle(hFile);
    return hex;
}

bool UpdateChecker::VerifyDownloadedSetup(const std::wstring& filePath, uint64_t expectedBytes,
                                          const std::wstring& expectedSha256, std::wstring& outReason) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &fad)) {
        outReason = L"下载的安装包文件不存在";
        return false;
    }
    const uint64_t actualBytes =
        (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
    if (expectedBytes > 0) {
        if (actualBytes != expectedBytes) {
            outReason = L"安装包大小不完整（已下 " + FormatDownloadSizeMb(actualBytes) + L"，预期 " +
                        FormatDownloadSizeMb(expectedBytes) + L"）";
            return false;
        }
    } else if (actualBytes < 512 * 1024) {
        outReason = L"安装包体积异常过小，可能被网络中断";
        return false;
    }

    // 验证 PE 头 'M','Z'
    {
        HANDLE h = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            outReason = L"无法读取安装包进行完整性校验";
            return false;
        }
        char sig[2]{};
        DWORD got = 0;
        const bool sigOk = (ReadFile(h, sig, 2, &got, nullptr) && got == 2 && sig[0] == 'M' && sig[1] == 'Z');
        CloseHandle(h);
        if (!sigOk) {
            outReason = L"下载文件不是有效的 Windows 安装程序（可能返回了网络错误页）";
            return false;
        }
    }

    const std::wstring trimmedExpect = Str::Trim(expectedSha256);
    const std::wstring normExpect = NormalizeUpperHex(trimmedExpect);
    if (trimmedExpect.size() != 64 || normExpect.size() != 64) {
        outReason = L"缺少有效的 64 位 SHA-256 校验摘要，已拒绝自动执行安装包";
        return false;
    }
    const std::wstring actualHash = ComputeFileSha256Hex(filePath);
    if (actualHash.size() != 64 || actualHash != normExpect) {
        outReason = L"SHA-256 校验失败（安装包损坏或传输不完整）";
        return false;
    }
    outReason.clear();
    return true;
}

std::vector<ByteRangeSlice> UpdateChecker::ComputeParallelByteRanges(uint64_t totalBytes, size_t maxParts) {
    std::vector<ByteRangeSlice> out;
    if (totalBytes == 0) return out;
    const size_t parts = std::max<size_t>(1, std::min<size_t>(maxParts, static_cast<size_t>((totalBytes + 262143) / 262144)));
    const uint64_t baseChunk = totalBytes / parts;
    uint64_t cursor = 0;
    for (size_t i = 0; i < parts; ++i) {
        const uint64_t end = (i + 1 == parts) ? (totalBytes - 1) : (cursor + baseChunk - 1);
        out.push_back({cursor, end});
        cursor = end + 1;
    }
    return out;
}

int UpdateChecker::CompareSemver(const std::wstring& a, const std::wstring& b) {
    const ParsedSemver pa = ParseVersionParts(a);
    const ParsedSemver pb = ParseVersionParts(b);
    const size_t n = std::max(pa.core.size(), pb.core.size());
    for (size_t i = 0; i < n; ++i) {
        const int va = i < pa.core.size() ? pa.core[i] : 0;
        const int vb = i < pb.core.size() ? pb.core[i] : 0;
        if (va != vb) return va < vb ? -1 : 1;
    }
    const bool preA = !pa.prerelease.empty();
    const bool preB = !pb.prerelease.empty();
    if (!preA && !preB) return 0;
    if (preA != preB) return preA ? -1 : 1;

    const size_t preN = std::min(pa.prerelease.size(), pb.prerelease.size());
    for (size_t i = 0; i < preN; ++i) {
        const int cmp = ComparePrereleaseId(pa.prerelease[i], pb.prerelease[i]);
        if (cmp != 0) return cmp;
    }
    if (pa.prerelease.size() != pb.prerelease.size()) {
        return pa.prerelease.size() < pb.prerelease.size() ? -1 : 1;
    }
    return 0;
}

std::vector<std::wstring> UpdateChecker::LoadDeveloperChangelogLines() {
    std::vector<std::filesystem::path> candidates;
    if (const std::wstring rootCl = Str::ResolveBundledPath(L"CHANGELOG.md"); !rootCl.empty()) {
        candidates.emplace_back(rootCl);
    }
    const std::wstring curRel = std::wstring(L"changelogs\\CHANGELOG-v") + kMacDockVersionStr + L".md";
    if (const std::wstring resolved = Str::ResolveBundledPath(curRel.c_str()); !resolved.empty()) {
        candidates.emplace_back(resolved);
    }
    if (const std::wstring fallbackPrev = Str::ResolveBundledPath(L"changelogs\\CHANGELOG-v4.0.0.md");
        !fallbackPrev.empty()) {
        candidates.emplace_back(fallbackPrev);
    }

    for (const auto& p : candidates) {
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs.is_open()) continue;
        std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (raw.size() >= 3 && static_cast<uint8_t>(raw[0]) == 0xEF &&
            static_cast<uint8_t>(raw[1]) == 0xBB && static_cast<uint8_t>(raw[2]) == 0xBF) {
            raw.erase(0, 3);
        }
        const std::wstring text = Str::FromUtf8(raw);
        std::vector<std::wstring> lines;
        size_t start = 0;
        while (start <= text.size()) {
            size_t end = text.find(L'\n', start);
            std::wstring line = (end == std::wstring::npos) ? text.substr(start) : text.substr(start, end - start);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            if (!line.empty()) lines.push_back(std::move(line));
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        if (!lines.empty()) return lines;
    }

    return {
        std::wstring(L"# MacDock v") + kMacDockVersionStr + L" 最终正式版开发者日志",
        L"• 全新物理光学液态水晶玻璃图标与 Apple 旗舰 × 腾讯软件风官方图形安装程序",
        L"• Finder 实时网速点击弹出应用流量排行、TUN 模式 Wi-Fi 精准识别与蓝牙系统级真连接同步",
        L"• 新增航空仪表盘系统监控小组件、Dock 可开关时钟农历日历与启动台隐藏软件名称模式",
        L"• 根治 QQ 最小化卡死、拼多多等最小化唤醒、台前调度联动及微信长周期消息通知稳定性",
        L"• 偏好设置新增开机自启开关，全面统一 v4.0.0 版本标识与 Apple 官方风格官网",
    };
}

UpdateCheckStatus UpdateChecker::Status() const {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    return m_state->status;
}

void UpdateChecker::CheckAsync(HWND notifyHwnd, UINT notifyMsg, bool manualTrigger) {
    bool expected = false;
    if (!m_state->busy.compare_exchange_strong(expected, true)) return;

    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        m_state->status.checking = true;
        m_state->status.statusText = L"正在连接官方宣传站 (macdock-win.pages.dev) 检查新版本...";
    }

    auto state = m_state;
    std::thread([state, notifyHwnd, notifyMsg, manualTrigger]() {
        bool foundNew = false;
        try {
            WinRtApartmentGuard rtGuard;
            const std::wstring verPath = L"/version.json?_t=" + std::to_wstring(GetTickCount64());
            const std::string body = WinHttpGetUtf8(L"macdock-win.pages.dev", verPath.c_str());
            if (!state->shuttingDown.load()) {
                JsonObject obj{nullptr};
                if (!body.empty() && JsonObject::TryParse(Str::FromUtf8(body), obj)) {
                    std::wstring rawTag;
                    if (obj.HasKey(L"version") && obj.Lookup(L"version").ValueType() == JsonValueType::String) {
                        rawTag = std::wstring(obj.Lookup(L"version").GetString());
                    } else if (obj.HasKey(L"tag_name") &&
                               obj.Lookup(L"tag_name").ValueType() == JsonValueType::String) {
                        rawTag = std::wstring(obj.Lookup(L"tag_name").GetString());
                    }
                    if (!rawTag.empty() && (rawTag[0] == L'v' || rawTag[0] == L'V')) rawTag.erase(0, 1);
                    std::wstring tag;
                    TryMakeSafeVersion(rawTag, tag);

                    std::wstring htmlUrl = L"https://macdock-win.pages.dev/#download";
                    if (obj.HasKey(L"html_url") && obj.Lookup(L"html_url").ValueType() == JsonValueType::String) {
                        const std::wstring cand = std::wstring(obj.Lookup(L"html_url").GetString());
                        if (IsAllowedRemoteShellUrl(cand)) htmlUrl = cand;
                    }

                    std::wstring notes;
                    if (obj.HasKey(L"notes") && obj.Lookup(L"notes").ValueType() == JsonValueType::String) {
                        notes = std::wstring(obj.Lookup(L"notes").GetString());
                    } else if (obj.HasKey(L"body") && obj.Lookup(L"body").ValueType() == JsonValueType::String) {
                        notes = std::wstring(obj.Lookup(L"body").GetString());
                    }

                    std::wstring dlUrl;
                    if (obj.HasKey(L"download_url") &&
                        obj.Lookup(L"download_url").ValueType() == JsonValueType::String) {
                        const std::wstring cand = std::wstring(obj.Lookup(L"download_url").GetString());
                        if (IsSafeHttpsUrl(cand)) dlUrl = cand;
                    }
                    uint64_t expectedBytes = 0;
                    if (obj.HasKey(L"setupSizeBytes") &&
                        obj.Lookup(L"setupSizeBytes").ValueType() == JsonValueType::Number) {
                        const double v = obj.Lookup(L"setupSizeBytes").GetNumber();
                        if (v > 0) expectedBytes = static_cast<uint64_t>(v);
                    }
                    std::wstring expectedSha;
                    if (obj.HasKey(L"sha256_setup") &&
                        obj.Lookup(L"sha256_setup").ValueType() == JsonValueType::String) {
                        const std::wstring rawSha = std::wstring(obj.Lookup(L"sha256_setup").GetString());
                        if (IsStrictSha256Hex(rawSha)) {
                            expectedSha = NormalizeUpperHex(Str::Trim(rawSha));
                        }
                    }
                    std::wstring quarkUrl;
                    if (obj.HasKey(L"quark_url") &&
                        obj.Lookup(L"quark_url").ValueType() == JsonValueType::String) {
                        const std::wstring cand = std::wstring(obj.Lookup(L"quark_url").GetString());
                        if (IsAllowedRemoteShellUrl(cand)) quarkUrl = cand;
                    }
                    if (dlUrl.empty() && obj.HasKey(L"assets") &&
                        obj.Lookup(L"assets").ValueType() == JsonValueType::Array) {
                        for (const auto& elem : obj.Lookup(L"assets").GetArray()) {
                            if (elem.ValueType() != JsonValueType::Object) continue;
                            const auto ao = elem.GetObject();
                            std::wstring name, burl;
                            if (ao.HasKey(L"name") && ao.Lookup(L"name").ValueType() == JsonValueType::String) {
                                name = std::wstring(ao.Lookup(L"name").GetString());
                            }
                            if (ao.HasKey(L"browser_download_url") &&
                                ao.Lookup(L"browser_download_url").ValueType() == JsonValueType::String) {
                                burl = std::wstring(ao.Lookup(L"browser_download_url").GetString());
                            }
                            if (!burl.empty() && IsSafeHttpsUrl(burl) &&
                                (name.empty() || name.find(L".exe") != std::wstring::npos)) {
                                dlUrl = burl;
                                if (expectedBytes == 0 && ao.HasKey(L"size") &&
                                    ao.Lookup(L"size").ValueType() == JsonValueType::Number) {
                                    const double sv = ao.Lookup(L"size").GetNumber();
                                    if (sv > 0) expectedBytes = static_cast<uint64_t>(sv);
                                }
                                break;
                            }
                        }
                    }

                    if (obj.HasKey(L"compat_rules_url") &&
                        obj.Lookup(L"compat_rules_url").ValueType() == JsonValueType::String) {
                        const std::wstring rulesUrl = std::wstring(obj.Lookup(L"compat_rules_url").GetString());
                        std::wstring rulesHost;
                        if (IsSafeHttpsUrl(rulesUrl, &rulesHost) && rulesHost == L"macdock-win.pages.dev") {
                            URL_COMPONENTS uc{};
                            uc.dwStructSize = sizeof(uc);
                            wchar_t urlPath[512]{};
                            uc.lpszUrlPath = urlPath;
                            uc.dwUrlPathLength = ARRAYSIZE(urlPath);
                            if (WinHttpCrackUrl(rulesUrl.c_str(), static_cast<DWORD>(rulesUrl.size()), 0, &uc) &&
                                uc.dwUrlPathLength > 0) {
                                const std::wstring reqPath(uc.lpszUrlPath, uc.dwUrlPathLength);
                                const std::string rulesBody = WinHttpGetUtf8(L"macdock-win.pages.dev", reqPath.c_str());
                                if (!rulesBody.empty()) {
                                    CompatRules::ApplyRemoteJson(rulesBody);
                                }
                            }
                        }
                    }

                    std::lock_guard<std::mutex> lk(state->mutex);
                    state->status.checking = false;
                    if (!tag.empty()) {
                        state->status.latestVersion = tag;
                        state->status.releaseUrl = htmlUrl;
                        state->status.downloadUrl = dlUrl;
                        state->status.expectedSetupBytes = expectedBytes;
                        state->status.expectedSetupSha256 = expectedSha;
                        state->status.quarkUrl = quarkUrl;
                        state->status.releaseNotes = notes;
                        foundNew = CompareSemver(kMacDockVersionStr, tag) < 0;
                        state->status.hasUpdate = foundNew;
                        state->status.statusText =
                            foundNew ? (L"官方网站已发布新版本 v" + tag + L"！可一键极速下载无缝升级")
                                     : (L"当前已是官方最新版本 v" + std::wstring(kMacDockVersionStr));
                    } else {
                        state->status.statusText = L"当前已是最新版本 v" + std::wstring(kMacDockVersionStr);
                    }
                } else {
                    std::lock_guard<std::mutex> lk(state->mutex);
                    state->status.checking = false;
                    state->status.statusText =
                        manualTrigger
                            ? (L"暂时无法连接官方宣传网站，当前版本 v" + std::wstring(kMacDockVersionStr))
                            : (L"当前运行版本 v" + std::wstring(kMacDockVersionStr));
                }
            }
        } catch (...) {
            std::lock_guard<std::mutex> lk(state->mutex);
            state->status.checking = false;
            state->status.statusText = L"检查更新未完成，当前版本 v" + std::wstring(kMacDockVersionStr);
        }
        state->busy.store(false);
        if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
            PostMessageW(notifyHwnd, notifyMsg, foundNew ? 1 : 0, manualTrigger ? 1 : 0);
        }
    }).detach();
}

void UpdateChecker::DownloadAndUpgradeAsync(HWND notifyHwnd, UINT notifyMsg) {
    std::wstring dlUrl;
    std::wstring htmlUrl;
    std::wstring quarkUrl;
    std::wstring targetVer;
    uint64_t expectedBytes = 0;
    std::wstring expectedSha256;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        dlUrl = m_state->status.downloadUrl;
        htmlUrl = m_state->status.releaseUrl;
        quarkUrl = m_state->status.quarkUrl;
        targetVer = m_state->status.latestVersion;
        expectedBytes = m_state->status.expectedSetupBytes;
        expectedSha256 = m_state->status.expectedSetupSha256;
    }

    if (dlUrl.empty() || !IsSafeHttpsUrl(dlUrl)) {
        OpenSafeRemoteUrl(htmlUrl);
        return;
    }

    bool expected = false;
    if (!m_state->busy.compare_exchange_strong(expected, true)) return;

    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        m_state->status.downloading = true;
        m_state->status.downloadProgressPct = 1;
        m_state->status.statusText = L"⚡ 正在连接 6 线程分片极速下载安装包 (1%)...";
    }
    if (notifyHwnd && IsWindow(notifyHwnd)) {
        PostMessageW(notifyHwnd, notifyMsg, 2, 1);
    }

    auto state = m_state;
    std::thread([state, dlUrl, htmlUrl, quarkUrl, targetVer, expectedBytes, expectedSha256, notifyHwnd,
                 notifyMsg]() {
        bool verifiedOk = false;
        bool launchedInstaller = false;
        DWORD launchErr = 0;
        std::wstring failReason;
        std::wstring setupPath;

        ComApartmentGuard comGuard;
        try {
            wchar_t tmpDir[MAX_PATH]{};
            GetTempPathW(ARRAYSIZE(tmpDir), tmpDir);

            std::wstring safeVer;
            if (!TryMakeSafeVersion(targetVer, safeVer)) {
                failReason = L"远端版本号格式非法，已拒绝自动下载安装";
            } else if (!IsStrictSha256Hex(expectedSha256)) {
                failReason = L"缺少有效的 64 位 SHA-256 校验摘要，已拒绝自动执行安装包";
            } else {
                setupPath = std::wstring(tmpDir) + L"MacDock-Setup-" + safeVer + L"-x64.exe";
                const std::wstring partPath = setupPath + L".part";

                // 若本地临时目录已存在通过 SHA-256 完整校验的同版本安装包，直接复用零等待！
                std::wstring reuseReason;
                verifiedOk = VerifyDownloadedSetup(setupPath, expectedBytes, expectedSha256, reuseReason);
                bool downloadedOk = verifiedOk;

                if (!verifiedOk) {
                    DeleteFileW(partPath.c_str());
                    downloadedOk = DownloadHttpsToFile(dlUrl, partPath, expectedBytes, [&](const DownloadProgressInfo& info) {
                        {
                            std::lock_guard<std::mutex> lk(state->mutex);
                            state->status.downloadProgressPct = info.pct;
                            std::wstring msg = L"⚡ 6 线程极速下载中 " + std::to_wstring(info.pct) + L"%";
                            if (info.total > 0) {
                                msg += L" (" + FormatDownloadSizeMb(info.downloaded) + L" / " +
                                       FormatDownloadSizeMb(info.total) + L" · " +
                                       FormatDownloadSpeed(info.bytesPerSec) + L")";
                            } else if (info.downloaded > 0) {
                                msg += L" (" + FormatDownloadSizeMb(info.downloaded) + L" · " +
                                       FormatDownloadSpeed(info.bytesPerSec) + L")";
                            }
                            state->status.statusText = std::move(msg);
                        }
                        if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
                            PostMessageW(notifyHwnd, notifyMsg, 2, info.pct);
                        }
                    });

                    if (downloadedOk) {
                        {
                            std::lock_guard<std::mutex> lk(state->mutex);
                            state->status.statusText = L"🔒 下载完成，正在执行 SHA-256 完整性校验...";
                        }
                        if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
                            PostMessageW(notifyHwnd, notifyMsg, 2, 100);
                        }
                        verifiedOk = VerifyDownloadedSetup(partPath, expectedBytes, expectedSha256, failReason);
                        if (verifiedOk) {
                            if (!MoveFileExW(partPath.c_str(), setupPath.c_str(),
                                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                                verifiedOk = false;
                                failReason = L"写入临时安装包失败（可能被安全软件拦截）";
                            }
                        }
                        if (!verifiedOk) {
                            DeleteFileW(partPath.c_str());
                        }
                    } else {
                        DeleteFileW(partPath.c_str());
                        failReason = L"网络传输中断，直连下载未完成";
                    }
                }

                if (verifiedOk) {
                    // 解析当前 MacDock.exe 真实所在目录与当前进程 PID，传入安装程序确保 100% 精准覆写当前安装路径！
                    wchar_t exePathBuf[MAX_PATH * 2]{};
                    GetModuleFileNameW(nullptr, exePathBuf, ARRAYSIZE(exePathBuf));
                    const std::wstring curDir = std::filesystem::path(exePathBuf).parent_path().wstring();
                    const std::wstring params = L"/S /upgrade-notify /D=\"" + curDir + L"\" /parent-pid=" +
                                                std::to_wstring(GetCurrentProcessId());

                    {
                        std::lock_guard<std::mutex> lk(state->mutex);
                        state->status.statusText = L"🚀 校验通过！正在启动无缝覆盖安装程序...";
                    }
                    if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
                        PostMessageW(notifyHwnd, notifyMsg, 2, 100);
                    }

                    SHELLEXECUTEINFOW sei{};
                    sei.cbSize = sizeof(sei);
                    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
                    sei.lpVerb = L"open";
                    sei.lpFile = setupPath.c_str();
                    sei.lpParameters = params.c_str();
                    sei.lpDirectory = tmpDir;
                    sei.nShow = SW_SHOWNORMAL;
                    if (ShellExecuteExW(&sei)) {
                        launchedInstaller = true;
                    } else {
                        launchErr = GetLastError();
                        Log::Write(L"UpdateChecker ShellExecuteExW failed err=%lu path=%ls", launchErr,
                                   setupPath.c_str());
                    }
                }
            }
        } catch (...) {
            verifiedOk = false;
            launchedInstaller = false;
            if (failReason.empty()) failReason = L"下载或校验过程中发生异常";
        }

        {
            std::lock_guard<std::mutex> lk(state->mutex);
            state->status.downloading = false;
            if (launchedInstaller) {
                state->status.downloadProgressPct = 100;
                state->status.statusText = L"✅ 安装程序已拉起！正在自动退出旧版完成无缝覆盖升级...";
            } else if (verifiedOk) {
                state->status.statusText =
                    L"⚠️ 安装程序被系统拦截或取消启动（错误码 " + std::to_wstring(launchErr) +
                    L"），已为您定位安装包，请双击运行升级";
            } else {
                state->status.downloadProgressPct = 0;
                state->status.statusText = L"⚠️ " + failReason + L"（已打开高速下载页/网盘备用通道）";
            }
        }
        state->busy.store(false);

        if (launchedInstaller) {
            // 发送 wParam=4 通知 DockWindow 立即保存配置并优雅退出，彻底释放 MacDock.exe 锁与单实例互斥锁！
            if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
                PostMessageW(notifyHwnd, notifyMsg, 4, 0);
            }
        } else {
            if (!state->shuttingDown.load() && notifyHwnd && IsWindow(notifyHwnd)) {
                PostMessageW(notifyHwnd, notifyMsg, 3, 0);
            }
            if (verifiedOk) {
                const std::wstring selArg = L"/select,\"" + setupPath + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", selArg.c_str(), nullptr, SW_SHOWNORMAL);
            } else {
                const std::wstring fallbackUrl = IsAllowedRemoteShellUrl(quarkUrl) ? quarkUrl : htmlUrl;
                OpenSafeRemoteUrl(fallbackUrl);
            }
        }
    }).detach();
}
