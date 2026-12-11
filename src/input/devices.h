#pragma once
// Physical game-controller discovery with Windows SetupAPI.
//
// One controller can expose several device nodes (a HID game-pad collection, an XUSB
// node for XInput, a Bluetooth HID node, ...). They share a Windows "container id",
// so we group by container and hide every game-controller node of the container.
// Virtual controllers (ViGEm, vJoy, anything rooted under ROOT\) are never listed: we
// must never capture the Baton Desktop's own virtual pad.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <objbase.h>
extern "C" {
#include <hidsdi.h>
#include <hidpi.h>
}
#include <string>
#include <vector>
#include <map>
#include <cwctype>
#include "hidhide.h"

#ifdef _MSC_VER
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "hid.lib")
#endif

namespace devices {

enum class Kind { Physical = 0, Virtual = 1, ViGEm = 2 };

struct Controller {
    std::wstring container;            // container id GUID string, the stable identity
    std::wstring name;
    std::vector<std::wstring> ids;     // device instance ids to hide (and restart)
    std::vector<std::wstring> paths;   // interface paths, matched against SDL's paths
    USHORT vid = 0, pid = 0;
    bool bluetooth = false;
    Kind kind = Kind::Physical;
    std::wstring chain;
};

inline std::wstring Upper(std::wstring s) { for (auto& c : s) c = wchar_t(towupper(c)); return s; }

// \\?\ and \??\ prefixes and letter case differ between APIs.
inline std::wstring NormalizePath(const std::wstring& p)
{
    std::wstring s = Upper(p);
    if (s.rfind(L"\\??\\", 0) == 0) s[1] = L'\\';
    return s;
}

// Walks up the device tree to tell real hardware (anything below a PCI / ACPI host
// controller: USB and Bluetooth pads) from software controllers (reWASD, DS4Windows,
// Baton Desktop...). ViGEm pads are reported separately: Baton Desktop's own
// virtual pad is one of them, and we must never capture it.
struct Origin {
    Kind kind = Kind::Virtual;
    bool bluetooth = false;
    bool steamVirtual = false; // Steam Input's own virtual gamepad: never ours to take
    std::wstring virtualKey; // identity for software pads (they share a null container id)
    std::wstring chain;      // device tree path, for diagnostics
};

inline Origin Classify(DEVINST dev)
{
    Origin o;
    std::vector<std::wstring> chain;
    bool hardware = false, vigem = false;
    for (int i = 0; i < 32; ++i) {
        wchar_t id[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(dev, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) break;
        const std::wstring s = Upper(id);
        chain.push_back(id);
        o.chain += (o.chain.empty() ? L"" : L" < ") + std::wstring(id);
        if (s.find(L"VID_28DE&PID_11FF") != std::wstring::npos) o.steamVirtual = true;
        wchar_t service[128]{};
        ULONG size = sizeof(service) - sizeof(wchar_t);
        if (CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_SERVICE, nullptr, service, &size, 0) == CR_SUCCESS &&
            _wcsicmp(service, L"ViGEmBus") == 0) vigem = true;
        if (s.find(L"VIGEM") != std::wstring::npos || s.find(L"NEFARIUS") != std::wstring::npos) vigem = true;
        if (s.rfind(L"PCI\\", 0) == 0 || s.rfind(L"ACPI\\", 0) == 0 || s.rfind(L"USB\\ROOT_HUB", 0) == 0) hardware = true;
        if (s.rfind(L"BTHENUM\\", 0) == 0 || s.rfind(L"BTHLEDEVICE\\", 0) == 0 ||
            s.find(L"{00001124-0000-1000-8000-00805F9B34FB}") != std::wstring::npos) o.bluetooth = true;
        DEVINST parent;
        if (CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) break;
        dev = parent;
    }
    if (vigem) o.kind = Kind::ViGEm;
    else if (hardware) o.kind = Kind::Physical;
    else o.kind = Kind::Virtual;
    if (o.kind != Kind::Physical && !chain.empty()) {
        // The software pad's own node: the direct child of the first root-enumerated
        // (bus) node, so two pads on one virtual bus stay separate.
        size_t bus = chain.size();
        for (size_t i = 0; i < chain.size(); ++i)
            if (Upper(chain[i]).rfind(L"ROOT\\", 0) == 0) { bus = i; break; }
        o.virtualKey = Upper(chain[bus > 0 ? bus - 1 : 0]);
    }
    return o;
}

inline std::wstring RegistryString(HDEVINFO set, SP_DEVINFO_DATA& d, DWORD prop)
{
    wchar_t b[512]{};
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &d, prop, &type, reinterpret_cast<BYTE*>(b), sizeof(b) - sizeof(wchar_t), nullptr))
        return L"";
    return b;
}

