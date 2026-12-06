#include "pch.h"

#include <shellapi.h>
#include <taskschd.h>

#include <atomic>
#include <filesystem>

#include "core/Log.h"
#include "core/StringUtil.h"
#include "shell/AutoStart.h"

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupApprovedKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kValueName[] = L"MacDock";
constexpr wchar_t kTaskName[] = L"MacDockAutoStart";

struct BstrGuard {
    BSTR p = nullptr;
    explicit BstrGuard(const wchar_t* s) : p(s ? SysAllocString(s) : nullptr) {}
    ~BstrGuard() {
        if (p) SysFreeString(p);
    }
    BstrGuard(const BstrGuard&) = delete;
    BstrGuard& operator=(const BstrGuard&) = delete;
};

std::wstring NormalizeExePath(const std::wstring& raw) {
    if (raw.empty()) return {};
    std::wstring s = raw;
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') {
        s = s.substr(1, s.size() - 2);
    }
    std::error_code ec;
    return std::filesystem::path(s).lexically_normal().wstring();
}

std::wstring CurrentExePath() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    if (len == 0 || len >= ARRAYSIZE(buf)) return {};
    return NormalizeExePath(std::wstring(buf, len));
}

std::wstring CurrentExeQuoted() {
    const std::wstring exe = CurrentExePath();
    return exe.empty() ? std::wstring{} : (L"\"" + exe + L"\"");
}

void RemoveLegacyRunValue() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS && key) {
        RegDeleteValueW(key, kValueName);
        RegCloseKey(key);
    }
}

void ClearStartupApprovedDisableFlag() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupApprovedKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS && key) {
        RegDeleteValueW(key, kValueName);
        RegCloseKey(key);
    }
}

// Windows 10/11 任务管理器禁用 Startup Run 项时，会在 StartupApproved\Run 写入 12 字节且首字节为奇数（如 0x03/0x05）
bool IsRunValueApprovedEnabled() {
    BYTE data[32]{};
    DWORD bytes = sizeof(data);
    DWORD type = 0;
    const LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kValueName, RRF_RT_REG_BINARY, &type,
                                    data, &bytes);
    if (st != ERROR_SUCCESS || bytes == 0) return true;  // 无覆盖记录即默认允许
    return (data[0] & 1u) == 0u;
}

