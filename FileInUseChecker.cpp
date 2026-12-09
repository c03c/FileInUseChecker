#define UNICODE
#define _UNICODE
#include <windows.h>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <psapi.h>
#include <restartmanager.h>
#include <tchar.h>
#pragma comment(lib, "Rstrtmgr.lib")

struct ProcessInfo {
    DWORD processId;
    std::wstring processName;
    std::wstring processPath;
};

std::wstring GetProcessNameFromPath(const std::wstring& path) {
    size_t pos = path.find_last_of(L'\\');
    return (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
}

// 将设备路径转换为 DOS 路径
std::wstring GetDosPathFromNtPath(const std::wstring& ntPath) {
    WCHAR drives[MAX_PATH] = { 0 };
    if (GetLogicalDriveStringsW(MAX_PATH, drives) == 0) {
        return ntPath;
    }

    for (WCHAR* drive = drives; *drive; drive += 4) {
        WCHAR devicePath[MAX_PATH] = { 0 };
        // 不要改写 drives 缓冲区：原实现会把 ':' 后的 NUL 改成 '\' 再恢复，
        // 一旦 QueryDosDeviceW 失败就 continue，缓冲区被破坏，
        // 后续盘符会拼出错误的前缀（如 "C:\D:\..."），甚至越界读取。
        if (QueryDosDeviceW(std::wstring(drive, 2).c_str(), devicePath, MAX_PATH) == 0) {
            continue;
        }

        size_t devicePathLen = wcslen(devicePath);
        if (_wcsnicmp(ntPath.c_str(), devicePath, devicePathLen) == 0) {
            return drive + std::wstring(ntPath.c_str() + devicePathLen);
        }
    }
    return ntPath;
}

// 获取进程完整路径：优先使用 QueryFullProcessImageNameW（直接返回 DOS 路径）。
// 它只需 PROCESS_QUERY_LIMITED_INFORMATION，对受保护进程兼容性更好；
// 失败时回退到 GetProcessImageFileNameW（返回 NT 设备路径，需转换）。
std::wstring GetProcessImagePath(HANDLE hProcess) {
    WCHAR path[MAX_PATH * 2] = { 0 };
    DWORD size = MAX_PATH * 2;
    if (QueryFullProcessImageNameW(hProcess, 0, path, &size) != 0) {
        return path;
    }

    WCHAR ntPath[MAX_PATH] = { 0 };
    if (GetProcessImageFileNameW(hProcess, ntPath, MAX_PATH) > 0) {
        return GetDosPathFromNtPath(ntPath);
    }
    return L"";
}

std::wstring GetFullPathAndRemoveQuotes(const std::wstring& path) {
    std::wstring result = path;
    if (!result.empty() && result.front() == L'"' && result.back() == L'"') {
        result = result.substr(1, result.length() - 2);
    }
    
    WCHAR fullPath[MAX_PATH];
    if (GetFullPathNameW(result.c_str(), MAX_PATH, fullPath, NULL) != 0) {
        return fullPath;
    }
    return result;
}

std::wstring FormatProcessInfo(const ProcessInfo& process) {
    return L"进程名称: " + process.processName + L"\n"
           L"进程ID: " + std::to_wstring(process.processId) + L"\n"
           L"完整路径: " + process.processPath + L"\n\n";
}

class ScopedHandle {
public:
    ScopedHandle(HANDLE h = NULL) : handle(h) {}
    ~ScopedHandle() { if (handle) CloseHandle(handle); }
    operator HANDLE() const { return handle; }
    HANDLE* operator&() { return &handle; }
    bool isValid() const { return handle != NULL && handle != INVALID_HANDLE_VALUE; }
private:
    HANDLE handle;
    // 禁止复制
    ScopedHandle(const ScopedHandle&);
    ScopedHandle& operator=(const ScopedHandle&);
};

class RestartManagerSession {
public:
    RestartManagerSession() : sessionHandle(0) {
        RmStartSession(&sessionHandle, 0, sessionKey);
    }
    ~RestartManagerSession() {
        if (sessionHandle) RmEndSession(sessionHandle);
    }
    operator DWORD() const { return sessionHandle; }
    bool isValid() const { return sessionHandle != 0; }
private:
    DWORD sessionHandle;
    WCHAR sessionKey[CCH_RM_SESSION_KEY + 1];
};

// 提取提升权限的函数
bool ElevatePrivilege(const std::wstring& privilegeName) {
    ScopedHandle hToken;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return false;
    }

    LUID luid;
    if (!LookupPrivilegeValue(NULL, privilegeName.c_str(), &luid)) {
        return false;
    }

    TOKEN_PRIVILEGES tp;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    return AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(TOKEN_PRIVILEGES), NULL, NULL) != 0;
}