inline std::vector<Controller> Enumerate()
{
    GUID hidGuid{};
    HidD_GetHidGuid(&hidGuid);
    // GUID_DEVINTERFACE_XUSB: the interface XInput opens for wired/receiver Xbox pads.
    const GUID xusbGuid = { 0xEC87F1E3, 0xC13B, 0x4100, { 0xB5, 0xF7, 0x8B, 0x84, 0xD5, 0x42, 0x60, 0xCB } };

    std::map<std::wstring, Controller> groups;
    for (int kind = 0; kind < 2; ++kind) {
        const GUID& guid = kind == 0 ? hidGuid : xusbGuid;
        HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (set == INVALID_HANDLE_VALUE) continue;
        for (DWORD i = 0;; ++i) {
            SP_DEVICE_INTERFACE_DATA face{ sizeof(face) };
            if (!SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &face)) break;
            DWORD bytes = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &face, nullptr, 0, &bytes, nullptr);
            if (!bytes) continue;
            std::vector<BYTE> buf(bytes);
            auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            detail->cbSize = sizeof(*detail);
            SP_DEVINFO_DATA dev{ sizeof(dev) };
            if (!SetupDiGetDeviceInterfaceDetailW(set, &face, detail, bytes, nullptr, &dev)) continue;
            const Origin origin = Classify(dev.DevInst);

            wchar_t instance[MAX_DEVICE_ID_LEN]{};
            if (!SetupDiGetDeviceInstanceIdW(set, &dev, instance, MAX_DEVICE_ID_LEN, nullptr)) continue;

            USHORT vid = 0, pid = 0;
            bool gamepad = kind == 1;
            if (kind == 0) {
                // Only HID collections that are joysticks / game pads (usage page 1, usage 4 or 5).
                HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h == INVALID_HANDLE_VALUE) continue;
                HIDD_ATTRIBUTES attr{ sizeof(attr) };
                if (HidD_GetAttributes(h, &attr)) { vid = attr.VendorID; pid = attr.ProductID; }
                PHIDP_PREPARSED_DATA pp = nullptr;
                HIDP_CAPS caps{};
                if (HidD_GetPreparsedData(h, &pp)) {
                    gamepad = HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 1 &&
                              (caps.Usage == 4 || caps.Usage == 5);
                    HidD_FreePreparsedData(pp);
                }
                CloseHandle(h);
            } else {
                const std::wstring s = Upper(instance);
                unsigned v = 0, p = 0;
                const size_t a = s.find(L"VID_"), b = s.find(L"PID_");
                if (a != std::wstring::npos) swscanf_s(s.c_str() + a + 4, L"%4x", &v);
                if (b != std::wstring::npos) swscanf_s(s.c_str() + b + 4, L"%4x", &p);
                vid = USHORT(v); pid = USHORT(p);
            }
            if (!gamepad) continue;

            std::wstring key = origin.kind == Kind::Physical ? std::wstring(instance) : origin.virtualKey;
            GUID container{};
            DEVPROPTYPE type = 0;
            // {00000000-0000-0000-FFFF-FFFFFFFFFFFF} is the shared "no container" id of
            // software devices; only real hardware gets a meaningful one.
            const GUID none = { 0x00000000, 0x0000, 0x0000, { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } };
            if (origin.kind == Kind::Physical &&
                SetupDiGetDevicePropertyW(set, &dev, &DEVPKEY_Device_ContainerId, &type,
                                          reinterpret_cast<BYTE*>(&container), sizeof(container), nullptr, 0) &&
                container != GUID{} && container != none) {
                wchar_t text[64];
                if (StringFromGUID2(container, text, 64)) key = text;
            }

            if (origin.steamVirtual) continue; // Steam Input's output pad mirrors the real one

            Controller& c = groups[Upper(key)];
            c.container = Upper(key);
            c.kind = origin.kind;
            if (c.chain.empty()) c.chain = origin.chain;
            c.bluetooth = c.bluetooth || origin.bluetooth;
            if (!hidhide::Contains(c.ids, instance)) c.ids.emplace_back(instance);
            c.paths.emplace_back(NormalizePath(detail->DevicePath));
            if (vid && !c.vid) { c.vid = vid; c.pid = pid; }
            if (c.name.empty() || kind == 1) {
                std::wstring name = RegistryString(set, dev, SPDRP_FRIENDLYNAME);
                if (name.empty()) name = RegistryString(set, dev, SPDRP_DEVICEDESC);
                if (!name.empty()) c.name = name;
            }
        }
        SetupDiDestroyDeviceInfoList(set);
    }

    std::vector<Controller> out;
    for (auto& kv : groups) out.push_back(kv.second);
    return out;
}

