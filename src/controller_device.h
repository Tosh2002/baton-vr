#pragma once
#include <openvr_driver.h>
#include <windows.h>
#include <Xinput.h>
#include <cstring>
#include <cmath>
#include "rig_pose_math.h"

enum class DriveMode : int { YX=0, ZRoll, PitchYaw, COUNT };
enum class GlobalMode : int { Position=0, Thumbstick, Trackpad, COUNT };

struct ArmState {
    float azimuth=0.f, elevation=0.f, reach=0.35f, yaw=0.f, pitch=0.f, roll=0.f;
    void Reset(bool l) {
        if (l) {
            azimuth   = -0.05f;
            elevation = -0.47f;
            reach     =  0.44f;
            yaw       =  0.10f;
            pitch     =  0.33f;
            roll      =  0.00f;
        } else {
            azimuth   =  0.05f;
            elevation = -0.60f;
            reach     =  0.24f;
            yaw       =  0.38f;
            pitch     =  1.35f;
            roll      = -0.15f;
        }
    }
};

// ControllerDevice implements ITrackedDeviceServerDriver only.
//
// It deliberately does NOT inherit or implement IVRDriverInput. That interface
// is provided by the host (vr::VRDriverInput()) for drivers to CALL -- it is
// not something a device implements. Implementing it with stubs would make
// input calls that land on the class succeed silently while discarding the
// data. All component creation and updates go through vr::VRDriverInput().
//
// Haptics are delivered by the provider: RunFrame drains
// VREvent_Input_HapticVibration from the SteamVR event queue and calls
// TriggerHapticVibrationAction below directly. No interface inheritance is
// needed for that -- it is an ordinary method call.
class ControllerDevice
    : public vr::ITrackedDeviceServerDriver
{
public:
    explicit ControllerDevice(bool isLeft);

    // ITrackedDeviceServerDriver
    vr::EVRInitError Activate(uint32_t objectId) override;
    void Deactivate() override;
    void EnterStandby() override {}
    void DebugRequest(const char*, char*, uint32_t) override {}
    vr::DriverPose_t GetPose() override;

    void* GetComponent(const char* pchName) override {
        // Never expose IVRDriverInput here -- see class comment above.
        return nullptr;
    }

    // Called by the provider's event loop when SteamVR reports a haptic
    // request for this device. Translates the VR haptic parameters into
    // XInput motor speeds and fires an async thread to stop the motor after
    // the requested duration. This is a plain method -- it is NOT an
    // interface override, and this class deliberately does not implement
    // IVRDriverInput (see class comment above).
    void TriggerHapticVibrationAction(
        vr::PropertyContainerHandle_t container,
        uint32_t  componentIndex,
        float     durationSec,
        float     frequency,
        float     amplitude);

    // Routed VR output states, built by the provider from the output routing
    // table. Any physical button can drive any of these.
    struct VrOuts {
        float trigger = 0.f;   // analog when sourced from LT/RT, else 0/1
        float grip    = 0.f;
        bool  a = false, b = false, sys = false;
        bool  stickClick = false; // thumb click in thumb mode, trackpad click in trackpad mode
        // PlayStation touchpad half for this hand. When hasTouchpad is set, the trackpad
        // components come from here and the stick has no trackpad mode.
        bool  hasTouchpad = false;
        bool  padTouch = false, padClick = false;
        float padX = 0.f, padY = 0.f;   // -1..1, +y up
    };

    // Called every frame by the provider with the current XInput state and
    // this controller's routed VR outputs
    void RunFrame(const XINPUT_STATE& xi, DriveMode dm, GlobalMode gm,
                  bool paused, const VrOuts& outs);

    // Snap the right arm to the headpat pose: palm facing down, fingers raised, arm extended
    void SnapHeadpatPose();

    // Save and restore the full arm state so modes can return to previous position
    ArmState GetArmState() const { return m_arm; }
    void     SetArmState(const ArmState& a) { m_arm = a; }

    // Master switch: when false, we stop reporting finger/skeleton data so it
    // cannot interfere with external SteamVR gesture bindings.
    void SetFingerTracking(bool b) { m_fingerTracking = b; }
    // Trackpad-gesture sub-mode: when true, this hand's trackpad direction picks
    // one of 4 gestures via capacitive-sensor emulation, in sync with buttons.
    void SetInputEnabled(bool b) { m_inputEnabled=b; }
    void SetTrackpadGestures(bool b) { m_trackpadGestures = b; }
    // Sticky: a trackpad gesture stays after the stick is released (pushing the
    // same direction again returns to neutral). Not sticky: the gesture is held
    // only while the stick is pushed.
    void SetStickyGestures(bool b) { m_stickyGestures = b; }
    // Static gestures: while a gesture is on, inputs do not move this hand's
    // fingers or thumb, and VRChat gets the old fixed gesture shape.
    void SetStaticGestures(bool b) { m_staticGestures = b; }
    // Which inputs drive real-Knuckles finger/thumb tracking (FingerInput bits).
    void SetFingerInputMask(int m) { m_fingerInputMask = m; }
    // Relaxed curl sent when nothing is pressed and no gesture is active. A
    // half-curled hand matches none of VRChat's poses, so it reads Neutral (0).
    void SetRestCurl(float c) { if (std::isfinite(c)) m_restCurl = c < 0.2f ? 0.2f : (c > 0.8f ? 0.8f : c); }
    // Finger-tracking inputs (bit mask). Default: all on.
    enum FingerInput : int {
        FI_Trigger = 1, FI_Grip = 2, FI_A = 4, FI_B = 8,
        FI_System = 16, FI_Thumbstick = 32, FI_Trackpad = 64, FI_All = 127
    };
    // Latched hand shape. Internal ids (kept backward compatible with saved
    // poses): 0=neutral, 1=fist, 2=open, 3=hand-gun, 4=victory,
    // 5=finger-point, 6=rock'n'roll, 7=thumbs-up.
    int  GetLatchedGesture() const { return m_latchedGesture; }
    void SetLatchedGesture(int g) { m_latchedGesture = (g >= 0 && g <= 7) ? g : 0; }

    void SetHmdPose(float x, float y, float z, float yaw) {
        // Keep the last good anchor if an incoming pose contains NaN/Inf.
        if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(yaw)) {
            m_hmdX = x; m_hmdY = y; m_hmdZ = z; m_hmdYaw = yaw;
        }
    }
    void SetTorsoPose(rig::Vec position,rig::Quat rotation,bool enabled) {
        m_torsoPosition=position;m_torsoRotation=rig::normalized(rotation);m_torsoAnchor=enabled;
    }
    void SetBodyRotation(rig::Quat q) {m_bodyRotation=rig::normalized(q);}
    // Body displacement from the chest tracker (world-space metres). When the
    // user crouches by lowering the chest, the shoulders -- and therefore the
    // hands -- follow, instead of staying pinned to head height. Zero when no
    // body is posed, so normal head-relative behaviour is unchanged.
    void SetBodyOffset(float x, float y, float z) {
        m_bodyOffX = x; m_bodyOffY = y; m_bodyOffZ = z;
    }
    // Whole-body scale: multiplies the shoulder offsets and arm reach so the
    // entire arm system grows/shrinks with the rest of the body. 1.0 = default.
    void SetBodyDimensions(const rig::BodyDimensions& d,bool custom) { m_dimensions=d;m_customDimensions=custom; }
    void SetBodyScale(float s) { m_bodyScale = (s > 0.05f) ? s : 1.f; }
    // Idle life: a small procedural drift so the hands are never perfectly
    // still. amp scales the movement; 0 disables it (e.g. while actively moving).
    void SetIdleMotion(float amp) { m_idleAmp = amp; }
    void SetConnected(bool c)    { m_connected = c; }
    // False until the headset has tracked once: connected, but no pose yet ("not tracking").
    void SetTracking(bool t)     { m_tracking = t; }
    void SetXInputSlot(int s)    { m_xInputSlot = s; }
    void SetVibScale(float s)    { m_vibScale = s; }
    void SetThumbstickFreeze(bool active, float x = 0, float y = 0) {
        m_thumbFreeze = active; m_thumbFreezeX = x; m_thumbFreezeY = y;
    }
    void ResetPose()             { m_arm.Reset(m_isLeft); }
    uint32_t GetObjectId()       { return m_objectId; }
    vr::VRInputComponentHandle_t GetHapticHandle() { return m_hapticComponent; }
    // Returns true only if all five finger components registered without
    // error -- lets the UI/STATUS confirm whether the paths were accepted.
    bool FingersOk() {
        for (int i = 0; i < 5; i++)
            if (m_fingerErr[i] != vr::VRInputError_None) return false;
        return true;
    }
    bool HasSkeleton() {
        return m_skelErr == vr::VRInputError_None
            && m_skeletonHandle != vr::k_ulInvalidInputComponentHandle;
    }
    bool HapticOk() {
        return m_hapticErr == vr::VRInputError_None
            && m_hapticComponent != vr::k_ulInvalidInputComponentHandle;
    }

    float m_dt = 0.f;

    static float NormAxis(SHORT r);
    static float NormTrigger(BYTE r);