std::vector<ProcessInfo> GetProcessesUsingFile(const std::wstring& filePath, std::wstring& diagnostic) {
    std::vector<ProcessInfo> processes;
    std::wstring fullPath = GetFullPathAndRemoveQuotes(filePath);

    // 检查路径是否存在
    DWORD attrs = GetFileAttributesW(fullPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        diagnostic = L"找不到指定路径：" + fullPath +
                     L"\n请确认拖放的是文件或文件夹本身，而不是快捷方式。";
        return processes;
    }

    // 提升权限
    ElevatePrivilege(SE_DEBUG_NAME);
    ElevatePrivilege(SE_BACKUP_NAME);

    DWORD sessionHandle;
    WCHAR sessionKey[CCH_RM_SESSION_KEY + 1] = { 0 };
    DWORD error = RmStartSession(&sessionHandle, 0, sessionKey);
    if (error != ERROR_SUCCESS) {
        diagnostic = L"启动 Restart Manager 会话失败，错误码：" + std::to_wstring(error);
        return processes;
    }

    // 如果是目录，扫描其中的所有文件
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        WIN32_FIND_DATAW findData;
        std::wstring searchPath = fullPath + L"\\*";
        HANDLE hFind = FindFirstFileW(searchPath.c_str(), &findData);

        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(findData.cFileName, L".") != 0 && wcscmp(findData.cFileName, L"..") != 0) {
                    std::wstring subFilePath = fullPath + L"\\" + findData.cFileName;
                    std::wstring subDiagnostic;
                    auto fileProcesses = GetProcessesUsingFile(subFilePath, subDiagnostic);
                    for (const auto& proc : fileProcesses) {
                        if (std::find_if(processes.begin(), processes.end(),
                            [&](const ProcessInfo& p) { return p.processId == proc.processId; }) == processes.end()) {
                            processes.push_back(proc);
                        }
                    }
                }
            } while (FindNextFileW(hFind, &findData));
            FindClose(hFind);
        }
        RmEndSession(sessionHandle);
        return processes;
    }

    PCWSTR files[] = { fullPath.c_str() };
    error = RmRegisterResources(sessionHandle, 1, files, 0, NULL, 0, NULL);

    if (error == ERROR_SUCCESS) {
        UINT processInfoNeeded = 0;
        UINT processInfoCount = 16;
        std::vector<RM_PROCESS_INFO> processInfo(processInfoCount);
        DWORD reason;

        error = RmGetList(sessionHandle, &processInfoNeeded, &processInfoCount, processInfo.data(), &reason);
        if (error == ERROR_MORE_DATA) {
            processInfo.resize(processInfoNeeded);
            processInfoCount = processInfoNeeded;
            error = RmGetList(sessionHandle, &processInfoNeeded, &processInfoCount, processInfo.data(), &reason);
        }

        if (error == ERROR_SUCCESS) {
            for (UINT i = 0; i < processInfoCount; i++) {
                HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                           FALSE, processInfo[i].Process.dwProcessId);
                if (hProcess) {
                    std::wstring processPath = GetProcessImagePath(hProcess);
                    CloseHandle(hProcess);
                    if (!processPath.empty()) {
                        ProcessInfo pi;
                        pi.processId = processInfo[i].Process.dwProcessId;
                        pi.processPath = processPath;
                        pi.processName = GetProcessNameFromPath(processPath);
                        processes.push_back(pi);
                    }
                }
            }
            if (processInfoCount > 0 && processes.empty()) {
                diagnostic = L"检测到 " + std::to_wstring(processInfoCount) +
                             L" 个占用进程，但无法读取其路径（权限不足）。请右键选择“以管理员身份运行”。";
            }
        } else {
            diagnostic = L"获取占用进程列表失败，错误码：" + std::to_wstring(error);
        }
    } else {
        diagnostic = L"注册待检查资源失败，错误码：" + std::to_wstring(error);
    }

    RmEndSession(sessionHandle);
    return processes;
}

