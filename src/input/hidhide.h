#pragma once
// HidHide client. No administrator rights needed: the control device is open to
// every user. Two ways to hide, chosen automatically:
//
//   Session mode (HidHide builds with the "session blacklist", 1.7.x source builds):
//     entries live in kernel memory and HidHide removes them itself when our process
//     exits for any reason. Nothing to clean up.
//
//   Classic mode (released HidHide installers, e.g. 1.5.230):
//     we add our controller to HidHide's normal blacklist and remove exactly those
//     entries again on exit. A journal in the registry records what we added, and a
//     tiny guard process (rundll32 + XkGuard export) removes them if we crash.
//     The next start also cleans up any journal left behind.
//
// Requirements for hiding to take effect (checked by Probe):
//   * HidHide is active (global "enable device hiding" switch),
//   * our executable is on the HidHide allow-list, so WE can still open the device,
//   * inverse application mode is off.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#include <string>
#include <vector>
#include <algorithm>

namespace hidhide {

#ifdef HIDHIDE_TEST_HOOKS // tests/windows/hidhide_tests.cpp supplies a fake driver
bool TestOpen(DWORD& err);
bool TestIo(unsigned fn, const void* in, DWORD inSize, void* out, DWORD outSize, DWORD& err, DWORD& got);
#endif

enum Fn : unsigned {
    GetWhitelist = 2048, SetWhitelist = 2049, GetBlacklist = 2050, SetBlacklist = 2051,
    GetActive = 2052, SetActive = 2053, GetInverse = 2054, SetInverse = 2055,
    AddSessionBlacklist = 2056, ClearSessionBlacklist = 2057,
};

enum class State {
    Unknown,
    Ready,          // session hiding works
    NotInstalled,   // \\.\HidHide does not exist
    Outdated,       // (unused since classic mode was added; kept for the UI enum)
    Inactive,       // hiding switched off in HidHide while other devices are configured
    Inverse,        // inverse application mode is on
    Busy,           // HidHide Configuration Client (or another tool) holds the device
    Failed,
};

inline bool Equal(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }
inline bool Contains(const std::vector<std::wstring>& v, const std::wstring& s)
{
    return std::any_of(v.begin(), v.end(), [&](const std::wstring& x) { return Equal(x, s); });
}

inline std::vector<wchar_t> MultiSz(const std::vector<std::wstring>& list)
{
    std::vector<wchar_t> b;
    for (auto& s : list) { b.insert(b.end(), s.begin(), s.end()); b.push_back(0); }
    b.push_back(0);
    if (b.size() < 2) b.push_back(0);
    return b;
}

inline std::vector<std::wstring> SplitMultiSz(const wchar_t* p, size_t n)
{
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i < n && p[i]) {
        size_t j = i;
        while (j < n && p[j]) ++j;
        out.emplace_back(p + i, j - i);
        i = j + 1;
    }
    return out;
}


// ── Journal for classic mode ────────────────────────────────────────────────────
#ifndef HIDHIDE_JOURNAL_KEY
#define HIDHIDE_JOURNAL_KEY L"Software\\BatonVR\\Input"
#endif
constexpr wchar_t JournalKey[] = HIDHIDE_JOURNAL_KEY;

inline void SaveJournal(const std::vector<std::wstring>& ids, DWORD owner)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, JournalKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (ids.empty()) { RegDeleteValueW(k, L"HiddenIds"); RegDeleteValueW(k, L"HiddenOwner"); }
    else {
        auto b = MultiSz(ids);
        RegSetValueExW(k, L"HiddenIds", 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(b.data()), DWORD(b.size() * sizeof(wchar_t)));
        RegSetValueExW(k, L"HiddenOwner", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&owner), sizeof(owner));
    }
    RegFlushKey(k);
    RegCloseKey(k);
}

inline std::vector<std::wstring> LoadJournalFrom(const wchar_t* key, DWORD* owner)
{
    if (owner) {
        DWORD v = 0, size = sizeof(v);
        *owner = RegGetValueW(HKEY_CURRENT_USER, key, L"HiddenOwner", RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS ? v : 0;
    }
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"HiddenIds", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || !bytes) return {};
    std::vector<wchar_t> b(bytes / 2 + 2, 0);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"HiddenIds", RRF_RT_REG_MULTI_SZ, nullptr, b.data(), &bytes) != ERROR_SUCCESS) return {};
    return SplitMultiSz(b.data(), bytes / 2);
}

inline std::vector<std::wstring> LoadJournal(DWORD* owner = nullptr) { return LoadJournalFrom(JournalKey, owner); }