private:
    bool     m_isLeft;
    uint32_t m_objectId = vr::k_unTrackedDeviceIndexInvalid;
    ArmState m_arm;
    bool     m_connected = true;
    bool     m_tracking = false;
    int      m_xInputSlot = 0;
    float    m_vibScale   = 1.f; // vibration strength multiplier (0.0-2.0)
    float    m_hmdX = 0, m_hmdY = 0, m_hmdZ = 0, m_hmdYaw = 0;
    rig::Quat m_bodyRotation;
    rig::Vec m_torsoPosition;
    rig::Quat m_torsoRotation;
    bool m_torsoAnchor=false;
    float    m_bodyOffX = 0, m_bodyOffY = 0, m_bodyOffZ = 0; // chest displacement
    rig::BodyDimensions m_dimensions;
    bool m_customDimensions=false;
    float    m_bodyScale = 1.f; // whole-body scale (shoulders + arm reach)
    float    m_idleAmp = 0.f;   // idle-motion amplitude scale
    float    m_idlePhase = 0.f; // advancing phase for idle drift
    float    m_idleRamp = 0.f;  // smoothed idle amplitude (avoids snap on mode switch)
    GlobalMode m_curMode = GlobalMode::Position; // last mode from RunFrame
    bool     m_inputEnabled = false;
    bool     m_thumbFreeze = false;
    float    m_thumbFreezeX = 0, m_thumbFreezeY = 0;
    bool     m_fingerTracking = true;   // master: report finger/skeleton data
    bool     m_trackpadGestures = false; // trackpad direction picks gestures
    // Latched gesture set in trackpad mode; persists across modes until changed
    // (sticky) or only while the stick is pushed (not sticky). See ids above.
    int      m_latchedGesture = 0;
    bool     m_stickyGestures = true;
    bool     m_staticGestures = false;
    int      m_fingerInputMask = FI_All;
    float    m_restCurl = 0.5f;
    int      m_gestureDir = 0;   // current stick direction 0=none,1=up,2=down,3=left,4=right
    // PlayStation touchpad: hand shapes are picked by the swipe from where the thumb
    // landed, like a stick pushed from its centre, not by the absolute position.
    bool     m_padWasTouched = false;
    float    m_padAnchorX = 0.f, m_padAnchorY = 0.f;

    vr::VRInputComponentHandle_t
        m_triggerValue    = vr::k_ulInvalidInputComponentHandle,
        m_triggerClick    = vr::k_ulInvalidInputComponentHandle,
        m_triggerTouch    = vr::k_ulInvalidInputComponentHandle,
        m_gripValue       = vr::k_ulInvalidInputComponentHandle,
        m_gripForce       = vr::k_ulInvalidInputComponentHandle,
        m_gripClick       = vr::k_ulInvalidInputComponentHandle,
        m_gripTouch       = vr::k_ulInvalidInputComponentHandle,
        m_buttonA         = vr::k_ulInvalidInputComponentHandle,
        m_buttonB         = vr::k_ulInvalidInputComponentHandle,
        m_buttonATouch    = vr::k_ulInvalidInputComponentHandle,
        m_buttonBTouch    = vr::k_ulInvalidInputComponentHandle,
        m_system          = vr::k_ulInvalidInputComponentHandle,
        m_thumbstickX     = vr::k_ulInvalidInputComponentHandle,
        m_thumbstickY     = vr::k_ulInvalidInputComponentHandle,
        m_thumbstickClk   = vr::k_ulInvalidInputComponentHandle,
        m_thumbstickTouch = vr::k_ulInvalidInputComponentHandle,
        m_trackpadX       = vr::k_ulInvalidInputComponentHandle,
        m_trackpadY       = vr::k_ulInvalidInputComponentHandle,
        m_trackpadClk     = vr::k_ulInvalidInputComponentHandle,
        m_trackpadTouch   = vr::k_ulInvalidInputComponentHandle,
        m_hapticComponent = vr::k_ulInvalidInputComponentHandle,
        m_skeletonHandle  = vr::k_ulInvalidInputComponentHandle,
        m_fingerIndex     = vr::k_ulInvalidInputComponentHandle,
        m_fingerMiddle    = vr::k_ulInvalidInputComponentHandle,
        m_fingerRing      = vr::k_ulInvalidInputComponentHandle,
        m_fingerPinky     = vr::k_ulInvalidInputComponentHandle,
        m_fingerThumb     = vr::k_ulInvalidInputComponentHandle;
    vr::EVRInputError m_fingerErr[5] = {}; // CreateScalarComponent results: index,middle,ring,pinky,thumb
    vr::EVRInputError m_hapticErr    = vr::VRInputError_None; // CreateHapticComponent result
    vr::EVRInputError m_skelErr = vr::VRInputError_None; // CreateSkeletonComponent result

    void UpdateArm(const XINPUT_STATE& xi, DriveMode dm);
    void UpdateButtons(const XINPUT_STATE& xi, GlobalMode gm, const VrOuts& outs);
    static float Deadzone(float v, float dz = 0.12f);
    static float Clamp(float v, float lo, float hi) {
        return v < lo ? lo : v > hi ? hi : v;
    }
};
