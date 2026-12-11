#pragma once
// Small Win32 helpers shared by every process that talks over named shared memory:
// the Baton VR UI/input engine, the SteamVR driver (vrserver.exe) and the
// Baton Desktop. All of them run as the same Windows user.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
#include <string>
#include <vector>
#include <cstdint>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

namespace shm {

// String SID of the current user, e.g. "S-1-5-21-...". Empty on failure.
inline std::wstring UserSid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return L"";
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<BYTE> data(bytes ? bytes : 1);
    std::wstring result;
    if (bytes && GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes)) {
        LPWSTR text = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &text)) {
            result = text;
            LocalFree(text);
        }
    }
    CloseHandle(token);
    return result;
}

// A named, page-file backed mapping. The creator grants full access to SYSTEM and
// to the current user only, and lowers the mandatory label to medium so that a
// normal (non-elevated) SteamVR can still open a mapping created by an elevated
// process if the user ever runs the UI "as administrator".
class Mapping {
public:
    Mapping() = default;
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    ~Mapping() { Close(); }

    bool Create(const std::wstring& name, DWORD size)
    {
        Close();
        std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;" + UserSid() + L")S:(ML;;NW;;;ME)";
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
            sd = nullptr; // fall back to the default DACL (same user)
        SECURITY_ATTRIBUTES sa{ sizeof(sa), sd, FALSE };
        handle_ = CreateFileMappingW(INVALID_HANDLE_VALUE, sd ? &sa : nullptr, PAGE_READWRITE, 0, size, name.c_str());
        createdNew_ = handle_ && GetLastError() != ERROR_ALREADY_EXISTS;
        if (sd) LocalFree(sd);
        return Map(size);
    }

    bool Open(const std::wstring& name, DWORD size)
    {
        Close();
        handle_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
        createdNew_ = false;
        return Map(size);
    }

    void Close()
    {
        if (view_) UnmapViewOfFile(view_);
        if (handle_) CloseHandle(handle_);
        view_ = nullptr;
        handle_ = nullptr;
        createdNew_ = false;
    }

    void* View() const { return view_; }
    bool CreatedNew() const { return createdNew_; }

private:
    bool Map(DWORD size)
    {
        if (!handle_) return false;
        view_ = MapViewOfFile(handle_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size);
        if (!view_) { CloseHandle(handle_); handle_ = nullptr; return false; }
        return true;
    }

    HANDLE handle_ = nullptr;
    void* view_ = nullptr;
    bool createdNew_ = false;
};

inline bool ProcessAlive(DWORD pid)
{
    if (!pid) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED; // exists but protected
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

} // namespace shm
