// Baton VR input engine: BatonVRInput.dll, loaded by BatonVR.exe.
//
// One native thread owns everything: SDL, the physical controller, HidHide session
// hiding, the link to the SteamVR driver and the link to Baton Desktop. The UI
// talks to it through the small C API at the bottom of this file. No elevation,
// no helper processes: HidHide removes our session hiding itself if we ever die.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <mmsystem.h>
#include <atomic>
#include <mutex>
#include <deque>
#include <future>
#include <chrono>
#include <string>
#include <vector>
#include <cwchar>
#include <cstddef>
#include <initguid.h>
#include "router.h"
#define HIDHIDE_OTHER_JOURNAL_KEY L"Software\\BatonDesktop\\Input"
#define HIDHIDE_OTHER_EXE L"BatonDesktop.exe"
#include "hidhide.h"
#include "devices.h"
#include "sdl_reader.h"
#include "mapper_client.h"
#include "remappers.h"
#include "../Shared/xk_input_link.h"

#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")
#endif

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#define XK_API extern "C" __declspec(dllexport)

// ── C API structures (mirrored in UI/InputEngine.cs) ──────────────────────────
struct XkConfig {
    int32_t  integration;     // PC-game integration checkbox
    uint32_t nextButton;      // next-mode shortcut: pad::Button bit, 0 = off (B + D-pad left only)
    int32_t  nextPress;       // press::Press
    int32_t  latchShoulders;
    int32_t  swapShoulders;
    int32_t  feedback;        // vibrate on mode changes
};

enum XkState : int32_t { StateStarting = 0, StateNoController = 1, StateWaitingMapper = 2,
                         StateActive = 3, StateDisconnected = 4, StateError = 5 };
enum XkHide : int32_t { HideUnknown = 0, HideActive = 1, HideNotInstalled = 2, HideOutdated = 3,
                        HideInactive = 4, HideInverse = 5, HideBusy = 6, HideFailed = 7, HideNoController = 8 };
enum XkMapper : int32_t { MapperNotRunning = 0, MapperHandingOver = 1, MapperLinked = 2, MapperUnlinked = 3 };

struct XkStatus {
    int32_t state, mode, hide, mapper, shortcutsActive, battery, bluetooth, type;
    int32_t hasCapture, driverAlive, mayNeedRestart, mapperFlags, gated, deviceCount, reserved0, reserved1;
    uint32_t buttons;
    int32_t lt, rt, lx, ly, rx, ry;
    uint32_t sequence;
    wchar_t name[128];
    wchar_t container[64];
    wchar_t message[256];
    wchar_t profile[64];
    wchar_t hideDetail[160];
    // Battery percentage, hidbat::Pack (bits 0-7 percent, 0xFF unknown; 8 charging; 9 cable).
    uint32_t batteryPacked;
    uint32_t spare;
};

// Must match the C# declarations (checked by tests/run_portable_tests.py too).
static_assert(sizeof(XkConfig) == 24, "XkConfig layout");
static_assert(sizeof(XkStatus) == 1448 && offsetof(XkStatus, name) == 96 && offsetof(XkStatus, container) == 352 &&
              offsetof(XkStatus, message) == 480 && offsetof(XkStatus, profile) == 992 &&
              offsetof(XkStatus, hideDetail) == 1120 && offsetof(XkStatus, batteryPacked) == 1440, "XkStatus layout");

