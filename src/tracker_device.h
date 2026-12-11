#pragma once
#include <openvr_driver.h>
#include <atomic>
#include <string>

// A minimal virtual tracked device that registers as a SteamVR generic tracker
// (waist / chest / feet). Unlike ControllerDevice it has no input components,
// no skeleton, no haptics -- a tracker only needs to report a pose. Positions
// are driven by the provider (from stick input, relative to the HMD) and VR
// apps such as VRChat run their own full-body IK from these, solving the knees,
// elbows and spine themselves. So we deliberately provide ONLY the three
// user-controlled trackers and let the app's IK do the rest.
class TrackerDevice : public vr::ITrackedDeviceServerDriver {
public:
    // role: SteamVR tracker role string, e.g. "vive_tracker_waist".
    // serial: unique serial for this device.
    TrackerDevice(const std::string& serial, const std::string& role);

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override { m_objectId = vr::k_unTrackedDeviceIndexInvalid; }
    void EnterStandby() override {}
    void* GetComponent(const char*) override { return nullptr; }
    void DebugRequest(const char*, char* buf, uint32_t size) override { if (size) buf[0] = 0; }
    vr::DriverPose_t GetPose() override;

    // Provider drives these. Position is absolute world (tracking) space.
    void SetTargetPosition(double x, double y, double z);
    void SetTargetRotation(const vr::HmdQuaternion_t& q) { m_qx = q.x; m_qy = q.y; m_qz = q.z; m_qw = q.w; }
    void SetTargetEuler(double yaw, double pitch, double roll); // radians
    void SetConnected(bool c) { m_connected.store(c); }
    // False until the headset has tracked once: connected, but no pose yet ("not tracking").
    void SetTracking(bool t) { m_tracking.store(t); }

    void SubmitPose();               // push current pose to vrserver
    uint32_t GetObjectId() const { return m_objectId; }

private:
    std::string m_serial;
    std::string m_role;
    uint32_t    m_objectId = vr::k_unTrackedDeviceIndexInvalid;
    vr::PropertyContainerHandle_t m_props = 0;

    std::atomic<double> m_x{0.0}, m_y{0.0}, m_z{0.0};
    std::atomic<double> m_qx{0.0}, m_qy{0.0}, m_qz{0.0}, m_qw{1.0};
    std::atomic<bool>   m_connected{false};
    std::atomic<bool>   m_tracking{false};
};
