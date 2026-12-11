#include "tracker_device.h"
#include <cstring>
#include <cmath>

TrackerDevice::TrackerDevice(const std::string& serial, const std::string& role)
    : m_serial(serial), m_role(role) {}

vr::EVRInitError TrackerDevice::Activate(uint32_t objectId) {
    m_objectId = objectId;
    m_props = vr::VRProperties()->TrackedDeviceToPropertyContainer(objectId);
    auto* P = vr::VRProperties();

    // Present as a Vive tracker so SteamVR/VRChat treat it as full-body input.
    P->SetStringProperty(m_props, vr::Prop_ModelNumber_String, "Baton VR Tracker");
    P->SetStringProperty(m_props, vr::Prop_SerialNumber_String, m_serial.c_str());
    P->SetStringProperty(m_props, vr::Prop_RenderModelName_String, "{htc}vr_tracker_vive_1_0");
    P->SetStringProperty(m_props, vr::Prop_ManufacturerName_String, "HTC");
    P->SetStringProperty(m_props, vr::Prop_TrackingSystemName_String, "lighthouse");
    P->SetInt32Property(m_props, vr::Prop_DeviceClass_Int32, vr::TrackedDeviceClass_GenericTracker);
    P->SetBoolProperty(m_props, vr::Prop_Identifiable_Bool, false);
    P->SetBoolProperty(m_props, vr::Prop_WillDriftInYaw_Bool, false);
    P->SetBoolProperty(m_props, vr::Prop_DeviceIsWireless_Bool, true);
    P->SetBoolProperty(m_props, vr::Prop_DeviceIsCharging_Bool, false);
    P->SetBoolProperty(m_props, vr::Prop_NeverTracked_Bool, false);
    P->SetFloatProperty(m_props, vr::Prop_DeviceBatteryPercentage_Float, 1.f);
    P->SetInt32Property(m_props, vr::Prop_ControllerRoleHint_Int32, vr::TrackedControllerRole_Invalid);

    // CRITICAL for role assignment: the controller TYPE must be the generic
    // "vive_tracker" -- this is what makes SteamVR treat the device as a
    // role-assignable body tracker (matching real Vive trackers). The specific
    // body part is NOT the controller type; it is a separate role. A type such
    // as "vive_tracker_waist" is not a controller type SteamVR recognises, and
    // the device falls back to the "Disabled" role.
    P->SetStringProperty(m_props, vr::Prop_ControllerType_String, "vive_tracker");
    P->SetStringProperty(m_props, vr::Prop_ResourceRoot_String, "htc");
    P->SetStringProperty(m_props, vr::Prop_InputProfilePath_String,
        "{htc}/input/vive_tracker_profile.json");

    // Registered device type: SteamVR keys the trackers settings entry by this
    // string. It MUST match the key we write below (/devices/<driver>/<serial>)
    // or the role write won't attach to this device, and the tracker stays
    // Disabled until it is assigned by hand.
    std::string regType = std::string("baton_vr/") + m_serial;
    P->SetStringProperty(m_props, vr::Prop_RegisteredDeviceType_String, regType.c_str());

    // Publish the intended body-part role. m_role is a SteamVR tracker role
    // string such as "TrackerRole_Waist" / "TrackerRole_Chest" /
    // "TrackerRole_LeftFoot" / "TrackerRole_RightFoot".
    P->SetStringProperty(m_props, vr::Prop_ModeLabel_String, m_role.c_str());
    P->SetStringProperty(m_props, vr::Prop_ControllerType_String, "vive_tracker");

    // THE role-assignment mechanism (per OpenVR driver docs): tracker roles
    // live in steamvr.vrsettings under the "trackers" section, keyed by
    //   /devices/<registered_device_type>
    // which is /devices/baton_vr/<serial> -- matching Prop_RegisteredDevice
    // Type_String set above. Writing it here via IVRSettings assigns the role
    // from the driver so the tracker is NOT left Disabled. SteamVR remembers it
    // by this key thereafter.
    {
        vr::EVRSettingsError se = vr::VRSettingsError_None;
        std::string key = std::string("/devices/baton_vr/") + m_serial;
        vr::VRSettings()->SetString(vr::k_pch_Trackers_Section,
                                    key.c_str(), m_role.c_str(), &se);
    }

    return vr::VRInitError_None;
}

void TrackerDevice::SetTargetPosition(double x, double y, double z) {
    m_x.store(x); m_y.store(y); m_z.store(z);
}

void TrackerDevice::SetTargetEuler(double yaw, double pitch, double roll) {
    // ZYX-ish: build quaternion from yaw(Y), pitch(X), roll(Z)
    double cy = cos(yaw*0.5),   sy = sin(yaw*0.5);
    double cp = cos(pitch*0.5), sp = sin(pitch*0.5);
    double cr = cos(roll*0.5),  sr = sin(roll*0.5);
    // q = qYaw * qPitch * qRoll
    // qYaw=(cy,0,sy,0) qPitch=(cp,sp,0,0) qRoll=(cr,0,0,sr)
    double w = cy*cp*cr + sy*sp*sr;
    double x = cy*sp*cr + sy*cp*sr;
    double y = sy*cp*cr - cy*sp*sr;
    double z = cy*cp*sr - sy*sp*cr;
    m_qw.store(w); m_qx.store(x); m_qy.store(y); m_qz.store(z);
}

vr::DriverPose_t TrackerDevice::GetPose() {
    vr::DriverPose_t p{};
    // Before the headset's first tracked pose: connected, but not tracking (no tracker at
    // the play area's centre).
    const bool connected=m_connected.load(), tracking=m_tracking.load();
    p.poseIsValid = connected && tracking;
    p.deviceIsConnected = connected;
    p.result = !connected ? vr::TrackingResult_Uninitialized
             : tracking   ? vr::TrackingResult_Running_OK
                          : vr::TrackingResult_Running_OutOfRange;
    p.qWorldFromDriverRotation = {1,0,0,0};
    p.qDriverFromHeadRotation  = {1,0,0,0};
    p.vecPosition[0] = m_x.load();
    p.vecPosition[1] = m_y.load();
    p.vecPosition[2] = m_z.load();
    p.qRotation.w = m_qw.load();
    p.qRotation.x = m_qx.load();
    p.qRotation.y = m_qy.load();
    p.qRotation.z = m_qz.load();
    return p;
}

void TrackerDevice::SubmitPose() {
    if (m_objectId != vr::k_unTrackedDeviceIndexInvalid)
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(
            m_objectId, GetPose(), sizeof(vr::DriverPose_t));
}