namespace {

int BitOf(uint32_t mask) { int i = 0; while (mask > 1) { mask >>= 1; ++i; } return mask ? i : -1; }

constexpr wchar_t kRegKey[] = L"Software\\BatonVR\\Input";
constexpr uint64_t kTickMs = 4;
constexpr wchar_t kMapperFeed[] = L"baton-desktop";  // pseudo container for the follow-mode input

struct Available {
    std::wstring container, name;
    int sdlIndex = -1;
    bool bluetooth = false;
    devices::Kind kind = devices::Kind::Physical;
};

struct Command {
    enum Kind { Configure, Select, SetMode, ReconnectVirtual, Reopen, RetryHide, ActivateHide } kind;
    XkConfig config{};
    std::wstring text;
    int value = 0;
};

struct Segment { WORD low, high; uint64_t ms; };

std::mutex g_lock;                  // guards the three members below
std::deque<Command> g_commands;
XkStatus g_status{};
std::vector<Available> g_available;

std::deque<std::wstring> g_log;     // guarded by g_lock; newest last
HANDLE g_logFile = INVALID_HANDLE_VALUE;

// Diagnostics: kept in memory for "Copy diagnostics" and written to
// %LOCALAPPDATA%\BatonVR\input.log (rewritten each start).
void Log(const std::wstring& line)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    const std::wstring text = stamp + line;
    {
        std::lock_guard<std::mutex> g(g_lock);
        g_log.push_back(text);
        while (g_log.size() > 400) g_log.pop_front();
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        const std::wstring row = text + L"\r\n";
        const int n = WideCharToMultiByte(CP_UTF8, 0, row.c_str(), int(row.size()), nullptr, 0, nullptr, nullptr);
        std::string utf8(size_t(n > 0 ? n : 0), '\0');
        if (n > 0) WideCharToMultiByte(CP_UTF8, 0, row.c_str(), int(row.size()), utf8.data(), n, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(g_logFile, utf8.data(), DWORD(utf8.size()), &written, nullptr);
    }
}

void OpenLogFile()
{
    if (g_logFile != INVALID_HANDLE_VALUE) return;
    wchar_t base[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    std::wstring dir = std::wstring(base) + L"\\BatonVR";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_logFile = CreateFileW((dir + L"\\input.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

const wchar_t* HideName(hidhide::State s)
{
    switch (s) {
    case hidhide::State::Ready: return L"ready";
    case hidhide::State::NotInstalled: return L"HidHide not installed";
    case hidhide::State::Outdated: return L"outdated";
    case hidhide::State::Inactive: return L"hiding switched off in HidHide";
    case hidhide::State::Inverse: return L"inverse mode on";
    case hidhide::State::Busy: return L"busy / access denied";
    case hidhide::State::Failed: return L"failed";
    default: return L"unknown";
    }
}

std::atomic<bool> g_stop{ false };
HANDLE g_thread = nullptr;

std::wstring LoadSaved()
{
    wchar_t buf[128]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Controller", RRF_RT_REG_SZ, nullptr, buf, &bytes) != ERROR_SUCCESS) return L"";
    return buf;
}

void Save(const std::wstring& container)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(k, L"Controller", 0, REG_SZ, reinterpret_cast<const BYTE*>(container.c_str()),
                   DWORD((container.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}

bool SteamRunning()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e{ sizeof(e) };
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
        found = _wcsicmp(e.szExeFile, L"steam.exe") == 0;
    CloseHandle(snap);
    return found;
}

void Copy(wchar_t* dst, size_t cap, const std::wstring& src) { wcsncpy_s(dst, cap, src.c_str(), _TRUNCATE); }

// Windows 11 slows down programs whose windows are minimized or hidden in the
// notification area: "efficiency mode" (EcoQoS) and ignoring timer-resolution
// requests. Opt out, so the controller keeps its 4 ms rhythm in the background.
void KeepFullSpeed()
{
    struct Throttling { ULONG Version, ControlMask, StateMask; };
    const ULONG ExecutionSpeed = 0x1, IgnoreTimerResolution = 0x4;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    using SetProcInfo = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    if (auto setProcess = reinterpret_cast<SetProcInfo>(reinterpret_cast<void*>(GetProcAddress(k32, "SetProcessInformation")))) {
        Throttling p{ 1, ExecutionSpeed | IgnoreTimerResolution, 0 };      // 4 = ProcessPowerThrottling
        if (!setProcess(GetCurrentProcess(), 4, &p, sizeof(p))) {
            p.ControlMask = ExecutionSpeed;                                 // older Windows: no timer flag
            setProcess(GetCurrentProcess(), 4, &p, sizeof(p));
        }
    }
    if (auto setThread = reinterpret_cast<SetProcInfo>(reinterpret_cast<void*>(GetProcAddress(k32, "SetThreadInformation")))) {
        Throttling t{ 1, ExecutionSpeed, 0 };                               // 3 = ThreadPowerThrottling
        setThread(GetCurrentThread(), 3, &t, sizeof(t));
    }
}

DWORD WINAPI ThreadMain(void*);

class Engine {
public:
    int Run()
    {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) { timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr); timeBeginPeriod(1); lowResTimer_ = true; }

        OpenLogFile();
        KeepFullSpeed();
        Log(L"Baton VR input engine 1.0 starting, process " + std::to_wstring(GetCurrentProcessId()));
        Log(L"Executable (HidHide allow-list form): " + hidhide::NtImagePath());
        if (!publisher_.Open()) Log(L"Could not create the SteamVR driver link");
        if (!hidhide::LoadJournal().empty()) Log(L"Found hiding left by an earlier run; cleaning it up");
        hide_.RecoverJournal(); // classic mode: undo hiding left behind by a crashed run
        PrepareHiding();
        std::wstring error;
        if (!reader_.Init(error)) {
            Fatal(L"Controller input could not start: " + error);
            WaitForStop();
            Cleanup();
            return 1;
        }
        saved_ = LoadSaved();
        Log(L"Remembered controller: " + (saved_.empty() ? std::wstring(L"(none)") : saved_));
        startedAt_ = GetTickCount64();
        controllers_ = devices::Enumerate();
        BuildAvailable();
        router_.Configure(routerCfg_);

        while (!g_stop.load()) {
            const uint64_t now = GetTickCount64();
            Commands(now);
            // Device enumeration opens every HID device, so only poll while searching;
            // with a controller open we rely on SDL's add / remove events.
            const bool devicesChanged = reader_.Pump();
            if (devicesChanged || (!reader_.IsOpen() && now >= nextRefresh_)) Refresh();
            PollRefresh();
            Step(now);
            Wait();
        }
        Cleanup();
        return 0;
    }

private:
    // ── Commands from the UI ────────────────────────────────────────────────
    void Commands(uint64_t now)
    {
        std::deque<Command> list;
        { std::lock_guard<std::mutex> g(g_lock); list.swap(g_commands); }
        for (auto& c : list) {
            switch (c.kind) {
            case Command::Configure: config_ = c.config; configured_ = true; ApplyRouterConfig(); break;
            case Command::Select:
                if (follow_ || hidhide::Equal(c.text, kMapperFeed)) break; // link off: the input is Baton Desktop's
                if (LinkedToMapper()) { Log(L"Controller choice ignored: while linked, player 1 of Baton Desktop decides"); break; }
                if (!hidhide::Equal(c.text, active_)) {
                    Log(L"User chose controller " + c.text);
                    ClearProbe();
                    CloseController();
                    if (hideState_ == hidhide::State::Ready) hide_.Release(); // un-hide the old one now
                    hiddenContainer_.clear();
                    active_ = c.text;
                    const Available* chosen = Find(c.text);
                    if (!chosen || chosen->kind != devices::Kind::ViGEm) { saved_ = c.text; Save(c.text); }
                }
                break;
            case Command::SetMode: modeReason_ = L"chosen in the window"; router_.Request(router::Mode(c.value)); break;
            case Command::ReconnectVirtual: mapper_.RequestReconnect(); break;
            case Command::Reopen: { Log(L"Reopen requested"); const std::wstring keep = active_; CloseController(); active_ = keep; Refresh(); break; }
            case Command::RetryHide: PrepareHiding(); if (reader_.IsOpen()) HideSelected(); break;
            case Command::ActivateHide: hide_.Activate(); PrepareHiding(); if (reader_.IsOpen()) HideSelected(); break;
            }
        }
        (void)now;
    }

    // ── Controller discovery / selection ───────────────────────────────────
    // Device enumeration opens every HID device and can take ~100 ms, so it runs on
    // a worker thread; the input loop keeps running meanwhile.
    void Refresh()
    {
        nextRefresh_ = GetTickCount64() + 3000;
        if (enumPending_) { enumAgain_ = true; return; }
        enumFuture_ = std::async(std::launch::async, [] { return devices::Enumerate(); });
        enumPending_ = true;
    }

    void PollRefresh()
    {
        if (!enumPending_ || enumFuture_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        controllers_ = enumFuture_.get();
        enumPending_ = false;
        BuildAvailable();
        if (enumAgain_) { enumAgain_ = false; Refresh(); }
    }

    void BuildAvailable()
    {
        std::vector<Available> list;
        std::wstring report;
        for (auto& c : reader_.Candidates()) {
            const devices::Controller* d = devices::FindByPath(controllers_, c.path);
            // ViGEm pads are skipped while Baton Desktop runs: one of them is its own
            // output, and reading it back would feed our input into itself.
            const bool skipVigem = d && d->kind == devices::Kind::ViGEm && link_ != mapper::LinkState::NotRunning;
            report += L"\n   SDL #" + std::to_wstring(c.index) + L" " + c.name + L"  " + c.path +
                      (!d ? L"  -> skipped (not a game controller device)"
                          : skipVigem ? L"  -> skipped (ViGEm pad while Baton Desktop runs)"
                          : L"  -> " + d->container + (d->kind == devices::Kind::Physical ? L"" : d->kind == devices::Kind::ViGEm ? L" (ViGEm virtual)" : L" (virtual)"));
            if (!d || skipVigem) continue;
            bool dup = false;
            for (auto& a : list) dup = dup || hidhide::Equal(a.container, d->container);
            if (dup) continue;
            list.push_back({ d->container, c.name.empty() ? d->name : c.name, c.index, d->bluetooth, d->kind });
        }
        // Follow mode: our only input is Baton Desktop's gamepad output (no device).
        if (follow_) list = { { kMapperFeed, L"Baton Desktop (its gamepad layer)", -1, false, devices::Kind::Virtual } };
        available_ = list;
        if (report != lastReport_) {
            lastReport_ = report;
            std::wstring groups;
            for (auto& c : controllers_) {
                groups += L"\n   " + c.container + L" " + c.name +
                          (c.kind == devices::Kind::Physical ? (c.bluetooth ? L" (Bluetooth)" : L" (USB)")
                           : c.kind == devices::Kind::ViGEm ? L" (ViGEm virtual)" : L" (virtual)") +
                          L"\n      tree: " + c.chain + L"\n      ids:";
                for (auto& id : c.ids) groups += L" " + id;
            }
            Log(L"Controllers seen by SDL:" + (report.empty() ? std::wstring(L" none") : report));
            Log(L"Physical game-controller devices:" + (groups.empty() ? std::wstring(L" none") : groups));
        }
        std::lock_guard<std::mutex> g(g_lock);
        g_available = list;
    }

    std::wstring lastReport_;
    std::future<std::vector<devices::Controller>> enumFuture_;
    bool enumPending_ = false, enumAgain_ = false;

    const Available* Find(const std::wstring& container) const
    {
        for (auto& a : available_) if (hidhide::Equal(a.container, container)) return &a;
        return nullptr;
    }

    void TryOpen(uint64_t now)
    {
        if (enumPending_) return;        // SDL indexes may have moved; wait for the fresh list
        if (now < nextOpenTry_) return;
        nextOpenTry_ = now + 500;
        const Available* pick = nullptr;
        std::wstring why;
        if (follow_) return;                 // input comes from Baton Desktop, not a device
        if (LinkedToMapper()) {
            // Linked: Baton Desktop's player 1 controller and never another one, so
            // we cannot take a controller that one of its other players uses.
            if (mapperSource_.empty()) return;
            pick = Find(mapperSource_);
            why = L"Baton Desktop's player 1";
        } else if (!active_.empty()) {
            pick = Find(active_);            // stay with the chosen controller; wait for it
            why = L"chosen controller";
        } else {
            std::wstring profile, source;
            if (!saved_.empty() && (pick = Find(saved_)) != nullptr) why = L"remembered controller";
            // Give the remembered controller a few seconds to wake up before taking another one.
            const bool waitForSaved = !saved_.empty() && now < startedAt_ + 6000;
            if (!pick && !waitForSaved && mapper_.Text(profile, source) && !source.empty() &&
                (pick = Find(source)) != nullptr) why = L"Baton Desktop's controller";
            // Automatic choice only ever takes real hardware. A software pad (reWASD,
            // DS4Windows) is used when you choose it once; then it is remembered.
            std::vector<const Available*> physical;
            for (auto& a : available_) if (a.kind == devices::Kind::Physical) physical.push_back(&a);
            if (!pick && !waitForSaved && physical.size() == 1) { pick = physical.front(); why = L"only real controller connected"; }
            if (!pick && !waitForSaved && physical.size() > 1) { Probe(now); return; } // ask: press a button
        }
        ClearProbe();
        if (!pick) return;
        if (!reader_.Open(pick->sdlIndex, pick->container, pick->bluetooth)) {
            Log(L"Could not open " + pick->name + L": " + sdl::Wide(SDL_GetError()));
            Refresh();
            return;
        }
        Log(L"Using " + pick->name + L" (" + why + L"), " + pick->container +
            (reader_.BatteryViaSensor() ? L"; Switch-mode controller over Bluetooth: full reports on (motion sensor), so it reports its battery" : L""));
        const bool reconnect = hidhide::Equal(pick->container, hiddenContainer_);
        active_ = pick->container;
        activeName_ = pick->name;
        bluetooth_ = pick->bluetooth;
        // ViGEm pads get a new id every time they are plugged in: never remember one.
        if (pick->kind != devices::Kind::ViGEm && !hidhide::Equal(saved_, active_)) { saved_ = active_; Save(active_); }
        if (!reconnect) HideSelected();
        else Log(L"Reconnected; it stayed hidden while it was away");
        router_.Disconnected();
        nextInfo_ = 0;
    }

    // Several controllers and none remembered: open them all and take the first one
    // that gets a button press. Nothing is hidden until then.
    void Probe(uint64_t)
    {
        if (probes_.empty()) {
            Log(L"Several controllers found; waiting for a button press to choose");
            for (auto& a : available_)
                if (a.kind == devices::Kind::Physical)
                    if (SDL_GameController* c = SDL_GameControllerOpen(a.sdlIndex)) probes_.push_back({ a, c });
        }
        for (auto& p : probes_) {
            bool pressed = false;
            for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX && !pressed; ++b)
                pressed = SDL_GameControllerGetButton(p.second, SDL_GameControllerButton(b)) != 0;
            if (!pressed) continue;
            Log(L"Button pressed on " + p.first.name);
            const std::wstring chosen = p.first.container;
            ClearProbe();
            active_ = chosen;      // TryOpen picks it up on the next tick
            nextOpenTry_ = 0;
            return;
        }
    }

    void ClearProbe()
    {
        for (auto& p : probes_) SDL_GameControllerClose(p.second);
        probes_.clear();
    }

    std::vector<std::pair<Available, SDL_GameController*>> probes_;

    void HideSelected()
    {
        std::vector<std::wstring> ids;
        for (auto& c : controllers_) if (hidhide::Equal(c.container, active_)) ids = c.ids;
        hideIds_ = ids;
        if (hideState_ != hidhide::State::Ready) { Log(std::wstring(L"Not hiding: HidHide is ") + HideName(hideState_)); return; }
        if (ids.empty()) { Log(L"Not hiding: no device ids for this controller"); return; }
        std::wstring detail, list;
        for (auto& id : ids) list += L" " + id;
        // A virtual pad's own app must keep access, or it removes the pad.
        bool isVirtual = false;
        // (ViGEm pads are fed through the ViGEm bus, so their app needs no access.)
        for (auto& c : controllers_) if (hidhide::Equal(c.container, active_)) isVirtual = c.kind == devices::Kind::Virtual;
        if (isVirtual) {
            std::wstring running;
            const auto apps = remappers::Find(running);
            const int added = hide_.Allow(apps);
            Log(L"Virtual controller: remapper apps running: " + (running.empty() ? std::wstring(L"none found") : running) +
                L"; " + std::to_wstring(apps.size()) + L" program(s) allowed in HidHide (" + std::to_wstring(added) + L" new)");
            if (apps.empty()) Log(L"WARNING: could not find the app that created this virtual controller; it may lose access to it");
        }
        if (hide_.Hide(ids, detail)) {
            Log(std::wstring(L"Hidden from other apps (") + (hide_.SessionMode() ? L"session" : L"classic") + L" mode):" + list);
            hiddenContainer_ = active_;
            if (!hide_.SessionMode()) StartGuard();
            // Apps that opened the controller before now keep their handle until it
            // reconnects; only worth mentioning when Steam is around.
            mayNeedRestart_ = SteamRunning();
            if (mayNeedRestart_) Log(L"Steam is running: it keeps any handle it opened before now until the controller restarts");
            hideDetail_.clear();
        } else {
            Log(L"Hiding failed: " + detail);
            hideState_ = hidhide::State::Busy;
            hideDetail_ = detail;
            nextHideRetry_ = GetTickCount64() + 2000;
        }
    }

    // Classic HidHide mode: a guard process un-hides the controller if we crash.
    // It is rundll32 running our own XkGuard export, so no extra executable ships.
    void StartGuard()
    {
        if (guard_) {
            if (WaitForSingleObject(guard_, 0) == WAIT_TIMEOUT) return;
            CloseHandle(guard_);
            guard_ = nullptr;
        }
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&ThreadMain), &self)) return;
        wchar_t dll[MAX_PATH], sys[MAX_PATH];
        if (!GetModuleFileNameW(self, dll, MAX_PATH) || !GetSystemDirectoryW(sys, MAX_PATH)) return;
        std::wstring dir = dll;
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        const std::wstring exe = std::wstring(sys) + L"\\rundll32.exe";
        std::wstring cmd = L"\"" + exe + L"\" \"" + dll + L"\",XkGuard " + std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            guard_ = pi.hProcess;
        }
    }