bool HasScheduledTask() {
    const std::wstring curExe = CurrentExePath();
    if (curExe.empty()) return false;

    winrt::com_ptr<ITaskService> svc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(svc.put()))) ||
        !svc) {
        return false;
    }
    VARIANT empty{};
    VariantInit(&empty);
    if (FAILED(svc->Connect(empty, empty, empty, empty))) return false;

    winrt::com_ptr<ITaskFolder> root;
    BstrGuard rootPath(L"\\");
    if (FAILED(svc->GetFolder(rootPath.p, root.put())) || !root) return false;

    winrt::com_ptr<IRegisteredTask> regTask;
    BstrGuard name(kTaskName);
    if (FAILED(root->GetTask(name.p, regTask.put())) || !regTask) return false;

    VARIANT_BOOL enabled = VARIANT_TRUE;
    regTask->get_Enabled(&enabled);
    if (enabled == VARIANT_FALSE) return false;

    winrt::com_ptr<ITaskDefinition> def;
    if (FAILED(regTask->get_Definition(def.put())) || !def) return false;
    winrt::com_ptr<IActionCollection> actions;
    if (FAILED(def->get_Actions(actions.put())) || !actions) return false;

    LONG count = 0;
    if (FAILED(actions->get_Count(&count)) || count <= 0) return false;
    for (LONG i = 1; i <= count; ++i) {
        winrt::com_ptr<IAction> action;
        if (FAILED(actions->get_Item(i, action.put())) || !action) continue;
        if (auto exec = action.try_as<IExecAction>()) {
            BSTR rawPath = nullptr;
            if (SUCCEEDED(exec->get_Path(&rawPath)) && rawPath) {
                std::wstring taskPath = NormalizeExePath(std::wstring(rawPath, SysStringLen(rawPath)));
                SysFreeString(rawPath);
                if (_wcsicmp(taskPath.c_str(), curExe.c_str()) == 0) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool UpsertScheduledTask(const std::wstring& rawExePath, bool highestRunLevel) {
    const std::wstring exePath = NormalizeExePath(rawExePath);
    if (exePath.empty()) return false;

    winrt::com_ptr<ITaskService> svc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(svc.put()))) ||
        !svc) {
        return false;
    }
    VARIANT empty{};
    VariantInit(&empty);
    if (FAILED(svc->Connect(empty, empty, empty, empty))) return false;

    winrt::com_ptr<ITaskFolder> root;
    BstrGuard rootPath(L"\\");
    if (FAILED(svc->GetFolder(rootPath.p, root.put())) || !root) return false;

    winrt::com_ptr<ITaskDefinition> task;
    if (FAILED(svc->NewTask(0, task.put())) || !task) return false;

    if (winrt::com_ptr<IRegistrationInfo> regInfo; SUCCEEDED(task->get_RegistrationInfo(regInfo.put())) && regInfo) {
        BstrGuard author(L"爱运动的Cc");
        BstrGuard desc(L"MacDock 登录零延迟自启动任务");
        regInfo->put_Author(author.p);
        regInfo->put_Description(desc.p);
    }

    if (winrt::com_ptr<IPrincipal> principal; SUCCEEDED(task->get_Principal(principal.put())) && principal) {
        principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        principal->put_RunLevel(highestRunLevel ? TASK_RUNLEVEL_HIGHEST : TASK_RUNLEVEL_LUA);
    }

    if (winrt::com_ptr<ITaskSettings> settings; SUCCEEDED(task->get_Settings(settings.put())) && settings) {
        settings->put_StartWhenAvailable(VARIANT_TRUE);
        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
        settings->put_AllowDemandStart(VARIANT_TRUE);
        settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
        settings->put_Priority(4);
        BstrGuard zeroLimit(L"PT0S");
        settings->put_ExecutionTimeLimit(zeroLimit.p);
    }

    winrt::com_ptr<ITriggerCollection> triggers;
    if (FAILED(task->get_Triggers(triggers.put())) || !triggers) return false;
    winrt::com_ptr<ITrigger> trigger;
    if (FAILED(triggers->Create(TASK_TRIGGER_LOGON, trigger.put())) || !trigger) return false;
    if (auto logon = trigger.try_as<ILogonTrigger>()) {
        BstrGuard zeroDelay(L"PT0S");
        logon->put_Delay(zeroDelay.p);
        logon->put_Enabled(VARIANT_TRUE);
        // 必须指定当前用户名，否则标准非管理员用户注册 TASK_RUNLEVEL_LUA 也会因全用户登录触发器报 E_ACCESSDENIED
        wchar_t userBuf[256]{};
        DWORD uLen = ARRAYSIZE(userBuf);
        if (GetUserNameW(userBuf, &uLen) && uLen > 1) {
            BstrGuard userId(userBuf);
            logon->put_UserId(userId.p);
        }
    }

    winrt::com_ptr<IActionCollection> actions;
    if (FAILED(task->get_Actions(actions.put())) || !actions) return false;
    winrt::com_ptr<IAction> action;
    if (FAILED(actions->Create(TASK_ACTION_EXEC, action.put())) || !action) return false;
    auto exec = action.try_as<IExecAction>();
    if (!exec) return false;

    const std::wstring workDir = Str::ParentDirectory(exePath);
    BstrGuard exeBstr(exePath.c_str());
    BstrGuard dirBstr(workDir.c_str());
    exec->put_Path(exeBstr.p);
    if (!workDir.empty()) exec->put_WorkingDirectory(dirBstr.p);

    BstrGuard taskNameBstr(kTaskName);
    VARIANT sddlEmpty{};
    VariantInit(&sddlEmpty);
    winrt::com_ptr<IRegisteredTask> regTask;
    const HRESULT hr = root->RegisterTaskDefinition(
        taskNameBstr.p, task.get(), TASK_CREATE_OR_UPDATE, empty, empty,
        TASK_LOGON_INTERACTIVE_TOKEN, sddlEmpty, regTask.put());
    return SUCCEEDED(hr);
}