inline bool ProcessRunning(DWORD pid)
{
    if (!pid) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED; // exists, but runs at a higher level
    const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}

// True only when `pid` is running AND is that program (a process id can be reused after a
// reboot or crash; a stranger with the old id must not keep a controller hidden).
inline bool IsRunningProgram(DWORD pid, const wchar_t* exeName)
{
    if (!pid || !exeName) return false;
#ifdef HIDHIDE_TEST_HOOKS
    return ProcessRunning(pid);
#else
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    bool ok = WaitForSingleObject(h, 0) != WAIT_OBJECT_0;
    wchar_t path[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    if (ok) ok = QueryFullProcessImageNameW(h, 0, path, &n) != 0;
    CloseHandle(h);
    if (!ok) return false;
    const wchar_t* name = wcsrchr(path, L'\\');
    return _wcsicmp(name ? name + 1 : path, exeName) == 0;
#endif
}

// Controllers the OTHER app (Baton VR <-> Baton Desktop) is hiding right now.
// Both apps can hide the same controller (player 1 while Baton VR uses it); then
// the first one to let go must leave it hidden for the other, or games and Steam would
// see the controller in between. (The HidHide control device is exclusive, so the two
// apps never change the list at the same moment.)
inline std::vector<std::wstring> OtherAppHidden()
{
#ifdef HIDHIDE_OTHER_JOURNAL_KEY
    DWORD owner = 0;
    auto ids = LoadJournalFrom(HIDHIDE_OTHER_JOURNAL_KEY, &owner);
    if (ids.empty() || owner == GetCurrentProcessId() || !IsRunningProgram(owner, HIDHIDE_OTHER_EXE)) return {};
    return ids;
#else
    return {};
#endif
}

// Full image path of this process in NT form (\Device\HarddiskVolumeN\...), which is
// the form HidHide stores on its allow-list.
inline std::wstring NtImagePath()
{
    std::vector<wchar_t> buf(32768);
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    if (!n || n >= buf.size()) return L"";
    std::wstring path(buf.data(), n);
    if (path.size() < 3 || path[1] != L':') return L"";
    wchar_t volume[1024];
    if (!QueryDosDeviceW(path.substr(0, 2).c_str(), volume, 1024)) return L"";
    return std::wstring(volume) + path.substr(2);
}

// The same executable with every junction and symbolic link resolved, in NT form.
// When the app runs through a junction (e.g. a driver folder linked into SteamVR),
// HidHide sees this real path, which differs from the path the app was started from.
inline std::wstring NtFinalImagePath()
{
    std::vector<wchar_t> buf(32768);
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    if (!n || n >= buf.size()) return L"";
    HANDLE h = CreateFileW(buf.data(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::vector<wchar_t> fin(32768);
    const DWORD m = GetFinalPathNameByHandleW(h, fin.data(), DWORD(fin.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
    CloseHandle(h);
    if (!m || m >= fin.size()) return L"";
    return std::wstring(fin.data(), m);
}

class Client {
public:
    ~Client() { Close(); }

    // Checks the driver and prepares it. Safe to call repeatedly.
    State Prepare(std::wstring& detail)
    {
        detail.clear();
        DWORD err = 0;
        if (!Open(err)) {
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return State::NotInstalled;
            if (err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED) return State::Busy;
            detail = L"Windows error " + std::to_wstring(err);
            return State::Failed;
        }
        State result = State::Ready;
        do {
            // Session support: clearing our own (empty) session list is harmless.
            // Released installers reject the request: use classic mode instead.
            session_ = Io(ClearSessionBlacklist, nullptr, 0, nullptr, 0, err);
            if (GetBool(GetInverse)) { result = State::Inverse; break; }

            // Both the path we were started from and the real one (junctions resolved).
            std::vector<std::wstring> selves;
            for (const std::wstring& p : { NtImagePath(), NtFinalImagePath() })
                if (!p.empty() && !Contains(selves, p)) selves.push_back(p);
            std::vector<std::wstring> allowed;
            if (!GetList(GetWhitelist, allowed)) { detail = L"Could not read the HidHide allow-list"; result = State::Failed; break; }
            bool changed = false;
            for (const std::wstring& self : selves)
                if (!Contains(allowed, self)) { allowed.push_back(self); changed = true; }
            if (changed) {
                if (!SetList(SetWhitelist, allowed, err)) {
                    detail = L"Could not add Baton VR to the HidHide allow-list (error " + std::to_wstring(err) + L")";
                    result = State::Failed;
                    break;
                }
            }

            if (!GetBool(GetActive)) {
                // Turning hiding on is harmless when nothing else is configured.
                std::vector<std::wstring> hidden;
                if (GetList(GetBlacklist, hidden) && hidden.empty()) SetBool(SetActive, true);
                else { result = State::Inactive; break; }
            }
        } while (false);
        Close(); // the control device is exclusive: never hold it longer than needed
        return result;
    }

    bool SessionMode() const { return session_; }

    // Hides exactly these device instance ids from every non-allowed process until
    // Release() or this process exits. Replaces whatever we hid before.
    bool Hide(const std::vector<std::wstring>& instanceIds, std::wstring& detail)
    {
        DWORD err = 0;
        if (!Open(err)) { detail = L"HidHide is busy (error " + std::to_wstring(err) + L")"; return false; }
        bool ok;
        if (session_) {
            ok = Io(ClearSessionBlacklist, nullptr, 0, nullptr, 0, err);
            if (ok && !instanceIds.empty()) {
                auto b = MultiSz(instanceIds);
                ok = Io(AddSessionBlacklist, b.data(), DWORD(b.size() * sizeof(wchar_t)), nullptr, 0, err);
            }
        } else {
            ok = ClassicReplace(instanceIds, err);
        }
        if (!ok) detail = L"HidHide refused the request (error " + std::to_wstring(err) + L")";
        Close();
        return ok;
    }

    // False when HidHide was busy or refused: the caller must try again.
    bool Release()
    {
        DWORD err = 0;
        if (!Open(err)) return false;
        bool ok = true;
        if (session_) ok = Io(ClearSessionBlacklist, nullptr, 0, nullptr, 0, err);
        ok = ClassicReplace({}, err) && ok; // also cleans a journal left by an earlier crash
        Close();
        return ok;
    }

    // Classic mode: true when every id is still on HidHide's list (another tool may
    // have removed them, e.g. an old v13 helper's recovery). Read-only.
    bool AllHidden(const std::vector<std::wstring>& ids)
    {
        if (session_) return true;
        DWORD err = 0;
        if (!Open(err)) return true; // busy: check again later
        std::vector<std::wstring> blocked;
        const bool ok = GetList(GetBlacklist, blocked);
        Close();
        if (!ok) return true;
        for (auto& id : ids) if (!Contains(blocked, id)) return false;
        return true;
    }

    // Classic mode crash recovery: removes entries journaled by a process that is no
    // longer running (or by `deadOwner`). Safe to call at any time.
    bool RecoverJournal(DWORD deadOwner = 0)
    {
        DWORD owner = 0;
        auto ids = LoadJournal(&owner);
        if (ids.empty()) return true;
        if (deadOwner && owner != deadOwner) return true;       // a newer session owns it
        if (!deadOwner && owner && owner != GetCurrentProcessId()) {
            HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, owner);
            const bool alive = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
            if (h) CloseHandle(h);
            if (alive) return true;                              // still running elsewhere
        }
        DWORD err = 0;
        if (!Open(err)) return false;
        std::vector<std::wstring> blocked;
        if (!GetList(GetBlacklist, blocked)) { Close(); return false; }
        const auto other = OtherAppHidden(); // the other app still hides these: leave them
        blocked.erase(std::remove_if(blocked.begin(), blocked.end(), [&](const std::wstring& x) { return Contains(ids, x) && !Contains(other, x); }), blocked.end());
        const bool ok = SetList(SetBlacklist, blocked, err);
        if (ok) SaveJournal({}, 0); // before Close(): the other app must never see a stale journal of ours
        Close();
        return ok;
    }

    // Adds programs to HidHide's allow-list (NT paths). Returns how many were new.
    int Allow(const std::vector<std::wstring>& ntPaths)
    {
        if (ntPaths.empty()) return 0;
        DWORD err = 0;
        if (!Open(err)) return 0;
        std::vector<std::wstring> allowed;
        int added = 0;
        if (GetList(GetWhitelist, allowed)) {
            for (auto& p : ntPaths) if (!Contains(allowed, p)) { allowed.push_back(p); ++added; }
            if (added && !SetList(SetWhitelist, allowed, err)) added = 0;
        }
        Close();
        return added;
    }

    // Used by the UI's "Turn on hiding" button when HidHide was switched off.
    bool Activate()
    {
        DWORD err = 0;
        if (!Open(err)) return false;
        const bool ok = SetBool(SetActive, true);
        Close();
        return ok;
    }

private:
    // Removes the ids we added earlier (journal) and adds the new ones, leaving every
    // entry the user configured in HidHide untouched. Device must be open.
    bool ClassicReplace(const std::vector<std::wstring>& ids, DWORD& err)
    {
        auto previous = LoadJournal();
        if (previous.empty() && ids.empty()) return true;
        std::vector<std::wstring> blocked;
        if (!GetList(GetBlacklist, blocked)) { err = ERROR_READ_FAULT; return false; }
        const auto other = OtherAppHidden();
        // Un-hide what we hid before and no longer want, unless the other app hides it too.
        blocked.erase(std::remove_if(blocked.begin(), blocked.end(), [&](const std::wstring& x) {
            return Contains(previous, x) && !Contains(ids, x) && !Contains(other, x); }), blocked.end());
        // Ours from now on: ids we add, ids we hid already, and ids we share with the other
        // app. An entry the user configured in HidHide stays the user's.
        std::vector<std::wstring> added;
        for (auto& id : ids) {
            if (!Contains(blocked, id)) { blocked.push_back(id); added.push_back(id); }
            else if (Contains(previous, id) || Contains(other, id)) added.push_back(id);
        }
        // Journal first, so a crash between the two steps can still be undone.
        std::vector<std::wstring> journal = previous;
        for (auto& id : added) if (!Contains(journal, id)) journal.push_back(id);
        if (!journal.empty()) SaveJournal(journal, GetCurrentProcessId());
        if (!SetList(SetBlacklist, blocked, err)) return false;
        SaveJournal(added, GetCurrentProcessId());
        return true;
    }

    bool session_ = false;

    bool Open(DWORD& err)
    {
        if (h_ != INVALID_HANDLE_VALUE) return true;
#ifdef HIDHIDE_TEST_HOOKS
        if (!TestOpen(err)) return false;
        h_ = reinterpret_cast<HANDLE>(1);
        return true;
#endif
        for (int i = 0; i < 20; ++i) {
            h_ = CreateFileW(L"\\\\.\\HidHide", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h_ != INVALID_HANDLE_VALUE) return true;
            err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED) return false;
            Sleep(25);
        }
        return false;
    }

    void Close()
    {
#ifndef HIDHIDE_TEST_HOOKS
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
#endif
        h_ = INVALID_HANDLE_VALUE;
    }

    bool Io(unsigned fn, void* in, DWORD inSize, void* out, DWORD outSize, DWORD& err, DWORD* got = nullptr)
    {
#ifdef HIDHIDE_TEST_HOOKS
        { DWORD g = 0; if (!TestIo(fn, in, inSize, out, outSize, err, g)) return false; if (got) *got = g; return true; }
#endif
        DWORD bytes = 0;
        const DWORD code = CTL_CODE(32769, fn, METHOD_BUFFERED, FILE_READ_DATA);
        if (!DeviceIoControl(h_, code, in, inSize, out, outSize, &bytes, nullptr)) { err = GetLastError(); return false; }
        if (got) *got = bytes;
        return true;
    }

    bool GetBool(unsigned fn)
    {
        BYTE v = 0; DWORD err = 0;
        return Io(fn, nullptr, 0, &v, sizeof(v), err) && v != 0;
    }

    bool SetBool(unsigned fn, bool value)
    {
        BYTE v = value ? 1 : 0; DWORD err = 0;
        return Io(fn, &v, sizeof(v), nullptr, 0, err);
    }

    // Returns false on any failure, so a read error can never be mistaken for an
    // empty list and written back over the user's HidHide configuration.
    bool GetList(unsigned fn, std::vector<std::wstring>& out)
    {
        out.clear();
        DWORD err = 0, needed = 0;
        if (!Io(fn, nullptr, 0, nullptr, 0, err, &needed)) return false;
        if (needed == 0) return true;
        if (needed % 2 || needed > (1u << 20)) return false;
        std::vector<wchar_t> b(needed / 2 + 2, 0);
        DWORD got = 0;
        if (!Io(fn, nullptr, 0, b.data(), needed, err, &got)) return false;
        out = SplitMultiSz(b.data(), got / 2);
        return true;
    }

    bool SetList(unsigned fn, const std::vector<std::wstring>& list, DWORD& err)
    {
        auto b = MultiSz(list);
        return Io(fn, b.data(), DWORD(b.size() * sizeof(wchar_t)), nullptr, 0, err);
    }

    HANDLE h_ = INVALID_HANDLE_VALUE;
};

} // namespace hidhide