    void CloseController()
    {
        reader_.Close();
        router_.Disconnected();
        active_.clear();
        activeName_.clear();
        mayNeedRestart_ = false;
    }

    void PrepareHiding()
    {
        std::wstring detail;
        const hidhide::State before = hideState_;
        hideState_ = hide_.Prepare(detail);
        hideDetail_ = detail;
        if (hideState_ != before || !detail.empty())
            Log(std::wstring(L"HidHide: ") + HideName(hideState_) +
                (hideState_ == hidhide::State::Ready ? (hide_.SessionMode() ? L", session mode" : L", classic mode") : L"") +
                (detail.empty() ? L"" : L" (" + detail + L")"));
        nextHideRetry_ = GetTickCount64() + (hideState_ == hidhide::State::Busy ? 2000 : 10000);
    }

    // ── One engine tick ─────────────────────────────────────────────────────
    void Step(uint64_t now)
    {
        if (hideState_ != hidhide::State::Ready && hideState_ != hidhide::State::NotInstalled &&
            hideState_ != hidhide::State::Outdated && now >= nextHideRetry_) {
            PrepareHiding();
            if (hideState_ == hidhide::State::Ready && reader_.IsOpen()) HideSelected();
        }

        // Take the controller over from Baton Desktop only while the link switch
        // is on. Off: the mapper keeps its controller and feeds us its gamepad output.
        const bool claim = configured_ && config_.integration != 0;
        if (!claim && reader_.IsOpen() && mapper_.Present() &&
            (link_ == mapper::LinkState::Linked || link_ == mapper::LinkState::HandingOver)) {
            // Close the controller BEFORE giving the link back: closing a Switch-mode pad
            // resets its report mode, which would break the mapper if it had reopened it.
            Log(L"Link switched off: closing the controller, then handing it back to Baton Desktop");
            CloseController();
            if (hideState_ == hidhide::State::Ready) hide_.Release();
            hiddenContainer_.clear();
        }
        const mapper::LinkState link = mapper_.Tick(now, claim);
        if (link != link_) Log(link == mapper::LinkState::Linked ? L"Baton Desktop linked"
                             : link == mapper::LinkState::HandingOver ? L"Baton Desktop found; waiting for it to release the controller"
                             : link == mapper::LinkState::Running ? L"Baton Desktop runs on its own (link switched off); using its gamepad output for VR"
                             : L"Baton Desktop not running");
        const bool mapperChanged = (link == mapper::LinkState::NotRunning) != (link_ == mapper::LinkState::NotRunning);
        const bool newlyLinked = link == mapper::LinkState::Linked && link_ != mapper::LinkState::Linked;
        const bool wasKeeping = linkLostAt_ != 0;   // link back within the 10 s keep: mode stays ours
        link_ = link;
        const bool follow = link == mapper::LinkState::Running;
        if (follow != follow_) {
            // Role change: let go of whatever we use now and choose again.
            follow_ = follow;
            ClearProbe();
            CloseController();
            if (hideState_ == hidhide::State::Ready) hide_.Release();
            hiddenContainer_.clear();
            BuildAvailable();
            Refresh();
        } else if (mapperChanged) Refresh();
        ApplyRouterConfig();
        if (newlyLinked && !wasKeeping && routerCfg_.linked) {
            // Connecting never switches modes: continue in the mode Baton Desktop's
            // player 1 is in (gamepad -> PC gamepad, keyboard & mouse stays). VR only when
            // you press the VR shortcut.
            const router::Mode m = mapper_.MapperInDesktop() ? router::Mode::Desktop : router::Mode::Gamepad;
            router_.Adopt(m);
            Log(std::wstring(L"Linked: continuing in ") + (m == router::Mode::Desktop ? L"keyboard & mouse" : L"PC gamepad") +
                L" mode, as Baton Desktop's player 1 was");
        }

        // Wait for the mapper to let go of the controller before we open it.
        if (now >= nextAliveLog_) {
            nextAliveLog_ = now + 60000;
            Log(L"alive: " + (activeName_.empty() ? std::wstring(L"no controller") : activeName_) +
                (reader_.IsOpen() ? L", reading" : L", not open") + L", mode " + std::to_wstring(int(router_.CurrentMode())) +
                L", USER handles " + std::to_wstring(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS)) +
                L", GDI " + std::to_wstring(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS)) +
                (inputSince_ ? L", input received" : L", no input in the last minute"));
            inputSince_ = false;
        }
        // Classic mode: make sure our entries are still there (another tool may have
        // cleaned HidHide's list), and put them back if not.
        if (now >= nextHideCheck_) {
            nextHideCheck_ = now + 5000;
            if (reader_.IsOpen() && !hiddenContainer_.empty() && hideState_ == hidhide::State::Ready &&
                !hide_.AllHidden(hideIds_)) {
                Log(L"Controller was un-hidden by another program; hiding it again");
                HideSelected();
            }
        }
        if (!probes_.empty()) Probe(now); // every tick, so short presses are not missed
        // Linked: follow Baton Desktop's choice of player 1 (it can change at any time,
        // e.g. "Make player 1"). It does not open the new one while we own player 1.
        if (LinkedToMapper() && now >= nextSourceCheck_) {
            nextSourceCheck_ = now + 100;
            std::wstring profile, source;
            if (mapper_.Text(profile, source) && !hidhide::Equal(source, mapperSource_)) {
                mapperSource_ = source;
                Log(L"Baton Desktop's player 1: " + (source.empty() ? std::wstring(L"none chosen") : source));
                if (reader_.IsOpen() && !hidhide::Equal(active_, source)) {
                    CloseController();
                    if (hideState_ == hidhide::State::Ready) hide_.Release();
                    hiddenContainer_.clear();
                    nextOpenTry_ = 0;
                }
            }
        } else if (!LinkedToMapper()) mapperSource_.clear();
        // A "change mode" button mapped in Baton Desktop's profile.
        if (const int request = mapper_.TakeModeRequest(); request && routerCfg_.linked) {
            Log(std::wstring(L"Baton Desktop asks for ") + (request == 2 ? L"keyboard & mouse" : L"PC gamepad"));
            modeReason_ = L"Baton Desktop: Change mode button or a player swap";
            router_.Request(router::Mode(request));
        }
        // Wait for the UI's settings (they decide whether we claim the mapper's controller).
        if (!reader_.IsOpen() && link != mapper::LinkState::HandingOver && (configured_ || now > startedAt_ + 1500)) TryOpen(now);

        bool connected = false;
        pad::Pad in{};
        if (follow_) {
            // Baton Desktop's gamepad layer is our controller. It is neutral while the
            // mapper is in its keyboard & mouse layer.
            connected = mapper_.ReadOut(in, now);
            if (connected != followConnected_) {
                followConnected_ = connected;
                Log(connected ? L"Receiving Baton Desktop's gamepad output" : L"No input from Baton Desktop (no controller there)");
            }
        } else if (reader_.IsOpen()) {
            connected = reader_.Read(in);
            if (!connected) {
                Log(activeName_ + L" disconnected; waiting for it");
                reader_.Close();
                Refresh();
            }
        }
        live_ = connected ? in : pad::Pad{};
        if (connected && !pad::Neutral(in)) inputSince_ = true;

        router::Output out = router_.Update(in, connected, now);
        if (out.headpat) ++headpats_;
        if (out.switched) {
            Log(std::wstring(L"Mode: ") + (out.mode == router::Mode::VR ? L"VR" : out.mode == router::Mode::Gamepad ? L"PC gamepad" : L"keyboard & mouse") +
                (out.cause.button == router::Router::kChord ? std::wstring(L" (shortcut: B + D-pad left held)") :
                 out.cause.button ? L" (shortcut: button bit " + std::to_wstring(BitOf(out.cause.button)) +
                                    (out.cause.press == press::Press::Double ? L", double press)" : out.cause.press == press::Press::Long ? L", long press)" : L", single press)")
                                  : L" (" + (modeReason_.empty() ? std::wstring(L"requested") : modeReason_) + L")"));
            modeReason_.clear();
            if (config_.feedback) Feedback(out.mode, now);
        }

        xklink::Frame f{};
        f.tick = now;
        f.flags = (out.vrActive ? xklink::FlagVrActive : 0) | (connected ? xklink::FlagControllerPresent : 0);
        f.headpatCount = headpats_;
        f.pad.wButtons = WORD(out.vr.buttons & 0xFFFF);
        f.pad.bLeftTrigger = out.vr.lt;
        f.pad.bRightTrigger = out.vr.rt;
        f.pad.sThumbLX = out.vr.lx; f.pad.sThumbLY = out.vr.ly;
        f.pad.sThumbRX = out.vr.rx; f.pad.sThumbRY = out.vr.ry;
        if (!follow_ && connected && reader_.HasTouchpad()) {
            // PlayStation: the touchpad becomes the two Knuckles trackpads.
            touchpad::Finger fingers[2];
            const int count = reader_.ReadTouch(fingers, 2);
            touchpad::Halves h = touchpad::Split(fingers, count, out.touchClick);
            touchDebounce_.Apply(h, now);
            lastTouch_.Apply(h, out.touchClick, now);
            if (now >= nextTouchLog_) {
                if (touchDebounce_.dropouts)
                    Log(L"Touchpad: bridged " + std::to_wstring(touchDebounce_.dropouts) +
                        L" brief finger dropouts in the last 10 s");
                touchDebounce_.dropouts = 0;
                nextTouchLog_ = now + 10000;
            }
            f.flags |= xklink::FlagTouchpad;
            if (out.vrActive) {
                if (h.touch[0]) f.flags |= xklink::FlagTouchLeft;
                if (h.touch[1]) f.flags |= xklink::FlagTouchRight;
                if (h.click[0]) f.flags |= xklink::FlagClickLeft;
                if (h.click[1]) f.flags |= xklink::FlagClickRight;
                f.touch[0] = touchpad::Pack(h.x[0]); f.touch[1] = touchpad::Pack(h.y[0]);
                f.touch[2] = touchpad::Pack(h.x[1]); f.touch[3] = touchpad::Pack(h.y[1]);
            }
        }
        publisher_.Publish(f);
        mapper_.SetHeld(reader_.IsOpen() ? active_ : std::wstring(), battery_, hidbat::Pack(reader_.BatteryPercent()));
        mapper_.Send(out.mode, out.mapper, out.mapperActive, now);

        // Rumble: mode-change pattern > VR haptics > game rumble.
        WORD low = 0, high = 0;
        if (!Pattern(now, low, high)) {
            if (out.mode == router::Mode::VR) { low = publisher_.RumbleLeft(); high = publisher_.RumbleRight(); }
            else if (out.mode == router::Mode::Gamepad) mapper_.Motors(low, high);
        }
        if (follow_) mapper_.FollowMotors(low, high);
        else if (connected) reader_.Rumble(low, high);

        if (connected && now >= nextInfo_) {
            nextInfo_ = now + 1000;
            battery_ = reader_.Battery();
            type_ = reader_.Type();
            // Extra buttons this controller has: 1 Capture / Share / Mic, 2 paddles, 4 touchpad.
            hasCapture_ = (reader_.HasButton(SDL_CONTROLLER_BUTTON_MISC1) ? 1 : 0) |
                          (reader_.HasButton(SDL_CONTROLLER_BUTTON_PADDLE1) ? 2 : 0) |
                          (reader_.HasButton(SDL_CONTROLLER_BUTTON_TOUCHPAD) ? 4 : 0);
        }
        Publish(now, link, out, connected);
    }

    // Router settings follow the saved options and whether the mapper is linked right now.
    // The PC modes need the link to Baton Desktop. If it drops for a moment (the
    // mapper restarting the link, a long busy moment), keep the current mode for up to
    // 10 s instead of falling back to VR at once: when the link returns, it continues in
    // the same mode. Only switching "PC games" off, or a link gone for 10 s, means VR.
    void ApplyRouterConfig()
    {
        router::Config rc;
        if (configured_) {
            const uint64_t t = GetTickCount64();
            const bool linkedNow = config_.integration != 0 && link_ == mapper::LinkState::Linked;
            bool keep = false;
            if (linkedNow) {
                if (linkLostAt_) Log(L"Baton Desktop link back: continuing in the same mode");
                linkLostAt_ = 0;
            } else if (config_.integration != 0 && routerCfg_.linked && (linkLostAt_ || router_.CurrentMode() != router::Mode::VR)) {
                if (!linkLostAt_) {
                    linkLostAt_ = t;
                    Log(L"Baton Desktop link interrupted; keeping the current mode for up to 10 s");
                }
                keep = t - linkLostAt_ < 10000;
                if (!keep) { modeReason_ = L"Baton Desktop link gone for 10 s"; linkLostAt_ = 0; }
            } else {
                if (config_.integration == 0 && routerCfg_.linked) modeReason_ = L"PC games switched off";
                linkLostAt_ = 0;
            }
            rc.linked = linkedNow || keep;
            rc.next = { config_.nextButton, press::Press(config_.nextPress) };
            // The B + D-pad left chord is for controllers without a Capture / Share / Mic
            // button (older Xbox controllers). Known about 1 s after the controller connects.
            rc.chord = (hasCapture_ & 1) == 0;
            rc.latchShoulders = config_.latchShoulders != 0;
            rc.swapShoulders = config_.swapShoulders != 0;
        }
        if (!SameConfig(rc, routerCfg_)) { routerCfg_ = rc; router_.Configure(rc); }
    }

    static bool SameConfig(const router::Config& a, const router::Config& b)
    {
        return a.linked == b.linked && a.next == b.next && a.chord == b.chord &&
               a.latchShoulders == b.latchShoulders && a.swapShoulders == b.swapShoulders;
    }

    void Feedback(router::Mode m, uint64_t now)
    {
        pattern_.clear();
        const WORD s = 38000;
        if (m == router::Mode::VR) pattern_ = { { s, s, 220 } };
        else if (m == router::Mode::Gamepad) pattern_ = { { s, s, 80 }, { 0, 0, 90 }, { s, s, 80 } };
        else pattern_ = { { s, s, 60 }, { 0, 0, 70 }, { s, s, 60 }, { 0, 0, 70 }, { s, s, 60 } };
        patternStart_ = now;
    }

    bool Pattern(uint64_t now, WORD& low, WORD& high)
    {
        if (pattern_.empty()) return false;
        uint64_t t = now - patternStart_;
        for (auto& seg : pattern_) {
            if (t < seg.ms) { low = seg.low; high = seg.high; return true; }
            t -= seg.ms;
        }
        pattern_.clear();
        return false;
    }

    void Publish(uint64_t now, mapper::LinkState link, const router::Output& out, bool connected)
    {
        if (now < nextStatus_) return;
        nextStatus_ = now + 16;
        XkStatus s{};
        if (fatal_) s.state = StateError;
        else if (connected) s.state = StateActive;
        else if (link == mapper::LinkState::HandingOver && !reader_.IsOpen()) s.state = StateWaitingMapper;
        else if (!active_.empty()) s.state = StateDisconnected;
        else s.state = StateNoController;

        s.mode = int32_t(out.mode);
        switch (hideState_) {
        case hidhide::State::Ready: s.hide = active_.empty() && !(follow_ && connected) ? HideNoController : HideActive; break;
        case hidhide::State::NotInstalled: s.hide = HideNotInstalled; break;
        case hidhide::State::Outdated: s.hide = HideOutdated; break;
        case hidhide::State::Inactive: s.hide = HideInactive; break;
        case hidhide::State::Inverse: s.hide = HideInverse; break;
        case hidhide::State::Busy: s.hide = HideBusy; break;
        case hidhide::State::Failed: s.hide = HideFailed; break;
        default: s.hide = HideUnknown; break;
        }
        s.mapper = link == mapper::LinkState::Linked ? MapperLinked
                 : link == mapper::LinkState::HandingOver ? MapperHandingOver
                 : link == mapper::LinkState::Running ? MapperUnlinked : MapperNotRunning;
        s.shortcutsActive = routerCfg_.linked;
        s.reserved0 = hideState_ == hidhide::State::Ready ? (hide_.SessionMode() ? 1 : 2) : 0; // hide method
        s.reserved1 = follow_ ? 2 : LinkedToMapper() ? 1 : 0; // who chooses the controller: 1/2 = Baton Desktop
        s.battery = connected ? battery_ : -1;
        s.batteryPacked = hidbat::Pack(connected ? reader_.BatteryPercent() : hidbat::Reading{});
        s.bluetooth = bluetooth_;
        s.type = connected ? type_ : 0;
        s.hasCapture = connected ? hasCapture_ : 0;
        s.driverAlive = publisher_.DriverAlive(now);
        s.mayNeedRestart = mayNeedRestart_ && hideState_ == hidhide::State::Ready && connected;
        s.mapperFlags = mapper_.Flags();
        s.gated = out.gated;
        s.deviceCount = int32_t(available_.size());
        s.buttons = live_.buttons;
        s.lt = live_.lt; s.rt = live_.rt;
        s.lx = live_.lx; s.ly = live_.ly; s.rx = live_.rx; s.ry = live_.ry;
        s.sequence = ++sequence_;
        Copy(s.name, 128, follow_ ? std::wstring(L"Baton Desktop (its gamepad layer)") : activeName_);
        Copy(s.container, 64, follow_ ? std::wstring(kMapperFeed) : active_);
        std::wstring profile, source;
        if (link != mapper::LinkState::NotRunning && mapper_.Text(profile, source)) Copy(s.profile, 64, profile);
        Copy(s.hideDetail, 160, hideDetail_);
        Copy(s.message, 256, Message(s));
        std::lock_guard<std::mutex> g(g_lock);
        g_status = s;
    }

    std::wstring Message(const XkStatus& s) const
    {
        if (fatal_) return fatalText_;
        switch (s.state) {
        case StateNoController:
            if (!probes_.empty()) return L"Several controllers found. Press any button on the one you want to use.";
            if (LinkedToMapper()) return mapperSource_.empty() ? L"Linked: choose player 1's controller in Baton Desktop."
                                                               : L"Linked: waiting for Baton Desktop's player 1 controller.";
            if (follow_) return L"Link with Baton Desktop is off, and Baton Desktop has no controller right now. Connect it there.";
            return L"Connect a controller. It is picked up automatically.";
        case StateWaitingMapper: return L"Baton Desktop is handing over the controller…";
        case StateDisconnected: return L"Waiting for " + (activeName_.empty() ? std::wstring(L"the controller") : activeName_) +
                                       L" to reconnect. Its input is paused.";
        case StateActive:
            if (s.gated) return L"Release all buttons and sticks to continue.";
            if (s.mode == 1) return L"PC gamepad mode: the controller plays desktop games.";
            if (s.mode == 2) return L"Keyboard & mouse mode.";
            if (follow_)
                return L"VR mode through Baton Desktop's gamepad layer. Baton Desktop's own shortcut switches to keyboard & mouse.";
            return L"VR mode: the controller drives your Knuckles controllers.";
        default: return L"Starting…";
        }
    }

    void Fatal(const std::wstring& text)
    {
        fatal_ = true;
        fatalText_ = text;
        XkStatus s{};
        s.state = StateError;
        Copy(s.message, 256, text);
        std::lock_guard<std::mutex> g(g_lock);
        g_status = s;
    }

    // SDL's Raw Input reader lives in a hidden window on THIS thread. Every controller
    // report arrives as a WM_INPUT message holding a Raw Input handle (a Windows "USER"
    // object). Without a message pump nothing reads those messages: Raw Input
    // controllers (Xbox pads, reWASD's virtual pad) give no input, and the handles pile
    // up until the process hits Windows' 10,000 limit after a few minutes and the UI
    // dies. So: pump messages every tick, and wake up early when one arrives.
    static void PumpMessages()
    {
        MSG msg;
        for (int i = 0; i < 2000 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++i) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    void Wait()
    {
        PumpMessages();
        if (timer_) {
            LARGE_INTEGER due;
            due.QuadPart = -LONGLONG(kTickMs) * 10000;
            if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
                // Returns on the timer or on new messages; either way the loop continues.
                MsgWaitForMultipleObjectsEx(1, &timer_, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                PumpMessages();
                return;
            }
        }
        Sleep(DWORD(kTickMs));
        PumpMessages();
    }

    void WaitForStop() { while (!g_stop.load()) { PumpMessages(); Sleep(50); } }

    void Cleanup()
    {
        // Neutral everywhere first, then let go of everything.
        xklink::Frame f{};
        f.tick = GetTickCount64();
        publisher_.Publish(f);
        if (enumPending_) enumFuture_.wait();
        // Close the controller first, THEN hand the link back (see Step).
        ClearProbe();
        reader_.Shutdown();
        mapper_.Release();
        hide_.Release();
        publisher_.Close();
        if (guard_) CloseHandle(guard_); // it exits by itself when we are gone
        if (timer_) CloseHandle(timer_);
        if (lowResTimer_) timeEndPeriod(1);
        Log(L"Engine stopped; controller visible to other apps again");
    }

    // Members ------------------------------------------------------------------
    HANDLE timer_ = nullptr, guard_ = nullptr;
    bool lowResTimer_ = false;
    xklink::Publisher publisher_;
    hidhide::Client hide_;
    hidhide::State hideState_ = hidhide::State::Unknown;
    std::wstring hideDetail_;
    std::vector<std::wstring> hideIds_;
    std::wstring hiddenContainer_;
    bool mayNeedRestart_ = false;
    sdl::Reader reader_;
    mapper::Client mapper_;
    mapper::LinkState link_ = mapper::LinkState::NotRunning;
    bool LinkedToMapper() const { return link_ == mapper::LinkState::Linked || link_ == mapper::LinkState::HandingOver; }
    std::wstring mapperSource_;         // linked: Baton Desktop's player 1 controller
    uint64_t nextSourceCheck_ = 0;
    bool follow_ = false;               // link off: Baton Desktop keeps its controller and feeds us
    bool followConnected_ = false;
    touchpad::LastTouch lastTouch_;   // PlayStation touchpad: half touched last
    touchpad::Debounce touchDebounce_; // PlayStation touchpad: bridges brief finger dropouts
    uint64_t nextTouchLog_ = 0;
    router::Router router_;
    router::Config routerCfg_;
    XkConfig config_{ 0, pad::Capture, int32_t(press::Press::Single), 1, 1, 1 };
    bool configured_ = false;
    std::vector<devices::Controller> controllers_;
    std::vector<Available> available_;
    std::wstring active_, activeName_, saved_;
    bool bluetooth_ = false;
    int hasCapture_ = 0;
    uint64_t linkLostAt_ = 0;          // when the link to Baton Desktop dropped (0 = linked)
    std::wstring modeReason_;          // why the next mode change happens (log)
    int battery_ = -1, type_ = 0;
    pad::Pad live_{};
    bool inputSince_ = false;
    uint32_t headpats_ = 0, sequence_ = 0;
    std::vector<Segment> pattern_;
    uint64_t startedAt_ = 0, nextHideCheck_ = 0, nextAliveLog_ = 0;
    uint64_t patternStart_ = 0, nextRefresh_ = 0, nextOpenTry_ = 0, nextInfo_ = 0, nextStatus_ = 0, nextHideRetry_ = 0;
    bool fatal_ = false;
    std::wstring fatalText_;
};

