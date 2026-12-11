#pragma once
// Virtual controllers belong to another app (reWASD, DS4Windows, ...). When we hide
// such a pad, that app must still reach it, or it drops the pad (seen with reWASD:
// the virtual controller vanished and never came back). So before hiding a virtual
// pad we put the remapping apps on HidHide's allow-list: every program in the folder
// of a running remapper, plus their default install folders.
#include <windows.h>
#include <string>
#include <vector>
#include <tlhelp32.h>
#include "hidhide.h"

namespace remappers {

inline const wchar_t* const kProcesses[] = {
    L"reWASD.exe", L"reWASDEngine.exe", L"reWASDService.exe", L"reWASDTray.exe",
    L"DS4Windows.exe", L"x360ce.exe", L"InputMapper.exe", L"JoyShockMapper.exe", L"DSX.exe",
};

inline std::wstring ToNt(const std::wstring& dosPath)
{
    if (dosPath.size() < 3 || dosPath[1] != L':') return L"";
    wchar_t volume[1024];
    if (!QueryDosDeviceW(dosPath.substr(0, 2).c_str(), volume, 1024)) return L"";
    return std::wstring(volume) + dosPath.substr(2);
}

inline void AddFolder(const std::wstring& dir, std::vector<std::wstring>& out)
{
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*.exe").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring nt = ToNt(dir + L"\\" + f.cFileName);
        if (!nt.empty() && !hidhide::Contains(out, nt)) out.push_back(nt);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}

// NT-form paths of the remapper programs on this PC (for HidHide's allow-list).
inline std::vector<std::wstring> Find(std::wstring& found)
{
    std::vector<std::wstring> out, folders;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{};
        e.dwSize = sizeof(e);
        for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
            bool known = false;
            for (auto* name : kProcesses) known = known || _wcsicmp(e.szExeFile, name) == 0;
            if (!known) continue;
            found += std::wstring(found.empty() ? L"" : L", ") + e.szExeFile;
            HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
            if (!p) continue;
            wchar_t path[MAX_PATH * 2];
            DWORD size = DWORD(std::size(path));
            if (QueryFullProcessImageNameW(p, 0, path, &size)) {
                std::wstring dir(path, size);
                dir = dir.substr(0, dir.find_last_of(L"\\/"));
                if (!hidhide::Contains(folders, dir)) folders.push_back(dir);
            }
            CloseHandle(p);
        }
        CloseHandle(snap);
    }
    // Services running as SYSTEM may not let us read their path: add default folders.
    wchar_t pf[MAX_PATH];
    for (const wchar_t* var : { L"ProgramFiles", L"ProgramFiles(x86)" })
        if (GetEnvironmentVariableW(var, pf, MAX_PATH))
            for (const wchar_t* sub : { L"\\reWASD", L"\\DS4Windows" }) {
                const std::wstring dir = std::wstring(pf) + sub;
                if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES && !hidhide::Contains(folders, dir)) folders.push_back(dir);
            }
    for (auto& dir : folders) AddFolder(dir, out);
    return out;
}

} // namespace remappers