struct TerminateSummary {
    int succeeded = 0;
    int failed = 0;
    std::wstring detail;
};

// 结束列表中全部进程，不做任何过滤
TerminateSummary TerminateProcesses(const std::vector<ProcessInfo>& processes) {
    TerminateSummary summary;
    for (const auto& p : processes) {
        std::wstring tag = p.processName + L" (PID " + std::to_wstring(p.processId) + L")";
        HANDLE hProcess = OpenProcess(PROCESS_TERMINATE, FALSE, p.processId);
        if (!hProcess) {
            summary.failed++;
            summary.detail += L"失败: " + tag + L" [无法打开, 错误 " +
                              std::to_wstring(GetLastError()) + L"]\n";
            continue;
        }
        BOOL ok = TerminateProcess(hProcess, 1);
        DWORD err = GetLastError();
        CloseHandle(hProcess);
        if (ok) {
            summary.succeeded++;
            summary.detail += L"已结束: " + tag + L"\n";
        } else {
            summary.failed++;
            summary.detail += L"失败: " + tag + L" [错误 " + std::to_wstring(err) + L"]\n";
        }
    }
    return summary;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == NULL) {
        MessageBox(NULL, L"参数错误", L"错误", MB_OK | MB_ICONERROR);
        return 1;
    }

    if (argc <= 1) {
        MessageBox(NULL, L"请通过右键菜单选择文件或拖动文件到程序图标上使用此程序", L"提示", MB_OK | MB_ICONINFORMATION);
        LocalFree(argv);
        return 1;
    }

    std::wstring filePath = argv[1];
    LocalFree(argv);

    std::wstring diagnostic;
    auto processes = GetProcessesUsingFile(filePath, diagnostic);

    if (!processes.empty()) {
        std::wstring message = L"以下进程正在使用此文件：\n\n";
        for (const auto& process : processes) {
            message += FormatProcessInfo(process);
        }
        message += L"是否结束这些进程？\n\n"
                   L"默认选中“否”；选择“是”将强制结束以上全部进程。";

        // MB_DEFBUTTON2：默认焦点在“否”，避免误按回车导致强制结束进程
        int answer = MessageBox(NULL, message.c_str(), L"文件使用情况",
                                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (answer == IDYES) {
            auto summary = TerminateProcesses(processes);
            std::wstring result = L"操作结果：成功 " + std::to_wstring(summary.succeeded) +
                                  L" 个，失败 " + std::to_wstring(summary.failed) + L" 个\n\n" +
                                  summary.detail;

            std::wstring recheckDiagnostic;
            auto remaining = GetProcessesUsingFile(filePath, recheckDiagnostic);
            if (remaining.empty()) {
                result += L"\n复查：该文件当前已无占用。";
            } else {
                result += L"\n复查：仍有 " + std::to_wstring(remaining.size()) + L" 个进程占用该文件。";
            }
            MessageBox(NULL, result.c_str(), L"结束进程结果", MB_OK | MB_ICONINFORMATION);
        }
    } else if (!diagnostic.empty()) {
        std::wstring message = L"检测未能完成：\n" + diagnostic;
        MessageBox(NULL, message.c_str(), L"文件使用情况", MB_OK | MB_ICONWARNING);
    } else {
        MessageBox(NULL, L"没有进程正在使用此文件", L"文件使用情况", MB_OK | MB_ICONINFORMATION);
    }

    return 0;
}