// Native crash report: written to input.log, then Windows / .NET handle the crash as
// usual. Module + offset can be looked up in the linker map (BatonVRInput.map).
LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info)
{
    if (info && info->ExceptionRecord) {
        const void* address = info->ExceptionRecord->ExceptionAddress;
        HMODULE module = nullptr;
        wchar_t name[MAX_PATH] = L"?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(address), &module))
            GetModuleFileNameW(module, name, MAX_PATH);
        wchar_t text[600];
        swprintf_s(text, L"CRASH: exception 0x%08lX in %ls at offset 0x%llX (thread %lu)",
                   info->ExceptionRecord->ExceptionCode, name,
                   (unsigned long long)(reinterpret_cast<const char*>(address) - reinterpret_cast<const char*>(module)),
                   GetCurrentThreadId());
        Log(text);
    }
    return g_previousFilter ? g_previousFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}

DWORD WINAPI ThreadMain(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    // A C++ exception must never escape this thread: that would end the whole app
    // (and with it the VR controllers). Log it and start the engine again.
    while (!g_stop.load()) {
        try {
            Engine engine;
            const int result = engine.Run();
            if (g_stop.load() || result != 0) return DWORD(result);
        } catch (const std::exception& e) {
            Log(L"ERROR: engine stopped by an exception: " + sdl::Wide(e.what()) + L"; restarting it");
        } catch (...) {
            Log(L"ERROR: engine stopped by an unknown exception; restarting it");
        }
        Sleep(1000);
    }
    return 0;
}

