#include <openvr_driver.h>
#include <string_view>
#include "provider.h"

static BatonVRProvider g_provider;

// Entry point that SteamVR calls when loading the driver DLL.
// Returns the provider for the server driver interface, or nullptr
// with an error code for any interface SteamVR asks for that we do not implement.
extern "C" __declspec(dllexport)
void* HmdDriverFactory(const char* pInterfaceName, int* pReturnCode) {
    if (std::string_view(pInterfaceName) == vr::IServerTrackedDeviceProvider_Version)
        return &g_provider;

    if (pReturnCode)
        *pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