inline const Controller* FindByPath(const std::vector<Controller>& list, const std::wstring& path)
{
    const std::wstring p = NormalizePath(path);
    for (auto& c : list)
        for (auto& q : c.paths)
            if (q == p) return &c;
    return nullptr;
}

// Restarts device nodes so applications that opened them before they were hidden
// (Steam, games) lose their handles. Requires administrator rights.
inline bool Restart(const std::vector<std::wstring>& ids, std::wstring& detail)
{
    bool ok = true;
    for (auto& id : ids) {
        HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        if (set == INVALID_HANDLE_VALUE) { ok = false; continue; }
        SP_DEVINFO_DATA dev{ sizeof(dev) };
        if (SetupDiOpenDeviceInfoW(set, id.c_str(), nullptr, 0, &dev)) {
            SP_PROPCHANGE_PARAMS p{};
            p.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
            p.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
            p.StateChange = DICS_PROPCHANGE;
            p.Scope = DICS_FLAG_CONFIGSPECIFIC;
            p.HwProfile = 0;
            if (!SetupDiSetClassInstallParamsW(set, &dev, &p.ClassInstallHeader, sizeof(p)) ||
                !SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &dev)) {
                detail = L"Windows could not restart the controller (error " + std::to_wstring(GetLastError()) + L")";
                ok = false;
            } else {
                // A program that keeps the controller open (often the game itself) makes
                // Windows postpone the restart until the PC restarts: it "succeeds" but
                // nothing happened. Report that instead of pretending it worked.
                SP_DEVINSTALL_PARAMS_W ip{};
                ip.cbSize = sizeof(ip);
                if (SetupDiGetDeviceInstallParamsW(set, &dev, &ip) && (ip.Flags & (DI_NEEDRESTART | DI_NEEDREBOOT))) {
                    detail = L"Another program (often the game itself) keeps the real controller open, so Windows "
                             L"could not restart it. Switch the controller off and on (or close the game first): it "
                             L"stays hidden, so afterwards only the virtual controller is seen.";
                    ok = false;
                }
            }
        } else {
            ok = false;
            detail = L"Controller not found; reconnect it instead";
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    return ok;
}

} // namespace devices