bool DeleteScheduledTask() {
    winrt::com_ptr<ITaskService> svc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(svc.put()))) ||
        !svc) {
        return false;
    }
    VARIANT empty{};
    VariantInit(&empty);
    if (FAILED(svc->Connect(empty, empty, empty, empty))) return false;

    winrt::com_ptr<ITaskFolder> root;
    BstrGuard rootPath(L"\\");
    if (FAILED(svc->GetFolder(rootPath.p, root.put())) || !root) return false;

    BstrGuard name(kTaskName);
    const HRESULT hr = root->DeleteTask(name.p, 0);
    if (SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
        return true;
    }

    // 普通权限进程关闭安装器创建的高权限计划任务时可能返回 E_ACCESSDENIED，触发一次性 UAC 删除兜底
    if (hr == E_ACCESSDENIED) {
        wchar_t sysDir[MAX_PATH]{};
        GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
        const std::wstring schtasksExe = std::wstring(sysDir) + L"\\schtasks.exe";
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = schtasksExe.c_str();
        sei.lpParameters = L"/Delete /TN \"\\MacDockAutoStart\" /F";
        sei.nShow = SW_HIDE;
        if (ShellExecuteExW(&sei) && sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 8000);
            CloseHandle(sei.hProcess);
        }
        return !HasScheduledTask();
    }
    return false;
}

}  // namespace

static std::atomic<int> g_autoStartCache{-1};

bool AutoStart::IsEnabled(bool forceRefresh) {
    if (!forceRefresh) {
        const int cached = g_autoStartCache.load(std::memory_order_acquire);
        if (cached >= 0) return cached != 0;
    }

    bool enabled = false;
    if (HasScheduledTask()) {
        enabled = true;
    } else {
        wchar_t val[MAX_PATH * 2]{};
        DWORD bytes = sizeof(val);
        const LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, nullptr,
                                        val, &bytes);
        enabled = (st == ERROR_SUCCESS && val[0] != L'\0' && IsRunValueApprovedEnabled());
    }
    g_autoStartCache.store(enabled ? 1 : 0, std::memory_order_release);
    return enabled;
}

bool AutoStart::SetEnabled(bool enable) {
    if (enable) {
        const std::wstring exePath = CurrentExePath();
        if (exePath.empty()) return false;

        // 优先注册零延迟计划任务 \MacDockAutoStart（高权限优先，标准用户回退当前用户 LUA），并清理旧 Run 键值防重复双启
        if (UpsertScheduledTask(exePath, true) || UpsertScheduledTask(exePath, false)) {
            RemoveLegacyRunValue();
            ClearStartupApprovedDisableFlag();
            g_autoStartCache.store(1, std::memory_order_release);
            LOG(L"AutoStart: registered Scheduled Task \\MacDockAutoStart -> %s", exePath.c_str());
            return true;
        }

        // 受限策略兜底：写 HKCU\...\Run 并清除旧禁用标记
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                            nullptr) != ERROR_SUCCESS ||
            !key) {
            LOG(L"AutoStart: failed to open Run key");
            return false;
        }
        const std::wstring cmd = CurrentExeQuoted();
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        const bool ok = RegSetValueExW(key, kValueName, 0, REG_SZ,
                                       reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) == ERROR_SUCCESS;
        RegCloseKey(key);
        if (ok) {
            ClearStartupApprovedDisableFlag();
            g_autoStartCache.store(1, std::memory_order_release);
        }
        return ok;
    }

    const bool taskOk = DeleteScheduledTask();
    RemoveLegacyRunValue();
    g_autoStartCache.store(taskOk ? 0 : -1, std::memory_order_release);
    return taskOk;
}
