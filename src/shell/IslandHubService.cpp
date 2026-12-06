#include "pch.h"

#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/IslandHubService.h"
#include "shell/TrayBridge.h"
#include "ui/NotificationLayout.h"

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

namespace {

std::mutex g_islandEventIoMutex;

struct ScopedWinRtApartment {
    bool initialized = false;
    explicit ScopedWinRtApartment(winrt::apartment_type type = winrt::apartment_type::multi_threaded) {
        try {
            winrt::init_apartment(type);
            initialized = true;
        } catch (...) {
            initialized = false;
        }
    }
    ~ScopedWinRtApartment() {
        if (initialized) {
            try {
                winrt::uninit_apartment();
            } catch (...) {
            }
        }
    }
    ScopedWinRtApartment(const ScopedWinRtApartment&) = delete;
    ScopedWinRtApartment& operator=(const ScopedWinRtApartment&) = delete;
};

bool ContainsControlChars(const std::wstring& s) {
    for (wchar_t ch : s) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\0') return true;
    }
    return false;
}

std::string WinHttpAuthGet(const std::wstring& fullUrl, const std::wstring& bearerKey) {
    if (!bearerKey.empty() && ContainsControlChars(bearerKey)) return {};

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    if (!WinHttpCrackUrl(fullUrl.c_str(), 0, 0, &uc)) return {};

    const bool isHttps =
        (static_cast<int>(uc.nScheme) == 2 || uc.nPort == INTERNET_DEFAULT_HTTPS_PORT ||
         _wcsnicmp(fullUrl.c_str(), L"https://", 8) == 0);
    if (!bearerKey.empty() && !isHttps) {
        const bool isLoopback = (_wcsicmp(host, L"localhost") == 0 ||
                                 wcscmp(host, L"127.0.0.1") == 0 ||
                                 wcscmp(host, L"::1") == 0 ||
                                 wcscmp(host, L"[::1]") == 0);
        if (!isLoopback) {
            LOG(L"IslandHubService: blocked sending Bearer token over plaintext HTTP to %s", host);
            return {};
        }
    }

    HINTERNET hSession = WinHttpOpen(L"MacDock-IslandHub/4.0.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return {};
    WinHttpSetTimeouts(hSession, 3500, 4500, 5000, 6000);

    std::string out;
    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (hConn) {
        const DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (hReq) {
            DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
            WinHttpSetOption(hReq, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
            std::wstring hdr = L"Accept: application/json\r\n";
            if (!bearerKey.empty()) {
                hdr += L"Authorization: Bearer " + bearerKey + L"\r\n";
            }
            if (WinHttpSendRequest(hReq, hdr.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0,
                                   0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD status = 0, sz = sizeof(status);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                if (status == 200) {
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0 && out.size() < 128 * 1024) {
                        const DWORD toRead = std::min<DWORD>(
                            avail, static_cast<DWORD>(std::min<size_t>(16384, 128 * 1024 - out.size())));
                        const size_t prev = out.size();
                        out.resize(prev + toRead);
                        DWORD got = 0;
                        if (WinHttpReadData(hReq, out.data() + prev, toRead, &got) && got > 0) {
                            out.resize(prev + got);
                        } else {
                            out.resize(prev);
                            break;
                        }
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConn);
    }
    WinHttpCloseHandle(hSession);
    return out;
}

std::wstring TrimTrailingSlash(std::wstring s) {
    while (!s.empty() && (s.back() == L'/' || s.back() == L' ')) s.pop_back();
    return s;
}

// 自动识别 OpenAI / OneAPI / NewAPI / CodeX中转 / WorkBuddy中转 / DeepSeek 额度查询接口
bool TryFetchLiveAiQuota(const AiQuotaProviderConfig& cfg, double& ioTotal, double& ioUsed,
                         std::wstring& ioUnit, std::wstring& outNote) {
    if (cfg.endpoint.empty() || cfg.apiKey.empty()) return false;
    const std::wstring base = TrimTrailingSlash(cfg.endpoint);
    std::wstring lower = base;
    CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));

    // Anthropic / Google Gemini / 火山方舟官方直连接口无公开客户端 Key 余额查询路由，直接使用本地额度账本
    if (lower.find(L"anthropic.com") != std::wstring::npos ||
        lower.find(L"googleapis.com") != std::wstring::npos ||
        lower.find(L"volces.com") != std::wstring::npos) {
        outNote = L"本地额度账本";
        return false;
    }

    // 1. DeepSeek 官方余额接口: GET /user/balance
    if (lower.find(L"deepseek") != std::wstring::npos) {
        std::wstring rootUrl = base;
        if (rootUrl.size() > 3 && rootUrl.substr(rootUrl.size() - 3) == L"/v1") {
            rootUrl.resize(rootUrl.size() - 3);
        }
        const std::string raw = WinHttpAuthGet(rootUrl + L"/user/balance", cfg.apiKey);
        JsonObject obj{nullptr};
        if (!raw.empty() && JsonObject::TryParse(Str::FromUtf8(raw), obj) && obj.HasKey(L"balance_infos")) {
            const auto arr = obj.Lookup(L"balance_infos");
            if (arr.ValueType() == JsonValueType::Array && arr.GetArray().Size() > 0) {
                const auto b0 = arr.GetArray().GetAt(0).GetObject();
                if (b0.HasKey(L"total_balance") && b0.Lookup(L"total_balance").ValueType() == JsonValueType::String) {
                    const double rem = _wtof(b0.Lookup(L"total_balance").GetString().c_str());
                    if (b0.HasKey(L"currency") && b0.Lookup(L"currency").ValueType() == JsonValueType::String) {
                        const std::wstring cur(b0.Lookup(L"currency").GetString());
                        ioUnit = (cur == L"CNY") ? L"¥" : L"$";
                    }
                    if (ioTotal < rem) ioTotal = rem;
                    ioUsed = std::max(0.0, ioTotal - rem);
                    outNote = L"API 实时余额已同步";
                    return true;
                }
            }
        }
    }

    // 2. OpenAI / OneAPI / NewAPI 兼容账单接口: /v1/dashboard/billing/subscription + usage
    std::wstring v1Base = base;
    if (v1Base.find(L"/v1") == std::wstring::npos && v1Base.find(L"/api") == std::wstring::npos) {
        v1Base += L"/v1";
    }
    const std::string subRaw = WinHttpAuthGet(v1Base + L"/dashboard/billing/subscription", cfg.apiKey);
    JsonObject subObj{nullptr};
    if (!subRaw.empty() && JsonObject::TryParse(Str::FromUtf8(subRaw), subObj) &&
        subObj.HasKey(L"hard_limit_usd") &&
        subObj.Lookup(L"hard_limit_usd").ValueType() == JsonValueType::Number) {
        const double limitUsd = subObj.Lookup(L"hard_limit_usd").GetNumber();
        double usedUsd = ioUsed;

        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t usageUrl[512]{};
        swprintf_s(usageUrl, L"%s/dashboard/billing/usage?start_date=%04u-%02u-01&end_date=%04u-%02u-%02u",
                   v1Base.c_str(), st.wYear, st.wMonth, st.wYear, st.wMonth, st.wDay);
        const std::string useRaw = WinHttpAuthGet(usageUrl, cfg.apiKey);
        JsonObject useObj{nullptr};
        if (!useRaw.empty() && JsonObject::TryParse(Str::FromUtf8(useRaw), useObj) &&
            useObj.HasKey(L"total_usage") &&
            useObj.Lookup(L"total_usage").ValueType() == JsonValueType::Number) {
            usedUsd = useObj.Lookup(L"total_usage").GetNumber() / 100.0;
        }
        if (limitUsd > 0.001) {
            ioTotal = limitUsd;
            ioUsed = std::clamp(usedUsd, 0.0, ioTotal);
            outNote = L"API 账单已同步";
            return true;
        }
    }

    return false;
}

// 原生零外部依赖 WinSock2 + Schannel TLS 1.2/1.3 IMAP 未读邮件数查询
bool QueryImapUnseenViaSchannel(const std::wstring& host, int port, const std::wstring& email,
                                const std::wstring& password, int& outUnseen, std::wstring& outErr) {
    outUnseen = 0;
    if (host.empty() || email.empty() || password.empty()) {
        outErr = L"请填写邮箱地址与授权码";
        return false;
    }
    if (ContainsControlChars(host) || ContainsControlChars(email) || ContainsControlChars(password)) {
        outErr = L"邮箱或授权码包含非法控制字符";
        return false;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        outErr = L"网络初始化失败";
        return false;
    }

    bool success = false;
    SOCKET sock = INVALID_SOCKET;
    addrinfoW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    wchar_t portStr[16]{};
    swprintf_s(portStr, L"%d", port > 0 ? port : 993);
    addrinfoW* res = nullptr;
    if (GetAddrInfoW(host.c_str(), portStr, &hints, &res) == 0 && res) {
        for (addrinfoW* p = res; p; p = p->ai_next) {
            sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (sock == INVALID_SOCKET) continue;
            DWORD timeoutMs = 6000;
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            if (connect(sock, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) break;
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
        FreeAddrInfoW(res);
    }

    if (sock == INVALID_SOCKET) {
        outErr = L"无法连接 IMAP 服务器 " + host;
        WSACleanup();
        return false;
    }

    SCHANNEL_CRED scCred{};
    scCred.dwVersion = SCHANNEL_CRED_VERSION;
    scCred.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT | 0x00001000 /*SP_PROT_TLS1_3_CLIENT*/;
    scCred.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_AUTO_CRED_VALIDATION;

    CredHandle hCred{};
    TimeStamp expiry{};
    if (AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                  &scCred, nullptr, nullptr, &hCred, &expiry) == SEC_E_OK) {
        CtxtHandle hCtx{};
        bool hasCtx = false;
        const DWORD reqFlags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                               ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;

        auto sendAll = [&](const char* data, int len) -> bool {
            int sent = 0;
            while (sent < len) {
                const int n = send(sock, data + sent, len - sent, 0);
                if (n <= 0) return false;
                sent += n;
            }
            return true;
        };

        SecBuffer outBuf{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuf};
        DWORD outAttrs = 0;
        SECURITY_STATUS ss = InitializeSecurityContextW(&hCred, nullptr, const_cast<SEC_WCHAR*>(host.c_str()),
                                                        reqFlags, 0, SECURITY_NATIVE_DREP, nullptr, 0, &hCtx,
                                                        &outDesc, &outAttrs, &expiry);
        hasCtx = (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED);
        if (outBuf.pvBuffer && outBuf.cbBuffer > 0) {
            const bool sentOk =
                sendAll(static_cast<const char*>(outBuf.pvBuffer), static_cast<int>(outBuf.cbBuffer));
            FreeContextBuffer(outBuf.pvBuffer);
            if (!sentOk) ss = SEC_E_INTERNAL_ERROR;
        }

        std::vector<char> ioBuf(32768);
        DWORD ioLen = 0;
        while (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (ioLen >= ioBuf.size()) {
                ss = SEC_E_INTERNAL_ERROR;
                break;
            }
            const int r = recv(sock, ioBuf.data() + ioLen, static_cast<int>(ioBuf.size() - ioLen), 0);
            if (r <= 0) {
                ss = SEC_E_INTERNAL_ERROR;
                break;
            }
            ioLen += static_cast<DWORD>(r);

            SecBuffer inBufs[2] = {{ioLen, SECBUFFER_TOKEN, ioBuf.data()}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBufs};
            outBuf = {0, SECBUFFER_TOKEN, nullptr};
            outDesc = {SECBUFFER_VERSION, 1, &outBuf};

            ss = InitializeSecurityContextW(&hCred, &hCtx, const_cast<SEC_WCHAR*>(host.c_str()), reqFlags, 0,
                                            SECURITY_NATIVE_DREP, &inDesc, 0, nullptr, &outDesc, &outAttrs,
                                            &expiry);
            if (outBuf.pvBuffer && outBuf.cbBuffer > 0) {
                const bool sentOk =
                    sendAll(static_cast<const char*>(outBuf.pvBuffer), static_cast<int>(outBuf.cbBuffer));
                FreeContextBuffer(outBuf.pvBuffer);
                if (!sentOk) {
                    ss = SEC_E_INTERNAL_ERROR;
                    break;
                }
            }
            if (ss == SEC_E_INCOMPLETE_MESSAGE) continue;
            if (inBufs[1].BufferType == SECBUFFER_EXTRA && inBufs[1].cbBuffer > 0) {
                std::memmove(ioBuf.data(), ioBuf.data() + (ioLen - inBufs[1].cbBuffer), inBufs[1].cbBuffer);
                ioLen = inBufs[1].cbBuffer;
            } else {
                ioLen = 0;
            }
        }

        if (ss == SEC_E_OK) {
            SecPkgContext_StreamSizes sizes{};
            if (QueryContextAttributesW(&hCtx, SECPKG_ATTR_STREAM_SIZES, &sizes) == SEC_E_OK) {
                auto tlsSend = [&](const std::string& plain) -> bool {
                    std::vector<char> enc(sizes.cbHeader + plain.size() + sizes.cbTrailer);
                    std::memcpy(enc.data() + sizes.cbHeader, plain.data(), plain.size());
                    SecBuffer bufs[4] = {
                        {sizes.cbHeader, SECBUFFER_STREAM_HEADER, enc.data()},
                        {static_cast<unsigned long>(plain.size()), SECBUFFER_DATA, enc.data() + sizes.cbHeader},
                        {sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, enc.data() + sizes.cbHeader + plain.size()},
                        {0, SECBUFFER_EMPTY, nullptr},
                    };
                    SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
                    if (EncryptMessage(&hCtx, 0, &desc, 0) != SEC_E_OK) return false;
                    const int total = static_cast<int>(bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer);
                    return sendAll(enc.data(), total);
                };

                auto tlsReadUntilTag = [&](const char* tag, std::string& accum) -> bool {
                    accum.clear();
                    for (int iter = 0; iter < 32; ++iter) {
                        if (ioLen > 0) {
                            SecBuffer bufs[4] = {
                                {ioLen, SECBUFFER_DATA, ioBuf.data()},
                                {0, SECBUFFER_EMPTY, nullptr},
                                {0, SECBUFFER_EMPTY, nullptr},
                                {0, SECBUFFER_EMPTY, nullptr},
                            };
                            SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};
                            const SECURITY_STATUS ds = DecryptMessage(&hCtx, &desc, 0, nullptr);
                            if (ds == SEC_E_OK || ds == SEC_I_RENEGOTIATE) {
                                DWORD extra = 0;
                                for (int i = 0; i < 4; ++i) {
                                    if (bufs[i].BufferType == SECBUFFER_DATA && bufs[i].cbBuffer > 0) {
                                        accum.append(static_cast<const char*>(bufs[i].pvBuffer), bufs[i].cbBuffer);
                                    } else if (bufs[i].BufferType == SECBUFFER_EXTRA && bufs[i].cbBuffer > 0) {
                                        std::memmove(ioBuf.data(), bufs[i].pvBuffer, bufs[i].cbBuffer);
                                        extra = bufs[i].cbBuffer;
                                    }
                                }
                                ioLen = extra;
                                if (ds == SEC_I_RENEGOTIATE) {
                                    // TLS 1.3 post-handshake (NewSessionTicket) 或重协商：按微软 Schannel 规范循环消耗 token
                                    SECURITY_STATUS rss = SEC_I_CONTINUE_NEEDED;
                                    for (int step = 0;
                                         (rss == SEC_I_CONTINUE_NEEDED || rss == SEC_E_INCOMPLETE_MESSAGE) &&
                                         step < 12;
                                         ++step) {
                                        if (rss == SEC_E_INCOMPLETE_MESSAGE) {
                                            if (ioLen >= ioBuf.size()) return false;
                                            const int r = recv(sock, ioBuf.data() + ioLen,
                                                               static_cast<int>(ioBuf.size() - ioLen), 0);
                                            if (r <= 0) return false;
                                            ioLen += static_cast<DWORD>(r);
                                        }
                                        SecBuffer rIn[2] = {
                                            {ioLen, SECBUFFER_TOKEN, ioLen > 0 ? ioBuf.data() : nullptr},
                                            {0, SECBUFFER_EMPTY, nullptr},
                                        };
                                        SecBufferDesc rInDesc{SECBUFFER_VERSION, 2, rIn};
                                        SecBuffer rOut{0, SECBUFFER_TOKEN, nullptr};
                                        SecBufferDesc rOutDesc{SECBUFFER_VERSION, 1, &rOut};
                                        DWORD rOutAttrs = 0;
                                        rss = InitializeSecurityContextW(
                                            &hCred, &hCtx, const_cast<SEC_WCHAR*>(host.c_str()), reqFlags, 0,
                                            SECURITY_NATIVE_DREP, &rInDesc, 0, nullptr, &rOutDesc, &rOutAttrs,
                                            &expiry);
                                        if (rOut.pvBuffer && rOut.cbBuffer > 0) {
                                            const bool sentOk =
                                                sendAll(static_cast<const char*>(rOut.pvBuffer),
                                                        static_cast<int>(rOut.cbBuffer));
                                            FreeContextBuffer(rOut.pvBuffer);
                                            if (!sentOk) return false;
                                        }
                                        if (rss == SEC_E_INCOMPLETE_MESSAGE) continue;
                                        if (rIn[1].BufferType == SECBUFFER_EXTRA && rIn[1].cbBuffer > 0) {
                                            std::memmove(ioBuf.data(),
                                                         ioBuf.data() + (ioLen - rIn[1].cbBuffer),
                                                         rIn[1].cbBuffer);
                                            ioLen = rIn[1].cbBuffer;
                                        } else {
                                            ioLen = 0;
                                        }
                                    }
                                    if (rss != SEC_E_OK) return false;
                                    QueryContextAttributesW(&hCtx, SECPKG_ATTR_STREAM_SIZES, &sizes);
                                }
                                if (accum.find(tag) != std::string::npos) return true;
                                continue;
                            }
                            if (ds != SEC_E_INCOMPLETE_MESSAGE) return false;
                        }
                        if (ioLen >= ioBuf.size()) return false;
                        const int r = recv(sock, ioBuf.data() + ioLen, static_cast<int>(ioBuf.size() - ioLen), 0);
                        if (r <= 0) return false;
                        ioLen += static_cast<DWORD>(r);
                    }
                    return accum.find(tag) != std::string::npos;
                };

                auto escapeImap = [](const std::string& s) {
                    std::string out = "\"";
                    for (char c : s) {
                        if (c == '\r' || c == '\n' || c == '\0') continue;
                        if (c == '\\' || c == '"') out.push_back('\\');
                        out.push_back(c);
                    }
                    out.push_back('"');
                    return out;
                };

                std::string resp;
                tlsReadUntilTag("\r\n", resp);  // 读取服务器欢迎行

                // 兼容网易 163/126 邮箱要求的 IMAP ID 声明，防止报 Unsafe Login
                tlsSend("A0 ID (\"name\" \"MacDock\" \"version\" \"4.0.0\")\r\n");
                tlsReadUntilTag("A0 ", resp);

                const std::string loginCmd =
                    "A1 LOGIN " + escapeImap(Str::ToUtf8(email)) + " " + escapeImap(Str::ToUtf8(password)) + "\r\n";
                if (tlsSend(loginCmd) && tlsReadUntilTag("A1 ", resp) && resp.find("A1 OK") != std::string::npos) {
                    if (tlsSend("A2 STATUS INBOX (UNSEEN)\r\n") && tlsReadUntilTag("A2 ", resp)) {
                        const size_t pos = resp.find("UNSEEN ");
                        if (pos != std::string::npos) {
                            outUnseen = std::max(0, std::atoi(resp.c_str() + pos + 7));
                            success = true;
                        } else if (resp.find("A2 OK") != std::string::npos) {
                            success = true;
                        }
                    }
                    tlsSend("A3 LOGOUT\r\n");
                } else {
                    outErr = L"邮箱登录失败（请确认已开启 IMAP 并填入授权码）";
                }
            }
        } else {
            outErr = L"TLS 安全握手失败";
        }
        if (hasCtx) DeleteSecurityContext(&hCtx);
        FreeCredentialsHandle(&hCred);
    }

    closesocket(sock);
    WSACleanup();
    return success;
}

int ParseWeChatTitleUnread(const wchar_t* title) {
    if (!title || !title[0]) return 0;
    // 匹配 "微信 (3)" / "WeChat (12)" / "(5) 微信"
    const wchar_t* lp = wcschr(title, L'(');
    if (!lp) lp = wcschr(title, L'（');
    if (!lp) return 0;
    ++lp;
    int val = 0;
    int digits = 0;
    while (*lp >= L'0' && *lp <= L'9' && digits < 4) {
        val = val * 10 + (*lp - L'0');
        ++lp;
        ++digits;
    }
    if (digits > 0 && (*lp == L')' || *lp == L'）' || *lp == L'+')) {
        return val;
    }
    return 0;
}

}  // namespace

IslandHubService::IslandHubService() : m_state(std::make_shared<SharedState>()) {}

IslandHubService::~IslandHubService() {
    if (m_state) m_state->shuttingDown.store(true);
}

std::wstring IslandHubService::InferImapHost(const std::wstring& emailAddr) {
    const size_t at = emailAddr.find(L'@');
    if (at == std::wstring::npos || at + 1 >= emailAddr.size()) return {};
    std::wstring dom = emailAddr.substr(at + 1);
    CharLowerBuffW(dom.data(), static_cast<DWORD>(dom.size()));

    if (dom == L"qq.com" || dom == L"vip.qq.com" || dom == L"foxmail.com") return L"imap.qq.com";
    if (dom == L"163.com") return L"imap.163.com";
    if (dom == L"126.com") return L"imap.126.com";
    if (dom == L"yeah.net") return L"imap.yeah.net";
    if (dom == L"gmail.com") return L"imap.gmail.com";
    if (dom == L"outlook.com" || dom == L"hotmail.com" || dom == L"live.com") return L"outlook.office365.com";
    if (dom == L"icloud.com" || dom == L"me.com") return L"imap.mail.me.com";
    if (dom == L"sina.com") return L"imap.sina.com";
    if (dom == L"aliyun.com") return L"imap.aliyun.com";
    return L"imap." + dom;
}

void IslandHubService::Configure(const DockConfig& cfg, HWND notifyHwnd, UINT notifyMsg) {
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        m_state->cfg = cfg;
        m_state->notifyHwnd = notifyHwnd;
        m_state->notifyMsg = notifyMsg;

        // 先根据本地配置即时刷新 AI 额度面板，确保零延迟响应设置修改
        m_state->snap.aiItems.clear();
        m_state->snap.activeAiCount = 0;
        m_state->snap.anyLowQuota = false;
        for (const auto& p : cfg.aiProviders) {
            AiQuotaStatusItem item;
            item.id = p.id;
            item.name = p.name;
            item.unit = p.unit.empty() ? L"$" : p.unit;
            item.total = std::max(0.01, p.totalQuota);
            item.used = std::clamp(p.usedQuota, 0.0, item.total);
            item.remaining = std::max(0.0, item.total - item.used);
            item.remainingPct = static_cast<float>(item.remaining * 100.0 / item.total);
            item.enabled = p.enabled;
            item.lowAlert = p.enabled && (item.remainingPct <= cfg.aiLowQuotaWarnPct);
            item.statusNote = p.apiKey.empty() ? L"本地额度账本" : L"API 自动同步";
            if (p.enabled) {
                ++m_state->snap.activeAiCount;
                if (item.lowAlert) m_state->snap.anyLowQuota = true;
            }
            m_state->snap.aiItems.push_back(std::move(item));
        }
        // 组装多邮箱账号列表（兼容旧版单邮箱字段回退）
        std::vector<EmailAccountConfig> effectiveEmails = cfg.emailAccounts;
        if (effectiveEmails.empty() && !cfg.emailAddress.empty() && !cfg.emailAuthCode.empty()) {
            EmailAccountConfig legacy;
            legacy.id = L"mail_1";
            legacy.address = cfg.emailAddress;
            legacy.imapHost = cfg.emailImapHost;
            legacy.imapPort = cfg.emailImapPort;
            legacy.authCode = cfg.emailAuthCode;
            legacy.enabled = cfg.emailEnabled;
            legacy.confirmed = true;
            effectiveEmails.push_back(std::move(legacy));
        }

        int boundCnt = 0;
        int enabledCnt = 0;
        std::wstring firstAddr;
        std::vector<EmailAccountStatus> prevStatuses = m_state->snap.emailAccounts;
        m_state->snap.emailAccounts.clear();
        for (const auto& acc : effectiveEmails) {
            if (!acc.confirmed || acc.address.empty()) continue;
            ++boundCnt;
            const bool accActive = cfg.emailEnabled && acc.enabled;
            if (accActive) {
                ++enabledCnt;
                if (firstAddr.empty()) firstAddr = acc.address;
            }
            EmailAccountStatus st;
            st.id = acc.id;
            st.address = acc.address;
            st.enabled = accActive;
            st.statusText = !cfg.emailEnabled ? L"邮箱同步已关闭" : (acc.enabled ? L"正在验证连接..." : L"已暂停同步");
            for (const auto& old : prevStatuses) {
                if (old.address == acc.address && accActive) {
                    st.connected = old.connected;
                    st.unread = old.unread;
                    st.statusText = old.statusText;
                    break;
                }
            }
            m_state->snap.emailAccounts.push_back(std::move(st));
        }

        m_state->snap.boundEmailCount = boundCnt;
        m_state->snap.emailEnabled = cfg.emailEnabled && (enabledCnt > 0);
        m_state->snap.emailAccount = firstAddr;
        if (boundCnt == 0) {
            m_state->snap.emailConnected = false;
            m_state->snap.unreadEmails = 0;
            m_state->snap.emailStatusText = L"未绑定邮箱";
        } else if (!cfg.emailEnabled) {
            m_state->snap.emailConnected = false;
            m_state->snap.unreadEmails = 0;
            m_state->snap.emailStatusText = L"邮箱同步已关闭";
        } else if (enabledCnt == 0) {
            m_state->snap.emailConnected = false;
            m_state->snap.unreadEmails = 0;
            m_state->snap.emailStatusText = L"已绑定邮箱（均已暂停）";
        }
    }
    RequestSyncNow();
}

void IslandHubService::RequestSyncNow() {
    if (!m_state) return;
    m_state->resyncQueued.store(true);
    bool expected = false;
    if (!m_state->syncing.compare_exchange_strong(expected, true)) return;
    m_lastAutoSyncMs = GetTickCount64();

    auto state = m_state;
    std::thread([state]() {
        ScopedWinRtApartment winrtGuard(winrt::apartment_type::multi_threaded);
        try {
            for (;;) {
                while (state->resyncQueued.exchange(false) && !state->shuttingDown.load()) {
                    SyncWorker(state);
                }
                state->syncing.store(false);
                if (state->shuttingDown.load() || !state->resyncQueued.load()) {
                    break;
                }
                bool exp = false;
                if (!state->syncing.compare_exchange_strong(exp, true)) {
                    break;
                }
            }
        } catch (...) {
            state->syncing.store(false);
        }
    }).detach();
}

void IslandHubService::SyncWorker(const std::shared_ptr<SharedState>& state) {
    if (state->shuttingDown.load()) return;

    DockConfig cfg;
    HWND notifyHwnd = nullptr;
    UINT notifyMsg = 0;
    {
        std::lock_guard<std::mutex> lk(state->mutex);
        cfg = state->cfg;
        notifyHwnd = state->notifyHwnd;
        notifyMsg = state->notifyMsg;
    }

    // 1. 同步各启用 AI 服务商余额
    std::vector<AiQuotaStatusItem> nextAi;
    int activeCnt = 0;
    bool anyLow = false;
    for (const auto& p : cfg.aiProviders) {
        AiQuotaStatusItem item;
        item.id = p.id;
        item.name = p.name;
        item.unit = p.unit.empty() ? L"$" : p.unit;
        item.total = std::max(0.01, p.totalQuota);
        item.used = std::clamp(p.usedQuota, 0.0, item.total);
        item.enabled = p.enabled;
        item.statusNote = p.apiKey.empty() ? L"本地额度管理" : L"等待接口响应";

        if (p.enabled && !p.endpoint.empty() && !p.apiKey.empty()) {
            double liveTotal = item.total;
            double liveUsed = item.used;
            std::wstring liveUnit = item.unit;
            std::wstring note;
            if (TryFetchLiveAiQuota(p, liveTotal, liveUsed, liveUnit, note)) {
                item.total = std::max(0.01, liveTotal);
                item.used = std::clamp(liveUsed, 0.0, item.total);
                item.unit = liveUnit;
                item.syncedFromApi = true;
                item.statusNote = note;
            } else {
                item.statusNote = L"使用预设总额度";
            }
        }
        item.remaining = std::max(0.0, item.total - item.used);
        item.remainingPct = static_cast<float>(item.remaining * 100.0 / item.total);
        item.lowAlert = p.enabled && (item.remainingPct <= cfg.aiLowQuotaWarnPct);
        if (p.enabled) {
            ++activeCnt;
            if (item.lowAlert) anyLow = true;
        }
        nextAi.push_back(std::move(item));
    }

    // 2. 同步多账号 IMAP 邮箱未读数（仅查询已完成二次确认绑定的启用账号）
    std::vector<EmailAccountConfig> effectiveEmails = cfg.emailAccounts;
    if (effectiveEmails.empty() && cfg.emailEnabled && !cfg.emailAddress.empty() && !cfg.emailAuthCode.empty()) {
        EmailAccountConfig legacy;
        legacy.id = L"mail_1";
        legacy.address = cfg.emailAddress;
        legacy.imapHost = cfg.emailImapHost;
        legacy.imapPort = cfg.emailImapPort;
        legacy.authCode = cfg.emailAuthCode;
        legacy.enabled = cfg.emailEnabled;
        legacy.confirmed = true;
        effectiveEmails.push_back(std::move(legacy));
    }

    std::vector<EmailAccountStatus> accountStatuses;
    int boundCnt = 0;
    int enabledCnt = 0;
    int connectedCnt = 0;
    int totalUnseen = 0;
    std::wstring primaryAddr;
    std::wstring firstError;

    for (const auto& acc : effectiveEmails) {
        if (!acc.confirmed || acc.address.empty() || acc.authCode.empty()) continue;
        ++boundCnt;
        EmailAccountStatus st;
        st.id = acc.id.empty() ? acc.address : acc.id;
        st.address = acc.address;
        const bool accActive = cfg.emailEnabled && acc.enabled;
        st.enabled = accActive;
        if (!accActive) {
            st.statusText = !cfg.emailEnabled ? L"邮箱同步已关闭" : L"已暂停接收";
            accountStatuses.push_back(std::move(st));
            continue;
        }
        ++enabledCnt;
        if (primaryAddr.empty()) primaryAddr = acc.address;

        const std::wstring host = acc.imapHost.empty() ? InferImapHost(acc.address) : acc.imapHost;
        const int port = acc.imapPort > 0 ? acc.imapPort : 993;
        int unseen = 0;
        std::wstring err;
        if (QueryImapUnseenViaSchannel(host, port, acc.address, acc.authCode, unseen, err)) {
            st.connected = true;
            st.unread = unseen;
            ++connectedCnt;
            totalUnseen += unseen;
            wchar_t buf[96]{};
            swprintf_s(buf, unseen > 0 ? L"%d 封未读" : L"已连接 · 无未读", unseen);
            st.statusText = buf;
        } else {
            st.connected = false;
            st.statusText = err.empty() ? L"连接失败" : err;
            if (firstError.empty()) firstError = st.statusText;
        }
        accountStatuses.push_back(std::move(st));
    }

    std::wstring mailStatus = L"未绑定邮箱";
    const bool anyMailOk = (connectedCnt > 0);
    if (boundCnt == 0) {
        mailStatus = L"未绑定邮箱";
    } else if (!cfg.emailEnabled) {
        mailStatus = L"邮箱同步已关闭";
    } else if (enabledCnt == 0) {
        mailStatus = L"已绑定邮箱（当前均已暂停）";
    } else if (anyMailOk) {
        wchar_t buf[128]{};
        if (enabledCnt == 1) {
            swprintf_s(buf, totalUnseen > 0 ? L"收件箱 %d 封未读邮件" : L"已连接 · 暂无未读新邮件", totalUnseen);
        } else {
            swprintf_s(buf, L"已连 %d/%d 个邮箱 · 共 %d 封未读", connectedCnt, enabledCnt, totalUnseen);
        }
        mailStatus = buf;
    } else {
        mailStatus = firstError.empty() ? L"邮箱连接失败，请核对授权码" : firstError;
    }

    if (state->shuttingDown.load()) return;
    bool postWake = false;
    {
        std::lock_guard<std::mutex> lk(state->mutex);
        state->snap.aiItems = std::move(nextAi);
        state->snap.activeAiCount = activeCnt;
        state->snap.anyLowQuota = anyLow;

        for (const auto& it : state->snap.aiItems) {
            if (it.enabled && it.lowAlert && state->lowWarnedIds.insert(it.id).second) {
                wchar_t body[160]{};
                swprintf_s(body, L"%s 剩余 %s%.2f (%.0f%%)，请注意及时补充额度", it.name.c_str(),
                           it.unit.c_str(), it.remaining, it.remainingPct);
                state->alerts.push_back({IslandHubAlert::Kind::LowAiQuota, L"AI 额度不足提醒", body});
                postWake = true;
            } else if (!it.lowAlert) {
                state->lowWarnedIds.erase(it.id);
            }
        }

        state->snap.boundEmailCount = boundCnt;
        state->snap.emailEnabled = cfg.emailEnabled && (enabledCnt > 0);
        state->snap.emailAccount = primaryAddr;
        state->snap.emailConnected = anyMailOk;
        state->snap.emailStatusText = mailStatus;
        state->snap.emailAccounts = accountStatuses;
        state->snap.unreadEmails = totalUnseen;

        for (const auto& st : accountStatuses) {
            if (!st.enabled || !st.connected) continue;
            const std::wstring key = st.address;
            auto prevIt = state->lastNotifiedPerEmail.find(key);
            if (prevIt != state->lastNotifiedPerEmail.end() && st.unread > prevIt->second) {
                const int delta = st.unread - prevIt->second;
                wchar_t body[192]{};
                swprintf_s(body, L"%s 收到 %d 封新邮件（共 %d 封未读）", st.address.c_str(), delta,
                           st.unread);
                state->alerts.push_back({IslandHubAlert::Kind::NewEmail, L"新邮件到达", body});
                WriteIslandLiveEventJson(L"email", L"mail", L"邮箱", L"", L"新邮件到达", body, 0);
                postWake = true;
            }
            state->lastNotifiedPerEmail[key] = st.unread;
        }
        if (state->lastNotifiedUnreadMail > 0 && totalUnseen == 0 && anyMailOk) {
            state->alerts.push_back({IslandHubAlert::Kind::EmailReadCleared, L"", L""});
            NotifyIslandAppHandled(L"mail");
            postWake = true;
        }
        state->lastNotifiedUnreadMail = totalUnseen;
    }

    if ((postWake || true) && notifyHwnd && IsWindow(notifyHwnd) && notifyMsg != 0) {
        PostMessageW(notifyHwnd, notifyMsg, postWake ? 1 : 0, 0);
    }
}

void IslandHubService::WriteIslandLiveEventJson(const std::wstring& kind, const std::wstring& appKey,
                                                const std::wstring& appName, const std::wstring& exePath,
                                                const std::wstring& title, const std::wstring& body,
                                                uintptr_t targetHwnd) {
    try {
        std::lock_guard<std::mutex> ioLock(g_islandEventIoMutex);
        ScopedWinRtApartment winrtGuard(winrt::apartment_type::multi_threaded);
        const std::wstring dir = Str::RoamingDataDir();
        if (dir.empty()) return;
        const std::wstring finalPath = dir + L"\\island_live_event.json";
        const std::wstring tmpPath = finalPath + L".tmp." + std::to_wstring(GetCurrentThreadId());

        winrt::Windows::Data::Json::JsonObject obj;
        static std::atomic<uint64_t> s_seq{0};
        const uint64_t seq = (GetTickCount64() << 8) ^ (++s_seq & 0xFFULL);
        obj.SetNamedValue(L"seq", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(static_cast<double>(seq)));
        obj.SetNamedValue(L"kind", winrt::Windows::Data::Json::JsonValue::CreateStringValue(kind));
        obj.SetNamedValue(L"appKey", winrt::Windows::Data::Json::JsonValue::CreateStringValue(appKey));
        obj.SetNamedValue(L"appName", winrt::Windows::Data::Json::JsonValue::CreateStringValue(appName));
        obj.SetNamedValue(L"exePath", winrt::Windows::Data::Json::JsonValue::CreateStringValue(exePath));
        obj.SetNamedValue(L"title", winrt::Windows::Data::Json::JsonValue::CreateStringValue(title));
        obj.SetNamedValue(L"body", winrt::Windows::Data::Json::JsonValue::CreateStringValue(body));
        obj.SetNamedValue(L"hwnd", winrt::Windows::Data::Json::JsonValue::CreateNumberValue(static_cast<double>(targetHwnd)));

        const std::string utf8 = Str::ToUtf8(std::wstring(obj.Stringify()));
        bool wroteOk = false;
        {
            std::ofstream ofs(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
            if (ofs.is_open()) {
                ofs.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
                ofs.flush();
                wroteOk = ofs.good();
            }
        }
        if (wroteOk) {
            if (!MoveFileExW(tmpPath.c_str(), finalPath.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                MoveFileExW(tmpPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        } else {
            DeleteFileW(tmpPath.c_str());
        }

        if (HWND hIsland = FindWindowW(L"MacDockStandaloneIslandWindow", nullptr)) {
            PostMessageW(hIsland, WM_APP + 105, 0, 0);
        }
    } catch (...) {
    }
}

void IslandHubService::NotifyIslandAppHandled(const std::wstring& appKey) {
    try {
        std::lock_guard<std::mutex> ioLock(g_islandEventIoMutex);
        const std::wstring dir = Str::RoamingDataDir();
        if (!dir.empty()) {
            const std::wstring clearPath = dir + L"\\island_clear_event.txt";
            const std::wstring tmpPath = clearPath + L".tmp." + std::to_wstring(GetCurrentThreadId());
            const std::string utf8 = Str::ToUtf8(appKey);
            bool wroteOk = false;
            {
                std::ofstream ofs(std::filesystem::path(tmpPath), std::ios::binary | std::ios::trunc);
                if (ofs.is_open()) {
                    ofs.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
                    ofs.flush();
                    wroteOk = ofs.good();
                }
            }
            if (wroteOk) {
                if (!MoveFileExW(tmpPath.c_str(), clearPath.c_str(),
                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    MoveFileExW(tmpPath.c_str(), clearPath.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
            } else {
                DeleteFileW(tmpPath.c_str());
            }
        }
        if (HWND hIsland = FindWindowW(L"MacDockStandaloneIslandWindow", nullptr)) {
            PostMessageW(hIsland, WM_APP + 106, 0, 0);
        }
    } catch (...) {
    }
}

void IslandHubService::PollWeChatLightweight() {
    const ULONGLONG now = GetTickCount64();
    if (now - m_lastAutoSyncMs > 45000) {  // 每 45 秒自动静默同步一次绑定 IMAP 邮箱与 AI 额度，确保新邮件及时提醒
        RequestSyncNow();
    }

    bool enableWc = true;
    HWND notifyHwnd = nullptr;
    UINT notifyMsg = 0;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        enableWc = m_state->cfg.islandWeChatAlert;
        notifyHwnd = m_state->notifyHwnd;
        notifyMsg = m_state->notifyMsg;
    }
    if (!enableWc) return;
    if (TrayBridge::IsWithinUserTrayClickSuppressionWindow()) return;

    struct WcCtx {
        HWND fg = nullptr;
        DWORD fgPid = 0;
        bool running = false;
        bool fgIsWeChat = false;
        bool popupVisible = false;
        int badge = 0;
        size_t qtUnreadHoverCount = 0;
        uint64_t hoverSig = 0;
        std::wstring exePath;
    } ctx;
    ctx.fg = GetForegroundWindow();
    if (ctx.fg) GetWindowThreadProcessId(ctx.fg, &ctx.fgPid);

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<WcCtx*>(lp);
            wchar_t cls[96]{};
            if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls))) return TRUE;

            const bool isWcMain = (wcscmp(cls, L"WeChatMainWndForPC") == 0) ||
                                  (wcscmp(cls, L"ChatWnd") == 0) ||
                                  (wcscmp(cls, L"mmui::MainWindow") == 0);
            const bool isWcToast = (wcscmp(cls, L"ToastWnd") == 0) ||
                                   (wcscmp(cls, L"WeChatNotifyWndForPC") == 0);
            const bool isQtOrMmuiCandidate =
                (wcsncmp(cls, L"Qt", 2) == 0 || wcsncmp(cls, L"mmui::", 6) == 0) &&
                wcsstr(cls, L"QWindowPopupSaveBits") == nullptr &&
                wcsstr(cls, L"Shadow") == nullptr;
            wchar_t title[128]{};
            InternalGetWindowText(hwnd, title, ARRAYSIZE(title));

            if (wcsstr(cls, L"Tray") != nullptr || wcsstr(title, L"TrayIcon") != nullptr ||
                wcsstr(title, L"MessageWindow") != nullptr) {
                return TRUE;
            }
            if (!isWcToast && !isQtOrMmuiCandidate &&
                (wcsstr(cls, L"Popup") != nullptr || wcsstr(cls, L"Tool") != nullptr)) {
                return TRUE;
            }

            const bool titleIsWc = (wcsncmp(title, L"微信", 2) == 0 || _wcsnicmp(title, L"WeChat", 6) == 0 ||
                                    _wcsnicmp(title, L"Weixin", 6) == 0);

            if (isWcMain || titleIsWc) {
                c->running = true;
                DWORD wPid = 0;
                GetWindowThreadProcessId(hwnd, &wPid);
                if (wPid != 0 && wPid == c->fgPid) c->fgIsWeChat = true;
                if (hwnd != c->fg) {
                    c->badge = std::max(c->badge, ParseWeChatTitleUnread(title));
                }
            }
            if (isWcToast && IsWindowVisible(hwnd)) {
                c->running = true;
                c->popupVisible = true;
            }
            // 微信 4.x (Weixin.exe) Qt6 窗口识别：仅用于确认微信存活、前台归属与手机端已读清零计数，
            // 严禁将隐藏的 mmui::UnreadMessageHoverWindow 尺寸变化作为新消息提醒源（消息免打扰群聊同样会静默改该隐藏窗尺寸！）
            if ((wcsncmp(cls, L"Qt", 2) == 0 || wcsncmp(cls, L"mmui::", 6) == 0) && !titleIsWc &&
                wcscmp(title, L"QTrayIconMessageWindow") != 0) {
                DWORD pid = 0;
                GetWindowThreadProcessId(hwnd, &pid);
                if (pid != 0) {
                    RECT rc{};
                    const bool gotRect = GetWindowRect(hwnd, &rc) != FALSE;
                    const int w = gotRect ? (rc.right - rc.left) : 0;
                    const int h = gotRect ? (rc.bottom - rc.top) : 0;
                    const bool isHoverSize = gotRect && w >= 120 && w <= 860 && h >= 44 && h <= 1100;
                    if (isHoverSize || (pid == c->fgPid && !c->fgIsWeChat)) {
                        if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                            wchar_t exeBuf[MAX_PATH]{};
                            DWORD sz = ARRAYSIZE(exeBuf);
                            if (QueryFullProcessImageNameW(hp, 0, exeBuf, &sz)) {
                                const bool isWeChatExe =
                                    wcsstr(exeBuf, L"Weixin.exe") != nullptr ||
                                    wcsstr(exeBuf, L"weixin.exe") != nullptr ||
                                    wcsstr(exeBuf, L"WeChat.exe") != nullptr ||
                                    wcsstr(exeBuf, L"wechat.exe") != nullptr;
                                if (isWeChatExe) {
                                    c->running = true;
                                    if (c->exePath.empty()) c->exePath = exeBuf;
                                    if (pid == c->fgPid) {
                                        c->fgIsWeChat = true;
                                    } else if (isHoverSize && !IsWindowVisible(hwnd)) {
                                        ++c->qtUnreadHoverCount;
                                    }
                                }
                            }
                            CloseHandle(hp);
                        }
                    }
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    // 读取 Win11 NotifyIconSettings 中微信托盘快照哈希（优先直读已缓存子键，O(1) 零遍历开销）
    uint64_t curTraySnapHash = 0;
    if (ctx.running) {
        std::wstring cachedSubKey;
        {
            std::lock_guard<std::mutex> lk(m_state->mutex);
            cachedSubKey = m_state->cachedWeChatTraySubKey;
        }
        auto hashSnapFromSubKey = [](HKEY root, const wchar_t* subKeyName, bool verifyExe,
                                     uint64_t& outHash) -> bool {
            HKEY sub = nullptr;
            if (RegOpenKeyExW(root, subKeyName, 0, KEY_READ, &sub) != ERROR_SUCCESS) return false;
            bool matched = !verifyExe;
            if (verifyExe) {
                wchar_t exeBuf[MAX_PATH * 2]{};
                DWORD exeType = 0;
                DWORD cbExe = sizeof(exeBuf) - sizeof(wchar_t);
                if (RegQueryValueExW(sub, L"ExecutablePath", nullptr, &exeType,
                                     reinterpret_cast<BYTE*>(exeBuf), &cbExe) == ERROR_SUCCESS &&
                    (exeType == REG_SZ || exeType == REG_EXPAND_SZ)) {
                    const size_t chars = std::min<size_t>(cbExe / sizeof(wchar_t), ARRAYSIZE(exeBuf) - 1);
                    exeBuf[chars] = L'\0';
                    matched = (wcsstr(exeBuf, L"Weixin.exe") != nullptr ||
                               wcsstr(exeBuf, L"weixin.exe") != nullptr ||
                               wcsstr(exeBuf, L"WeChat.exe") != nullptr ||
                               wcsstr(exeBuf, L"wechat.exe") != nullptr);
                }
            }
            bool gotSnap = false;
            if (matched) {
                DWORD cbSnap = 0;
                if (RegQueryValueExW(sub, L"IconSnapshot", nullptr, nullptr, nullptr, &cbSnap) == ERROR_SUCCESS &&
                    cbSnap >= 24 && cbSnap <= 256 * 1024) {
                    std::vector<uint8_t> buf(cbSnap);
                    if (RegQueryValueExW(sub, L"IconSnapshot", nullptr, nullptr, buf.data(), &cbSnap) ==
                        ERROR_SUCCESS) {
                        buf.resize(cbSnap);
                        uint64_t h = 14695981039346656037ULL;
                        for (uint8_t b : buf) {
                            h ^= b;
                            h *= 1099511628211ULL;
                        }
                        outHash ^= h;
                        gotSnap = true;
                    }
                }
            }
            RegCloseKey(sub);
            return matched && gotSnap;
        };

        HKEY hNotify = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &hNotify) ==
            ERROR_SUCCESS) {
            if (cachedSubKey.empty() || !hashSnapFromSubKey(hNotify, cachedSubKey.c_str(), false, curTraySnapHash)) {
                cachedSubKey.clear();
                wchar_t subName[128]{};
                for (DWORD idx = 0; idx < 512; ++idx) {
                    DWORD subLen = ARRAYSIZE(subName);
                    const LONG enumRes =
                        RegEnumKeyExW(hNotify, idx, subName, &subLen, nullptr, nullptr, nullptr, nullptr);
                    if (enumRes == ERROR_NO_MORE_ITEMS) break;
                    if (enumRes != ERROR_SUCCESS) continue;
                    if (hashSnapFromSubKey(hNotify, subName, true, curTraySnapHash) && cachedSubKey.empty()) {
                        cachedSubKey = subName;
                    }
                }
                if (!cachedSubKey.empty()) {
                    std::lock_guard<std::mutex> lk(m_state->mutex);
                    m_state->cachedWeChatTraySubKey = cachedSubKey;
                }
            }
            RegCloseKey(hNotify);
        }
    }

    bool triggerAlert = false;
    std::wstring pushBody;
    {
        std::lock_guard<std::mutex> lk(m_state->mutex);
        const int prevBadge = m_state->lastWeChatBadge;
        const int prevUnreadHint = m_state->snap.wechatUnreadHint;
        m_state->wechatBaselineReady = true;

        bool trayFlashing = false;
        if (!ctx.running) {
            m_state->wechatFlashDetector.Reset();
        } else if (ctx.fgIsWeChat) {
            m_state->wechatFlashDetector.SyncForegroundBaseline(curTraySnapHash);
        } else {
            trayFlashing = m_state->wechatFlashDetector.ObserveBackgroundHash(curTraySnapHash, now);
        }
        m_state->lastWeChatBadge = ctx.fgIsWeChat ? 0 : ctx.badge;

        m_state->snap.wechatRunning = ctx.running;
        m_state->snap.wechatUnreadHint =
            ctx.fgIsWeChat ? 0 : std::max(ctx.badge, (ctx.qtUnreadHoverCount > 0) ? 1 : 0);

        wechat_alert_logic::WeChatSignalInputs sigIn{};
        sigIn.fgIsWeChat = ctx.fgIsWeChat;
        sigIn.prevTitleBadge = prevBadge;
        sigIn.curTitleBadge = ctx.badge;
        sigIn.visibleToastPopup = ctx.popupVisible;
        sigIn.trayIconFlashing = trayFlashing;
        sigIn.nowMs = now;
        sigIn.lastNotifyMs = m_state->lastWeChatNotifyMs;

        if (wechat_alert_logic::ShouldTriggerWeChatAlert(sigIn)) {
            m_state->lastWeChatNotifyMs = now;
            wchar_t body[96]{};
            if (ctx.badge > 0) {
                swprintf_s(body, L"您有 %d 条未读微信消息，点击立即查看", ctx.badge);
            } else {
                wcscpy_s(body, L"收到新的微信消息，点击立即打开回复");
            }
            pushBody = body;
            m_state->alerts.push_back({IslandHubAlert::Kind::WeChatMessage, L"微信新消息", body});
            triggerAlert = true;
        } else if ((prevBadge > 0 || prevUnreadHint > 0) &&
                   m_state->snap.wechatUnreadHint == 0 && !ctx.popupVisible) {
            m_state->alerts.push_back({IslandHubAlert::Kind::WeChatReadCleared, L"", L""});
            NotifyIslandAppHandled(L"wechat");
            triggerAlert = true;
        }
    }

    if (!pushBody.empty()) {
        WriteIslandLiveEventJson(L"im", L"wechat", L"微信", ctx.exePath, L"微信新消息", pushBody, 0);
    }
    if (triggerAlert && notifyHwnd && IsWindow(notifyHwnd) && notifyMsg != 0) {
        PostMessageW(notifyHwnd, notifyMsg, 2, 0);
    }
}

IslandHubSnapshot IslandHubService::Snapshot() const {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    return m_state->snap;
}

bool IslandHubService::PopPendingAlert(IslandHubAlert& outAlert) {
    std::lock_guard<std::mutex> lk(m_state->mutex);
    if (m_state->alerts.empty()) return false;
    outAlert = std::move(m_state->alerts.front());
    m_state->alerts.erase(m_state->alerts.begin());
    return true;
}
