#pragma once
// Controller battery as a percentage, for the controllers that report one. SDL 2 only gives
// empty / low / medium / full, so this reads the same input reports itself:
//   DualSense, DualSense Edge   USB report 0x01, Bluetooth 0x31     0-10 -> 5-100 % (10 % steps)
//   DualShock 4                 USB report 0x01, Bluetooth 0x11-19  0-10 -> 5-100 % (10 % steps)
//   Switch protocol: Pro Controller; 8BitDo and others in Switch mode. Full reports 0x30,
//   0x31, 0x21 only (Baton Desktop / Baton VR turn them on over Bluetooth)
//                                                                   0-8 -> 0-100 % (25 % steps)
// The Reader opens its own read-only handle to the controller's HID device (Windows gives
// every open handle its own copy of the input reports) and reads one fresh report every
// 2 s on a worker thread. It never writes to the controller.
// Bluetooth devices whose battery Windows knows (Settings shows it) also give it through
// the device property {104EA319-6EE2-4701-BD47-8DDBF425BBE5} 2; read every 30 s as well.
//
// IDENTICAL COPY in both source trees (Baton Desktop and Baton VR).
#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cfgmgr32.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _MSC_VER
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "cfgmgr32.lib")
#endif

namespace hidbat {

enum class Kind { None, DualShock4, DualSense, Switch };

struct Reading {
    int percent = -1;        // 0..100, -1 unknown
    bool charging = false;   // charging, or full while on the cable
    bool cable = false;      // on a USB cable
};

// Packs a reading into one value (percent in bits 0-7, 0xFF unknown; bit 8 charging; bit 9
// cable) and back, for atomics and the link to the other app.
inline uint32_t Pack(const Reading& r)
{
    const uint32_t p = r.percent >= 0 && r.percent <= 100 ? uint32_t(r.percent) : 0xFFu;
    return p | (r.charging ? 0x100u : 0) | (r.cable ? 0x200u : 0);
}
inline Reading Unpack(uint32_t v)
{
    Reading r;
    const uint32_t p = v & 0xFF;
    r.percent = p <= 100 ? int(p) : -1;
    r.charging = (v & 0x100) != 0;
    r.cable = (v & 0x200) != 0;
    return r;
}

inline int Clamp100(int v) { return v < 0 ? 0 : v > 100 ? 100 : v; }

// One input report (report ID first; Windows pads it to the device's longest report).
// bluetooth: over Bluetooth report 0x01 is the short "simple" report, without a battery.
// false: this report carries no battery level.
inline bool Parse(Kind kind, const uint8_t* r, size_t n, Reading& out, bool bluetooth = false)
{
    if (!r || n < 3) return false;
    switch (kind) {
    case Kind::DualShock4: {
        uint8_t b;
        if (r[0] == 0x01 && n == 64 && !bluetooth) {   // USB, full report (64 bytes; 10 = simple)
            if (r[31] & 0x04) return false;            // wireless adapter without a controller
            b = r[30];
        } else if (r[0] >= 0x11 && r[0] <= 0x19 && n >= 33) {
            b = r[32];                                 // Bluetooth
        } else return false;
        const int level = b & 0x0F;
        out.cable = (b & 0x10) != 0;
        if (out.cable && level == 11) { out.percent = 100; out.charging = true; }
        else if (level <= 10) { out.percent = Clamp100(level * 10 + 5); out.charging = out.cable; }
        else return false;
        return true;
    }
    case Kind::DualSense: {
        uint8_t b, connect;
        if (r[0] == 0x01 && n == 64 && !bluetooth) { b = r[53]; connect = r[54]; }   // USB
        else if (r[0] == 0x31 && n >= 56) { b = r[54]; connect = r[55]; }   // Bluetooth
        else return false;
        const int status = (b >> 4) & 0x0F, level = b & 0x0F;
        if (status > 2 || level > 10) return false;
        out.percent = status == 2 ? 100 : Clamp100(level * 10 + 5);
        out.charging = status == 1 || status == 2;
        out.cable = (connect & 0x08) != 0 || out.charging;
        return true;
    }
    case Kind::Switch: {
        if (r[0] != 0x30 && r[0] != 0x31 && r[0] != 0x21) return false;   // 0x3F (simple) has none
        const uint8_t b = r[2];
        const int level = (b & 0xE0) >> 4;                                  // 0, 2, 4, 6, 8
        if (level > 8) return false;
        out.percent = Clamp100((level * 100 + 4) / 8);
        out.charging = (b & 0x10) != 0;
        out.cable = (b & 0x01) != 0;
        return true;
    }
    default:
        return false;
    }
}

// Windows' own battery value for a Bluetooth device (0..100, -1 unknown): the property on
// any device node of the controller's container (its Settings page shows the same value).
inline int WindowsBatteryPercent(const std::wstring& container)
{
    if (container.empty()) return -1;
    static const DEVPROPKEY kBattery = { { 0x104EA319, 0x6EE2, 0x4701, { 0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5 } }, 2 };
    // DEVPKEY_Device_ContainerId (spelled out: devpkey.h may be included elsewhere with INITGUID).
    static const DEVPROPKEY kContainer = { { 0x8C7ED206, 0x3F8A, 0x4827, { 0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C } }, 2 };
    ULONG len = 0;
    if (CM_Get_Device_ID_List_SizeW(&len, nullptr, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS || len == 0) return -1;
    std::vector<wchar_t> ids(len);
    if (CM_Get_Device_ID_ListW(nullptr, ids.data(), len, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS) return -1;
    for (const wchar_t* id = ids.data(); *id; id += wcslen(id) + 1) {
        DEVINST inst = 0;
        if (CM_Locate_DevNodeW(&inst, const_cast<DEVINSTID_W>(id), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;
        GUID guid{}; DEVPROPTYPE type = 0; ULONG size = sizeof(guid);
        if (CM_Get_DevNode_PropertyW(inst, &kContainer, &type, reinterpret_cast<PBYTE>(&guid), &size, 0) != CR_SUCCESS ||
            type != DEVPROP_TYPE_GUID) continue;
        wchar_t text[64] = {};
        if (!StringFromGUID2(guid, text, 64) || _wcsicmp(text, container.c_str()) != 0) continue;
        BYTE value = 0; size = sizeof(value); type = 0;
        if (CM_Get_DevNode_PropertyW(inst, &kBattery, &type, &value, &size, 0) == CR_SUCCESS && type == DEVPROP_TYPE_BYTE && value <= 100)
            return int(value);
    }
    return -1;
}

class Reader {
public:
    ~Reader() { Stop(); }

    // hidPath: the controller's HID device path (SDL's path); kind: which reports to read.
    // container: its container id (Windows' Bluetooth battery value); bluetooth: ask Windows.
    void Start(const std::wstring& hidPath, Kind kind, const std::wstring& container, bool bluetooth)
    {
        Stop();
        value_ = Pack(Reading{});
        if (kind == Kind::None && !bluetooth) return;
        stop_ = false;
        wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!wake_) return;
        worker_ = std::thread([this, hidPath, kind, container, bluetooth] { Run(hidPath, kind, container, bluetooth); });
    }

    void Stop()
    {
        if (worker_.joinable()) {
            stop_ = true;
            SetEvent(wake_);
            worker_.join();
        }
        if (wake_) { CloseHandle(wake_); wake_ = nullptr; }
        value_ = Pack(Reading{});
        source_ = 0;
    }

    Reading Get() const { return Unpack(value_.load()); }
    // Where the percentage comes from (log): 0 none, 1 the controller's reports, 2 Windows.
    int Source() const { return source_.load(); }

private:
    void Run(std::wstring path, Kind kind, std::wstring container, bool bluetooth)
    {
        HANDLE h = INVALID_HANDLE_VALUE;
        size_t length = 0;
        if (kind != Kind::None && !path.empty() && path.rfind(L"\\\\", 0) == 0) {
            h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                PHIDP_PREPARSED_DATA pre = nullptr;
                HIDP_CAPS caps{};
                if (HidD_GetPreparsedData(h, &pre)) {
                    if (HidP_GetCaps(pre, &caps) == HIDP_STATUS_SUCCESS) length = caps.InputReportByteLength;
                    HidD_FreePreparsedData(pre);
                }
                if (length < 3) length = 128;
            }
        }
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::vector<uint8_t> buffer(length ? length : 1);
        uint64_t nextWindows = 0;
        int failures = 0;
        while (!stop_) {
            Reading reading;
            bool fromReport = false;
            if (h != INVALID_HANDLE_VALUE && done) {
                // A fresh report, not an old one waiting in the queue.
                HidD_FlushQueue(h);
                for (int attempt = 0; attempt < 8 && !fromReport && !stop_; ++attempt) {
                    OVERLAPPED ov{};
                    ov.hEvent = done;
                    ResetEvent(done);
                    DWORD got = 0;
                    BOOL ok = ReadFile(h, buffer.data(), DWORD(buffer.size()), nullptr, &ov);
                    if (!ok && GetLastError() == ERROR_IO_PENDING) {
                        HANDLE waits[2] = { done, wake_ };
                        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 300);
                        if (w != WAIT_OBJECT_0) {
                            // No report within 300 ms (or stopping): not an error.
                            CancelIoEx(h, &ov);
                            GetOverlappedResult(h, &ov, &got, TRUE);
                            break;
                        }
                        ok = GetOverlappedResult(h, &ov, &got, FALSE);
                    } else if (ok) {
                        ok = GetOverlappedResult(h, &ov, &got, FALSE);
                    }
                    // The device went away or refuses reads: stop trying after a few.
                    if (!ok) { if (++failures > 5) { CloseHandle(h); h = INVALID_HANDLE_VALUE; } break; }
                    failures = 0;
                    fromReport = Parse(kind, buffer.data(), got, reading, bluetooth);
                }
            }
            if (fromReport) {
                value_ = Pack(reading);
                source_ = 1;
            } else if (bluetooth) {
                const uint64_t now = GetTickCount64();
                if (now >= nextWindows) {
                    nextWindows = now + 30000;
                    const int percent = WindowsBatteryPercent(container);
                    if (percent >= 0) {
                        Reading w; w.percent = percent;
                        value_ = Pack(w);
                        source_ = 2;
                    } else if (source_ == 2) {
                        value_ = Pack(Reading{});
                        source_ = 0;
                    }
                }
            }
            WaitForSingleObject(wake_, 2000);
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (done) CloseHandle(done);
    }

    std::thread worker_;
    std::atomic<bool> stop_{ false };
    HANDLE wake_ = nullptr;
    std::atomic<uint32_t> value_{ 0xFF };
    std::atomic<int> source_{ 0 };
};

} // namespace hidbat