void Post(Command c)
{
    std::lock_guard<std::mutex> g(g_lock);
    g_commands.push_back(std::move(c));
}

} // namespace

// ── C API ─────────────────────────────────────────────────────────────────────
XK_API int __cdecl XkStart()
{
    if (g_thread) {
        if (WaitForSingleObject(g_thread, 0) == WAIT_TIMEOUT) return 1;
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    g_stop = false;
    static bool filterSet = false;
    if (!filterSet) { g_previousFilter = SetUnhandledExceptionFilter(CrashFilter); filterSet = true; }
    g_thread = CreateThread(nullptr, 0, ThreadMain, nullptr, 0, nullptr);
    return g_thread ? 1 : 0;
}

XK_API void __cdecl XkStop()
{
    if (!g_thread) return;
    g_stop = true;
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = nullptr;
}

XK_API void __cdecl XkConfigure(const XkConfig* config)
{
    if (!config) return;
    Command c{ Command::Configure };
    c.config = *config;
    Post(c);
}

XK_API int __cdecl XkGetStatus(XkStatus* out)
{
    if (!out) return 0;
    std::lock_guard<std::mutex> g(g_lock);
    *out = g_status;
    return 1;
}

// Rows: container \t name \t bluetooth(0/1) \t virtual(0/1) \n
XK_API int __cdecl XkGetControllers(wchar_t* buffer, int capacity)
{
    if (!buffer || capacity <= 0) return 0;
    std::wstring text;
    {
        std::lock_guard<std::mutex> g(g_lock);
        for (auto& a : g_available)
            text += a.container + L"\t" + a.name + L"\t" + (a.bluetooth ? L"1" : L"0") + L"\t" +
                    (a.kind == devices::Kind::Physical ? L"0" : L"1") + L"\n";
    }
    if (int(text.size()) >= capacity) return 0;
    wcscpy_s(buffer, size_t(capacity), text.c_str());
    return 1;
}

XK_API int __cdecl XkGetLog(wchar_t* buffer, int capacity)
{
    if (!buffer || capacity <= 0) return 0;
    std::wstring text;
    {
        std::lock_guard<std::mutex> g(g_lock);
        for (auto& l : g_log) text += l + L"\r\n";
    }
    if (int(text.size()) >= capacity) text = text.substr(text.size() - size_t(capacity) + 1);
    wcscpy_s(buffer, size_t(capacity), text.c_str());
    return 1;
}

XK_API void __cdecl XkSelectController(const wchar_t* container)
{
    if (!container) return;
    Command c{ Command::Select };
    c.text = container;
    Post(c);
}

XK_API void __cdecl XkSetMode(int mode) { Command c{ Command::SetMode }; c.value = mode; Post(c); }
XK_API void __cdecl XkReconnectVirtual() { Post(Command{ Command::ReconnectVirtual }); }
XK_API void __cdecl XkReopen() { Post(Command{ Command::Reopen }); }
XK_API void __cdecl XkRetryHiding() { Post(Command{ Command::RetryHide }); }
XK_API void __cdecl XkActivateHiding() { Post(Command{ Command::ActivateHide }); }

// Instance ids of the active controller (newline separated), for the elevated restart.
XK_API int __cdecl XkGetActiveDeviceIds(wchar_t* buffer, int capacity)
{
    if (!buffer || capacity <= 0) return 0;
    std::wstring container;
    { std::lock_guard<std::mutex> g(g_lock); container = g_status.container; }
    std::wstring text;
    for (auto& c : devices::Enumerate())
        if (hidhide::Equal(c.container, container))
            for (auto& id : c.ids) text += id + L"\n";
    if (text.empty() || int(text.size()) >= capacity) return 0;
    wcscpy_s(buffer, size_t(capacity), text.c_str());
    return 1;
}

// Runs in a separate, elevated BatonVR.exe --restart-controller process.
XK_API int __cdecl XkRestartDevices(const wchar_t* ids, wchar_t* error, int capacity)
{
    if (!ids) return 0;
    std::vector<std::wstring> list;
    std::wstring s = ids, cur;
    for (wchar_t ch : s) {
        if (ch == L'\n' || ch == L'\r') { if (!cur.empty()) list.push_back(cur); cur.clear(); }
        else cur += ch;
    }
    if (!cur.empty()) list.push_back(cur);
    // Only ever restart nodes that belong to a physical game controller.
    std::vector<std::wstring> known;
    for (auto& c : devices::Enumerate()) known.insert(known.end(), c.ids.begin(), c.ids.end());
    for (auto& id : list) if (!hidhide::Contains(known, id)) {
        if (error && capacity > 0) wcsncpy_s(error, size_t(capacity), L"Not a connected game controller", _TRUNCATE);
        return 0;
    }
    std::wstring detail;
    const bool ok = !list.empty() && devices::Restart(list, detail);
    if (error && capacity > 0) wcsncpy_s(error, size_t(capacity), detail.c_str(), _TRUNCATE);
    return ok ? 1 : 0;
}

// rundll32 entry point for the classic-mode crash guard:
//   rundll32.exe "<path>\BatonVRInput.dll",XkGuard <pid of BatonVR>
// Waits for that process to end, then removes the HidHide entries it journaled.
// After a clean exit the journal is already empty and this does nothing.
XK_API void CALLBACK XkGuardW(HWND, HINSTANCE, LPWSTR args, int)
{
    const DWORD pid = args ? wcstoul(args, nullptr, 10) : 0;
    if (!pid) return;
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!parent) return;
    WaitForSingleObject(parent, INFINITE);
    CloseHandle(parent);
    hidhide::Client client;
    for (int i = 0; i < 40 && !client.RecoverJournal(pid); ++i) Sleep(250); // HidHide may be busy briefly
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
