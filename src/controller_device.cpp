#include "Shared/xk_input_link.h"
#include "controller_device.h"
#include "fitted_hand.h"
#include <cmath>
#include <thread>
#include <chrono>
#include <algorithm>

// Arm geometry constants
static constexpr float kSW   = 0.18f;  // shoulder half-width from HMD centre
static constexpr float kSOY  = -0.15f; // shoulder Y offset below HMD
static constexpr float kSOZ  = 0.05f;  // shoulder Z offset forward from HMD
static constexpr float kAL   = 0.65f;  // max arm reach
static constexpr float kMR   = 0.10f;  // min arm reach
static constexpr float kMaxEl =  1.74532925f; // 100 deg: pass above the shoulder toward the back
static constexpr float kMinEl = -1.57079633f; // straight down

// Speed constants for arm movement modes
static constexpr float kAS   = 0.85f;  // azimuth/elevation speed
static constexpr float kRS   = 0.40f;  // reach speed
static constexpr float kRotS = 1.20f;  // rotation speed (pitch/yaw/roll)
static constexpr float kTC   = 0.85f;  // trigger click threshold

float ControllerDevice::Deadzone(float v, float dz) {
    if (fabsf(v) < dz) return 0.f;
    return (v > 0.f ? v - dz : v + dz) / (1.f - dz);
}

float ControllerDevice::NormAxis(SHORT r)  { return Deadzone(r / 32767.f); }
float ControllerDevice::NormTrigger(BYTE r){ return r / 255.f; }

static vr::HmdQuaternion_t Q(float y, float p, float r) {
    float cy = cosf(y * .5f), sy = sinf(y * .5f);
    float cp = cosf(p * .5f), sp = sinf(p * .5f);
    float cr = cosf(r * .5f), sr = sinf(r * .5f);
    return { cy*cp*cr + sy*sp*sr,
             cy*sp*cr + sy*cp*sr,
             sy*cp*cr - cy*sp*sr,
             cy*cp*sr - sy*sp*cr };
}

ControllerDevice::ControllerDevice(bool l) : m_isLeft(l) { m_arm.Reset(l); }

// Defined later in this file; needed by Activate for the grip-limit array.
// Ported from Valve's own reference implementation (OpenVR SDK samples,
// samples/drivers/drivers/handskeletonsimulation/src/hand_simulation.cpp)
// rather than hand-derived math, since the hand-derived version produced a
// visibly broken, non-human pose.
// Curl of a finger a gesture closes (see the finger block): short of a full
// squeeze so trigger / grip still visibly close it further.
static const float kGestureClosed = 0.85f;

static void BuildHandPose(vr::VRBoneTransform_t b[31],
                          float thumbCurl, float indexCurl, float middleCurl,
                          float ringCurl, float pinkyCurl, bool isLeft);

// Snap the arm to the headpat pose.
// Roll of -pi/2 rotates the right controller 90 degrees to the left,
// turning the palm from facing the user to facing the floor.
// Positive pitch tilts the finger end of the controller slightly upward,
// giving the loose-fingers look of a natural headpat.
void ControllerDevice::SnapHeadpatPose() {
    m_arm.azimuth   = -0.34f;
    m_arm.elevation =  0.22f;
    m_arm.reach     =  0.65f;
    m_arm.yaw       =  0.82f;
    m_arm.pitch     =  0.35f;
    m_arm.roll      =  2.20f;
}

vr::EVRInitError ControllerDevice::Activate(uint32_t objectId) {
    m_objectId = objectId;
    vr::VRDriverLog()->Log(m_isLeft ? "Baton VR: left controller activated"
                                  : "Baton VR: right controller activated");
    auto P = vr::VRProperties();
    auto I = vr::VRDriverInput();
    auto c = P->TrackedDeviceToPropertyContainer(objectId);

    // Identify as a Valve Knuckles controller so SteamVR uses the correct
    // input profile and render model
    P->SetStringProperty(c, vr::Prop_ManufacturerName_String, "Valve");
    P->SetStringProperty(c, vr::Prop_ModelNumber_String,
        m_isLeft ? "Knuckles Left" : "Knuckles Right");
    P->SetStringProperty(c, vr::Prop_SerialNumber_String,
        m_isLeft ? "XBOX_KNU_LEFT_0" : "XBOX_KNU_RIGHT_0");
    P->SetStringProperty(c, vr::Prop_RenderModelName_String,
        m_isLeft ? "{indexcontroller}valve_controller_knu_1_0_left"
                 : "{indexcontroller}valve_controller_knu_1_0_right");
    P->SetStringProperty(c, vr::Prop_ControllerType_String, "knuckles");
    // Our own input profile, shipped in this driver's resources folder,
    // declaring every component this device creates (buttons, triggers,
    // finger scalars, and both hand skeletons). Confirmed working: VRChat's
    // per-app "Finger Tracking" setting must also be enabled for it to read
    // skeletal data -- if fingers ever appear frozen again, check that
    // toggle before assuming a driver-side issue.
    P->SetStringProperty(c, vr::Prop_InputProfilePath_String,
        "{baton_vr}/input/baton_vr_profile.json");
    P->SetInt32Property(c, vr::Prop_ControllerRoleHint_Int32,
        m_isLeft ? vr::TrackedControllerRole_LeftHand
                 : vr::TrackedControllerRole_RightHand);
    P->SetBoolProperty(c, vr::Prop_DeviceIsWireless_Bool, true);
    P->SetBoolProperty(c, vr::Prop_Identifiable_Bool, false);

    m_hapticErr = I->CreateHapticComponent(c, "/output/haptic", &m_hapticComponent);

    // Capacitive finger curl/proximity components -- the exact paths the
    // real Index driver exposes. 0.0 = fully extended/not touching,
    // 1.0 = fully curled/touching, matching real capacitive sensor output.
    m_fingerErr[0] = I->CreateScalarComponent(c, "/input/finger/index",  &m_fingerIndex,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    m_fingerErr[1] = I->CreateScalarComponent(c, "/input/finger/middle", &m_fingerMiddle,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    m_fingerErr[2] = I->CreateScalarComponent(c, "/input/finger/ring",   &m_fingerRing,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    m_fingerErr[3] = I->CreateScalarComponent(c, "/input/finger/pinky",  &m_fingerPinky,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    m_fingerErr[4] = I->CreateScalarComponent(c, "/input/finger/thumb",  &m_fingerThumb,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);

    // Skeleton -- the channel apps like VRChat actually animate hands and
    // detect gestures from. Registered at Partial tracking level, the same
    // level the real Index driver uses. The grip-limit array (a full fist)
    // is what real skeletal drivers pass here -- the pose the hand clamps
    // to when squeezing around the controller.
    vr::VRBoneTransform_t gripLimit[31];
    // Controller-fitted poses from the SteamVR install (falls back if absent).
    fitted::Load();
    fitted::HandInput gripIn;
    gripIn.thumb = gripIn.index = gripIn.middle = gripIn.ring = gripIn.pinky = 1.f;
    gripIn.target = fitted::TT_Rest;
    if (!fitted::Build(gripLimit, m_isLeft, gripIn))
        BuildHandPose(gripLimit, 1.f, 1.f, 1.f, 1.f, 1.f, m_isLeft); // full fist
    m_skelErr = vr::VRDriverInput()->CreateSkeletonComponent(
        c,
        m_isLeft ? "/input/skeleton/left"  : "/input/skeleton/right",
        m_isLeft ? "/skeleton/hand/left"   : "/skeleton/hand/right",
        "/pose/raw",
        (vr::EVRSkeletalTrackingLevel)1,   // Partial -- named enum may not exist in older SDKs
        gripLimit, 31,
        &m_skeletonHandle
    );

    I->CreateScalarComponent(c, "/input/trigger/value", &m_triggerValue,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    I->CreateBooleanComponent(c, "/input/trigger/click", &m_triggerClick);
    // Capacitive touch: index finger resting on the trigger (real Index exposes
    // this; some games read it independent of the pull value).
    I->CreateBooleanComponent(c, "/input/trigger/touch", &m_triggerTouch);
    I->CreateScalarComponent(c, "/input/grip/value", &m_gripValue,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    I->CreateScalarComponent(c, "/input/grip/force", &m_gripForce,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
    I->CreateBooleanComponent(c, "/input/grip/click", &m_gripClick);
    // Capacitive touch: hand resting on the grip.
    I->CreateBooleanComponent(c, "/input/grip/touch", &m_gripTouch);
    I->CreateBooleanComponent(c, "/input/a/click", &m_buttonA);
    I->CreateBooleanComponent(c, "/input/b/click", &m_buttonB);
    // A/B capacitive touch -- real Knuckles report the THUMB resting on these
    // pads. VRChat reads this to know the thumb is down (tucked) vs lifted
    // (extended). This is how the thumb is controlled for gestures like
    // finger-gun (thumb lifted) versus fist/peace (thumb resting).
    I->CreateBooleanComponent(c, "/input/a/touch", &m_buttonATouch);
    I->CreateBooleanComponent(c, "/input/b/touch", &m_buttonBTouch);
    I->CreateBooleanComponent(c, "/input/system/click", &m_system);
    I->CreateScalarComponent(c, "/input/thumbstick/x", &m_thumbstickX,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
    I->CreateScalarComponent(c, "/input/thumbstick/y", &m_thumbstickY,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
    I->CreateBooleanComponent(c, "/input/thumbstick/click", &m_thumbstickClk);
    I->CreateBooleanComponent(c, "/input/thumbstick/touch", &m_thumbstickTouch);
    I->CreateScalarComponent(c, "/input/trackpad/x", &m_trackpadX,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
    I->CreateScalarComponent(c, "/input/trackpad/y", &m_trackpadY,
        vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
    I->CreateBooleanComponent(c, "/input/trackpad/click", &m_trackpadClk);
    I->CreateBooleanComponent(c, "/input/trackpad/touch", &m_trackpadTouch);

    return vr::VRInitError_None;
}

void ControllerDevice::Deactivate() {
    m_objectId = vr::k_unTrackedDeviceIndexInvalid;
}

void ControllerDevice::TriggerHapticVibrationAction(
    vr::PropertyContainerHandle_t,
    uint32_t,
    float  durationSec,
    float,
    float  amplitude)
{
    WORD speed=static_cast<WORD>(Clamp(amplitude*m_vibScale,0.f,1.f)*65535.f);
    unsigned ms=static_cast<unsigned>(Clamp(durationSec*1000.f,30.f,5000.f));
    xklink::Rumble(m_isLeft?speed:0,m_isLeft?0:speed,ms);
}

// Build the controller's world-space pose from HMD position and arm state.
// The shoulder origin is offset from the HMD centre, then the arm vector is
// rotated by torso orientation when available; head-based fallback handles special gestures.
vr::DriverPose_t ControllerDevice::GetPose() {
    vr::DriverPose_t p{};
    // Before the headset's first tracked pose there is nothing to place the hand by:
    // connected, but not tracking (SteamVR then shows no hand at the play area's centre).
    p.poseIsValid       = m_connected && m_tracking;
    p.deviceIsConnected = m_connected;
    p.result = !m_connected ? vr::TrackingResult_Uninitialized
             : m_tracking   ? vr::TrackingResult_Running_OK
                            : vr::TrackingResult_Running_OutOfRange;
    p.qWorldFromDriverRotation = { 1, 0, 0, 0 };
    p.qDriverFromHeadRotation  = { 1, 0, 0, 0 };

    float cy = cosf(m_hmdYaw), sy = sinf(m_hmdYaw);
    float halfWidth=m_customDimensions?(float)m_dimensions.shoulderWidth/2:kSW*m_bodyScale;
    float shoulderRise=m_customDimensions?(float)m_dimensions.shoulderHeight:.20f*m_bodyScale;
    float sLX = (m_isLeft ? -halfWidth : halfWidth);

    // Shoulder offset in HMD-local space, rotated by the headset's yaw.
    // Manual look uses the HMD hook; shoulders follow the torso frame.
    // The body offset (chest tracker displacement) is added so the shoulders
    // -- and therefore the hands -- follow the torso when you crouch/lean,
    // instead of staying pinned at head height.
    // Whole-body scale: shoulder offsets and arm reach all scale together so the
    // arm system stays proportional at any body size (kSW/kSOY/kSOZ and reach).
    float sc = m_bodyScale;
    float shX = m_hmdX + m_bodyOffX + sLX * cy + (kSOZ * sc) * sy;
    float shY = m_hmdY + m_bodyOffY + (m_customDimensions ? (float)(-m_dimensions.chestDepth()+m_dimensions.shoulderHeight) : kSOY * sc);
    float shZ = m_hmdZ + m_bodyOffZ - sLX * sy + (kSOZ * sc) * cy;

    // Arm vector, rotated by yaw into the horizontal plane. Reach scales too.
    float r     = Clamp(m_arm.reach, kMR, kAL) * (m_customDimensions ? (float)(m_isLeft?m_dimensions.leftArm:m_dimensions.rightArm)/kAL : sc);
    float cosEl = cosf(m_arm.elevation);
    float aLX   = r *  sinf(m_arm.azimuth) * cosEl;
    float aLY   = r *  sinf(m_arm.elevation);
    float aLZ   = r * -cosf(m_arm.azimuth) * cosEl;

    // Idle life: small procedural drift so the hand is never perfectly still.
    // In Position mode the hand is your VRChat POINTER -- you aim by moving the
    // controller -- so idle MUST be exactly zero there or it fights your aim.
    // We skip idle entirely in Position mode (no ramp, no residual). In other
    // modes it ramps in smoothly to avoid a snap at the transition.
    float ix = 0, iy = 0, iz = 0;
    if (m_curMode == GlobalMode::Position) {
        m_idleRamp = 0.f; // fully reset so re-entering another mode eases from 0
    } else if (m_idleAmp > 0.f) {
        m_idleRamp += (1.f - m_idleRamp) * 0.08f; // ease in
        float ph = m_idlePhase + (m_isLeft ? 0.f : 1.7f);
        float a = m_idleAmp * m_idleRamp;
        ix = a * (0.010f * sinf(ph * 0.53f) + 0.004f * sinf(ph * 1.31f));
        iy = a * (0.008f * sinf(ph * 0.61f + 1.1f)); // gentle breathing rise/fall
        iz = a * (0.008f * sinf(ph * 0.47f + 2.3f) + 0.003f * sinf(ph * 1.07f));
    } else {
        m_idleRamp = 0.f;
    }

    p.vecPosition[0] = shX + aLX * cy + aLZ * sy + ix;
    p.vecPosition[1] = shY + aLY + iy;
    p.vecPosition[2] = shZ - aLX * sy + aLZ * cy + iz;
    p.qRotation = Q(m_hmdYaw + m_arm.yaw, m_arm.pitch, m_arm.roll);
    const rig::Vec head{m_hmdX,m_hmdY,m_hmdZ};
    const auto position=rig::around(m_bodyRotation,
        {p.vecPosition[0],p.vecPosition[1],p.vecPosition[2]},head);
    const auto& q=p.qRotation;
    const auto rotation=rig::normalized(rig::mul(m_bodyRotation,{q.w,q.x,q.y,q.z}));
    p.vecPosition[0]=position.x;p.vecPosition[1]=position.y;p.vecPosition[2]=position.z;
    p.qRotation={rotation.w,rotation.x,rotation.y,rotation.z};
    if(m_torsoAnchor) {
        const rig::Vec local{sLX+aLX,shoulderRise+aLY,kSOZ*sc+aLZ};
        const auto hand=m_torsoPosition+rig::rotate(m_torsoRotation,local)+rig::Vec{ix,iy,iz};
        const auto wrist=rig::normalized(rig::mul(m_torsoRotation,rig::euler(m_arm.yaw,m_arm.pitch,m_arm.roll)));
        p.vecPosition[0]=hand.x;p.vecPosition[1]=hand.y;p.vecPosition[2]=hand.z;
        p.qRotation={wrist.w,wrist.x,wrist.y,wrist.z};
    }
    return p;
}

void ControllerDevice::RunFrame(const XINPUT_STATE& xi, DriveMode dm,
                                 GlobalMode gm, bool paused, const VrOuts& outs) {
    m_curMode = gm;
    if (!paused && gm == GlobalMode::Position)
        UpdateArm(xi, dm);
    m_idlePhase += (m_dt > 0.f ? m_dt : 0.011f); // advance idle drift
    if (m_idlePhase > 6283.185f) m_idlePhase -= 6283.185f; // wrap (1000*2pi) to keep sinf precise
    UpdateButtons(xi, gm, outs);
    if (m_objectId != vr::k_unTrackedDeviceIndexInvalid)
        vr::VRServerDriverHost()->TrackedDevicePoseUpdated(
            m_objectId, GetPose(), sizeof(vr::DriverPose_t));
}

// Move the arm based on stick input and the current drive mode
// Compute 31 bone transforms consistent with the given finger curls.
// Faithful port of Valve's OpenVR SDK sample hand skeleton simulation
// (samples/drivers/drivers/handskeletonsimulation/src/hand_simulation.cpp).
// Uses real swing-twist joint math and Valve's actual reference bone
// lengths/defaults rather than invented per-joint rotations, which is why
// this produces an anatomically correct hand instead of a deformed one.

// Minimal quaternion helpers matching samples/drivers/utils/vrmath/vrmath.h,
// operating on vr::HmdQuaternionf_t (float) directly since that is what
// vr::VRBoneTransform_t::orientation uses.
static vr::HmdQuaternionf_t QMul(const vr::HmdQuaternionf_t& a, const vr::HmdQuaternionf_t& b) {
    return {
        a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z,
        a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
        a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
        a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w
    };
}
static vr::HmdQuaternionf_t QConj(const vr::HmdQuaternionf_t& q) { return {q.w,-q.x,-q.y,-q.z}; }

struct BVec3 { float x, y, z; };

static BVec3 RotateVec(const BVec3& v, const vr::HmdQuaternionf_t& q) {
    vr::HmdQuaternionf_t qv{0.f, v.x, v.y, v.z};
    vr::HmdQuaternionf_t r = QMul(QMul(q, qv), QConj(q));
    return { r.x, r.y, r.z };
}

// Swing-twist quaternion: swing is a 2D deflection (x,y), twist is rotation
// around the bone's own axis. This is the actual joint parameterization
// Valve's reference driver uses for splayable finger joints.
static vr::HmdQuaternionf_t QFromSwingTwist(float swingX, float swingY, float twist) {
    vr::HmdQuaternionf_t r{};
    float swingSq = swingX*swingX + swingY*swingY;
    if (swingSq > 0.f) {
        float theta = sqrtf(swingSq);
        float cS = cosf(theta*0.5f), cT = cosf(twist*0.5f), sT = sinf(twist*0.5f);
        float sSoT = sinf(theta*0.5f) / theta;
        r.w = cS*cT;
        r.x = cS*sT;
        r.y = swingY*cT*sSoT - swingX*sT*sSoT;
        r.z = swingX*cT*sSoT + swingY*sT*sSoT;
    } else {
        float ht = twist*0.5f, c = cosf(ht), s = sinf(ht), k = 0.5f;
        r.w = c; r.x = s;
        r.y = swingY*c*k - swingX*s*k;
        r.z = swingX*c*k + swingY*s*k;
    }
    return r;
}

// Matches Valve's HmdQuaternion_FromEulerAngles(roll,0,0) call pattern used
// for single-axis joint curl (intermediate/distal). Despite the "roll" name
// this produces a rotation with only q.z nonzero -- i.e. around the bone's
// local Z axis, NOT X. Using the wrong axis here is what produced the
// twisted, non-human hand before this fix.
static vr::HmdQuaternionf_t QFromRoll(float roll) {
    float h = roll * 0.5f;
    return { cosf(h), 0.f, 0.f, sinf(h) };
}

// Real per-joint lengths from Valve's reference (thumb, index, middle, ring, pinky)
static const float kFingerJointLengths[5][5] = {
    { 0.05f,  0.05f,  0.035f, 0.025f, 0.f    }, // thumb
    { 0.03f,  0.073f, 0.045f, 0.025f, 0.02f  }, // index
    { 0.01f,  0.091f, 0.049f, 0.03f,  0.02f  }, // middle
    { 0.02f,  0.073f, 0.045f, 0.03f,  0.03f  }, // ring
    { 0.03f,  0.067f, 0.03f,  0.025f, 0.02f  }, // pinky
};

struct SplayJoint { float swingX = 0.f, swingY = 0.f, twist = 0.f; };
struct RollJoint  { float rotation = 0.f; };
struct SimFinger  { SplayJoint metacarpal, proximal; RollJoint intermediate, distal; };
struct SimThumb   { SplayJoint metacarpal, proximal; RollJoint distal; };

static void ComputeBoneTransform(bool isRight, const vr::HmdQuaternionf_t& orientation,
                                  const BVec3& position, vr::VRBoneTransform_t& out) {
    out.orientation = orientation;
    out.position = { position.x, position.y, position.z, 1.f };
    if (isRight) out.position.v[0] *= -1.f;
}
static void ComputeBoneTransform(bool isRight, const vr::HmdQuaternionf_t& orientation,
                                  float jointLength, vr::VRBoneTransform_t& out) {
    ComputeBoneTransform(isRight, orientation, BVec3{jointLength, 0.f, 0.f}, out);
}

// Metacarpal bones need an extra fixed rotation on top of their joint
// orientation. This accounts for how the FBX-authored reference skeleton's
// coordinate system rotates the metacarpals 90 degrees relative to the
// wrist -- documented directly in Valve's sample source.
static void ComputeBoneTransformMetacarpal(bool isRight, const vr::HmdQuaternionf_t& orientation,
                                            float jointLength, vr::VRBoneTransform_t& out) {
    BVec3 offset{jointLength, 0.f, 0.f};
    vr::HmdQuaternionf_t magic{0.5f, 0.5f, -0.5f, 0.5f};
    vr::HmdQuaternionf_t boneOrient = QMul(magic, orientation);
    BVec3 bonePos = RotateVec(offset, boneOrient);
    if (isRight) {
        std::swap(boneOrient.w, boneOrient.x);
        std::swap(boneOrient.y, boneOrient.z);
        boneOrient.x *= -1.f;
        boneOrient.z *= -1.f;
    }
    ComputeBoneTransform(isRight, boneOrient, bonePos, out);
}

static int FingerBoneIndex(int finger, int boneInFinger) {
    return 6 /* eBone_IndexFinger0 */ + finger * 5 + boneInFinger;
}

static void BuildHandPose(vr::VRBoneTransform_t b[31],
                          float thumbCurl, float indexCurl, float middleCurl,
                          float ringCurl, float pinkyCurl, bool isLeft)
{
    const bool isRight = !isLeft;
    const float DEG = 3.14159265f / 180.f;

    SimThumb thumb{};
    SimFinger fingers[4]{}; // index, middle, ring, pinky

    // InitHand: default open-hand rest pose (approximate, from Valve's sample)
    for (auto& f : fingers) {
        f.metacarpal.swingY = 0.f;
        f.metacarpal.twist  = 0.f;
        f.proximal.swingY   = 10.f * DEG;
        f.intermediate.rotation = 5.f * DEG;
        f.distal.rotation       = 5.f * DEG;
    }
    thumb.metacarpal.swingX = 10.f * DEG;
    thumb.metacarpal.swingY = 40.f * DEG;
    thumb.metacarpal.twist  = 70.f * DEG;
    thumb.proximal.swingX = 0.f; thumb.proximal.swingY = 0.f; thumb.proximal.twist = 0.f;
    thumb.distal.rotation = 0.f;

    // Metacarpal splay per finger (spreads the fingers apart naturally)
    fingers[0].metacarpal.swingY =  13.f * DEG; // index
    fingers[1].metacarpal.swingY =   0.f * DEG; // middle
    fingers[2].metacarpal.swingY = -15.f * DEG; // ring
    fingers[3].metacarpal.swingY = -27.f * DEG; // pinky
    // Proximal splay per finger
    fingers[0].proximal.swingY =  3.f * DEG;
    fingers[1].proximal.swingY =  0.f * DEG;
    fingers[2].proximal.swingY = -1.f * DEG;
    fingers[3].proximal.swingY = -2.f * DEG;

    // Apply curl (0=open, 1=fully curled) on top of the rest pose. Each finger
    // now takes its OWN curl value so any combination is expressible (needed for
    // gestures like finger-gun / peace). For trigger/grip and normal tracking
    // the caller passes grouped values (index vs the rest), which is realistic
    // for holding the controller; for gestures it passes distinct per-finger
    // values. It's all synthesized -- there is no real sensor data.
    auto applyCurl = [&](float curl, SimFinger& f) {
        f.metacarpal.swingX += curl * 5.f  * DEG;
        f.proximal.swingX   += curl * 90.f * DEG;
        f.intermediate.rotation += curl * 80.f * DEG;
        f.distal.rotation       += curl * 80.f * DEG;
    };
    applyCurl(indexCurl,  fingers[0]);
    applyCurl(middleCurl, fingers[1]);
    applyCurl(ringCurl,   fingers[2]);
    applyCurl(pinkyCurl,  fingers[3]);

    // Thumb curl applied directly (thumb has different joint structure).
    thumb.metacarpal.swingX += thumbCurl * 5.f * DEG;
    thumb.metacarpal.twist   = 0.f; // matches Valve's sample exactly
    thumb.proximal.swingX   += thumbCurl * 90.f * DEG;
    thumb.distal.rotation   += thumbCurl * 90.f * DEG;

    // Root bone -- identity, aligned to /pose/raw
    b[0] = { {0.f, 0.f, 0.f, 1.f}, {1.f, 0.f, 0.f, 0.f} };

    // Wrist bone -- real reference value from Valve's Index controller pose
    b[1] = { {-0.034038f, 0.036503f, 0.164722f, 1.f},
             {-0.055147f, -0.078608f, -0.920279f, 0.379296f} };
    if (isRight) {
        b[1].position.v[0] *= -1.f;
        b[1].orientation.y *= -1.f;
        b[1].orientation.z *= -1.f;
    }

    // Thumb (bones 2-5)
    ComputeBoneTransformMetacarpal(isRight,
        QFromSwingTwist(thumb.metacarpal.swingX, thumb.metacarpal.swingY, thumb.metacarpal.twist),
        kFingerJointLengths[0][0], b[2]);
    ComputeBoneTransform(isRight,
        QFromSwingTwist(thumb.proximal.swingX, thumb.proximal.swingY, thumb.metacarpal.twist),
        kFingerJointLengths[0][1], b[3]);
    ComputeBoneTransform(isRight, QFromRoll(thumb.distal.rotation), kFingerJointLengths[0][2], b[4]);
    ComputeBoneTransform(isRight, vr::HmdQuaternionf_t{1.f,0.f,0.f,0.f}, kFingerJointLengths[0][3], b[5]);

    // Index, middle, ring, pinky (bones 6-25)
    for (int fi = 0; fi < 4; fi++) {
        const auto& f = fingers[fi];
        const float* lengths = kFingerJointLengths[fi + 1];
        ComputeBoneTransformMetacarpal(isRight,
            QFromSwingTwist(f.metacarpal.swingX, f.metacarpal.swingY, f.metacarpal.twist),
            lengths[0], b[FingerBoneIndex(fi, 0)]);
        ComputeBoneTransform(isRight,
            QFromSwingTwist(f.proximal.swingX, f.proximal.swingY, f.proximal.twist),
            lengths[1], b[FingerBoneIndex(fi, 1)]);
        ComputeBoneTransform(isRight, QFromRoll(f.intermediate.rotation), lengths[2], b[FingerBoneIndex(fi, 2)]);
        ComputeBoneTransform(isRight, QFromRoll(f.distal.rotation), lengths[3], b[FingerBoneIndex(fi, 3)]);
        ComputeBoneTransform(isRight, vr::HmdQuaternionf_t{1.f,0.f,0.f,0.f}, lengths[4], b[FingerBoneIndex(fi, 4)]);
    }

    // Aux bones (26-30) -- not driven by the reference sample; left identity
    for (int i = 26; i < 31; i++)
        b[i] = { {0.f,0.f,0.f,1.f}, {1.f,0.f,0.f,0.f} };
}

void ControllerDevice::UpdateArm(const XINPUT_STATE& xi, DriveMode dm) {
    float sY = NormAxis(m_isLeft ? xi.Gamepad.sThumbLY : xi.Gamepad.sThumbRY);
    float sX = NormAxis(m_isLeft ? xi.Gamepad.sThumbLX : xi.Gamepad.sThumbRX);
    float dt  = m_dt;
    float ext = Clamp(m_arm.reach / kAL, 0.f, 1.f);

    switch (dm) {
    case DriveMode::YX:
        m_arm.elevation = Clamp(m_arm.elevation + sY * kAS * dt, kMinEl, kMaxEl);
        m_arm.azimuth   = (float)std::remainder(m_arm.azimuth+sX*kAS*dt,2*rig::pi);
        break;
    case DriveMode::ZRoll: {
        float rf = 1.f - 0.35f * ext;
        m_arm.reach = Clamp(m_arm.reach + sY * kRS * rf * dt, kMR, kAL);
        m_arm.roll += sX * kRotS * dt;
        break;
    }
    case DriveMode::PitchYaw: {
        float df = 1.f - 0.40f * ext;
        m_arm.pitch +=  sY * kRotS * df * dt;
        m_arm.yaw   -= sX * kRotS * df * dt;
        break;
    }
    default: break;
    }
}


// Map XInput buttons to Knuckles input components.
void ControllerDevice::UpdateButtons(const XINPUT_STATE& xi, GlobalMode gm, const VrOuts& outs) {
    // Preserve the saved gesture, but publish Neutral while physical input is released.
    const int savedGesture=m_latchedGesture;
    if(!m_inputEnabled){m_latchedGesture=0;m_gestureDir=0;}
    struct RestoreGesture { int& target; int saved; bool restore;
        ~RestoreGesture(){if(restore)target=saved;}
    } restore{m_latchedGesture,savedGesture,!m_inputEnabled};
    auto& g = xi.Gamepad;
    auto  h = vr::VRDriverInput();

    // Values come pre-routed from the provider's VR output table, so any
    // physical button can drive any of these. Skeleton curls stay separate:
    // on real Knuckles the capacitive finger tracking and the grip button
    // are independent systems.
    float trigVal, gripVal;    // input component values -- always real

    trigVal = outs.trigger;
    gripVal = outs.grip;
    bool btnA = outs.a, btnB = outs.b, sysBtn = outs.sys;

    // Per-finger capacitive curl values and thumb-on-AB-pad touch state.
    float fThumb, fIndex, fMiddle, fRing, fPinky;
    bool  thumbOnPad; // thumb resting on A/B capacitive pads (down) vs lifted

    // ── Trackpad gestures ───────────────────────────────────────────────────
    // In TRACKPAD mode with trackpad gestures on, this hand's stick picks one
    // of FOUR gestures. The two hands use DIFFERENT gestures so together they
    // cover all eight VRChat gestures (0-7) with no repeats:
    //   Left  hand: Up=Fist(1)       Down=HandOpen(2)   Left=HandGun(6)     Right=Victory(4)
    //   Right hand: Up=ThumbsUp(7)   Down=RockNRoll(5)  Left=FingerPoint(3) Right=HandOpen(2)
    // Neutral (0) is the default: release (not sticky) or push the active
    // direction again (sticky).
    // Sticky: the gesture latches and persists across all modes until changed;
    // pushing the SAME direction again returns that hand to Neutral.
    // Not sticky: the gesture is held only while the stick is pushed.
    // (Internal shape ids -- see controller_device.h -- differ from VRChat's
    // numbers so older saved poses keep their hand shapes.)
    const float sxRaw = NormAxis(m_isLeft ? g.sThumbLX : g.sThumbRX);
    const float syRaw = NormAxis(m_isLeft ? g.sThumbLY : g.sThumbRY);
    // With a touchpad (PlayStation) the stick has no trackpad mode: a stick left in
    // trackpad mode (saved pose, camera pose, global mode) behaves as a thumbstick.
    const GlobalMode stickMode = (outs.hasTouchpad && gm == GlobalMode::Trackpad) ? GlobalMode::Thumbstick : gm;
    // Hand shapes are picked with the trackpad: the stick in trackpad mode, or this
    // hand's half of the touchpad.
    const bool gestureSelector = m_inputEnabled && m_fingerTracking && m_trackpadGestures &&
                                 (outs.hasTouchpad || gm == GlobalMode::Trackpad);
    // Touchpad: the swipe from the touch-down point, scaled so a fifth of the half's width
    // reaches the 0.6 "pick" threshold, like pushing a stick from its centre. Lifting the
    // thumb is the stick returning to centre. The absolute position would pick a shape
    // just from where the thumb happens to land.
    float selX = sxRaw, selY = syRaw;
    if (outs.hasTouchpad) {
        selX = selY = 0.f;
        if (outs.padTouch) {
            if (!m_padWasTouched) { m_padAnchorX = outs.padX; m_padAnchorY = outs.padY; }
            auto clamp1 = [](float v) { return v < -1.f ? -1.f : (v > 1.f ? 1.f : v); };
            selX = clamp1((outs.padX - m_padAnchorX) * 1.5f);
            selY = clamp1((outs.padY - m_padAnchorY) * 1.5f);
        }
        m_padWasTouched = outs.padTouch;
    }
    if (gestureSelector) {
        static const int kLeftMap[5]  = { 0, 1, 2, 3, 4 }; // -, up fist, down open, left gun, right victory
        static const int kRightMap[5] = { 0, 7, 6, 5, 2 }; // -, up thumbs-up, down rock, left point, right open
        const float ax = fabsf(selX), ay = fabsf(selY);
        const float mag = ax > ay ? ax : ay;
        int dir = m_gestureDir;                  // hysteresis: 0.6 to enter, 0.3 to release
        if (mag < 0.3f) dir = 0;
        else if (mag > 0.6f) dir = (ay > ax) ? (selY > 0 ? 1 : 2) : (selX < 0 ? 3 : 4);
        const bool newDir = dir != 0 && dir != m_gestureDir;
        m_gestureDir = dir;
        const int picked = dir ? (m_isLeft ? kLeftMap[dir] : kRightMap[dir]) : 0;
        if (m_stickyGestures) {
            if (newDir) m_latchedGesture = (picked != 0 && m_latchedGesture == picked) ? 0 : picked;
        } else {
            m_latchedGesture = picked;
        }
    } else {
        // Leaving the selector while a momentary gesture is held drops it.
        if (!m_stickyGestures && m_gestureDir != 0) m_latchedGesture = 0;
        m_gestureDir = 0;
    }

    // ── Base hand shape ─────────────────────────────────────────────────────
    // Neutral (no gesture, nothing pressed) is a relaxed half-curl, NOT an open
    // palm: VRChat matches no pose to it, so it reports gesture 0.
    const float rc = m_restCurl;
    fIndex = fMiddle = fRing = fPinky = rc; fThumb = rc; thumbOnPad = false;
    switch (m_latchedGesture) {
        case 1: fThumb=1; fIndex=1; fMiddle=1; fRing=1; fPinky=1; thumbOnPad=true;  break; // fist
        case 2: fThumb=0; fIndex=0; fMiddle=0; fRing=0; fPinky=0; thumbOnPad=false; break; // open
        case 3: fThumb=0; fIndex=0; fMiddle=1; fRing=1; fPinky=1; thumbOnPad=false; break; // hand-gun
        case 4: fThumb=1; fIndex=0; fMiddle=0; fRing=1; fPinky=1; thumbOnPad=true;  break; // victory
        case 5: fThumb=1; fIndex=0; fMiddle=1; fRing=1; fPinky=1; thumbOnPad=true;  break; // finger-point
        case 6: fThumb=1; fIndex=0; fMiddle=1; fRing=1; fPinky=0; thumbOnPad=true;  break; // rock'n'roll
        case 7: fThumb=0; fIndex=1; fMiddle=1; fRing=1; fPinky=1; thumbOnPad=false; break; // thumbs-up
        default: break;                                                                  // neutral
    }
    // A finger a gesture closes rests just short of a full squeeze, so the
    // trigger / grip can still close it the rest of the way and let it back
    // out -- on every gesture, like a real Index. Still read as closed (> 0.75).
    // Static gestures keep the old fully closed, unmoving shape.
    const bool liveGesture = !(m_staticGestures && m_latchedGesture != 0);
    if (m_latchedGesture != 0 && liveGesture) {
        if (fIndex  >= 1.f) fIndex  = kGestureClosed;
        if (fMiddle >= 1.f) fMiddle = kGestureClosed;
        if (fRing   >= 1.f) fRing   = kGestureClosed;
        if (fPinky  >= 1.f) fPinky  = kGestureClosed;
    }

    // ── Real-Knuckles input tracking ────────────────────────────────────────
    // Each enabled input curls exactly the digit that touches it on a real
    // Index controller, on top of the base shape (gesture or neutral):
    //   trigger -> index (analog), grip -> middle/ring/pinky,
    //   A, B, system, thumbstick (moved/clicked), trackpad (touched/clicked)
    //   -> thumb down onto that surface.
    // Releasing returns the finger to the base shape. Inputs switched off in
    // the UI leave the fingers alone. The trackpad does not move the thumb
    // while it is being used to pick gestures.
    const int  mask = liveGesture ? m_fingerInputMask : 0;   // static gesture: inputs leave the hand alone
    const bool trkTrig = (mask & FI_Trigger) != 0, trkGrip = (mask & FI_Grip) != 0;
    const bool thumbA   = (mask & FI_A) && btnA;
    const bool thumbB   = (mask & FI_B) && btnB;
    const bool thumbSys = (mask & FI_System) && sysBtn;
    const bool stickUsed = fabsf(sxRaw) > 0.02f || fabsf(syRaw) > 0.02f || outs.stickClick;
    const bool padUsed    = outs.hasTouchpad ? (outs.padTouch || outs.padClick)
                                             : (gm == GlobalMode::Trackpad && stickUsed);
    const bool thumbStick = (mask & FI_Thumbstick) && stickMode == GlobalMode::Thumbstick && stickUsed;
    const bool thumbPad   = (mask & FI_Trackpad) && !gestureSelector && padUsed;
    auto curlToward = [](float base, float v) { return base + (1.f - base) * v; };

    {
        if (trkTrig) fIndex = curlToward(fIndex, trigVal);
        if (trkGrip) {
            fMiddle = curlToward(fMiddle, gripVal);
            fRing   = curlToward(fRing,   gripVal);
            fPinky  = curlToward(fPinky,  gripVal);
        }
        if (thumbA || thumbB || thumbSys || thumbStick || thumbPad) fThumb = 1.f;
    }

    // Trigger. value and click always work (real button action). The capacitive
    // touch is FINGER data, so it is gated on finger tracking: when finger
    // tracking is off we send NO capacitive touch at all, giving VRChat's own
    // gesture system a fully clean slate (the whole point of the toggle).
    h->UpdateScalarComponent(m_triggerValue, trigVal, 0);
    h->UpdateBooleanComponent(m_triggerClick, trigVal >= kTC, 0);
    if (m_fingerTracking)
        h->UpdateBooleanComponent(m_triggerTouch,
            (trkTrig && trigVal > 0.01f) || (fIndex > 0.15f), 0);
    else
        h->UpdateBooleanComponent(m_triggerTouch, false, 0);

    // Grip. value/force/click always work. Capacitive touch gated on finger
    // tracking, same reasoning as the trigger.
    h->UpdateScalarComponent(m_gripValue, gripVal, 0);
    h->UpdateScalarComponent(m_gripForce, gripVal, 0);
    h->UpdateBooleanComponent(m_gripClick, gripVal > 0.5f, 0);
    if (m_fingerTracking)
        h->UpdateBooleanComponent(m_gripTouch,
            (trkGrip && gripVal > 0.01f) || (fMiddle > 0.15f), 0);
    else
        h->UpdateBooleanComponent(m_gripTouch, false, 0);

    // Face buttons and system
    h->UpdateBooleanComponent(m_buttonA, btnA, 0);
    h->UpdateBooleanComponent(m_buttonB, btnB, 0);
    // Thumb capacitive on the A/B pads: FINGER data, gated on finger tracking.
    // When off, explicitly send false (not just skip) so no stale touch lingers.
    if (m_fingerTracking) {
        h->UpdateBooleanComponent(m_buttonATouch, thumbOnPad || thumbA, 0);
        h->UpdateBooleanComponent(m_buttonBTouch, thumbOnPad || thumbB, 0);
    } else {
        h->UpdateBooleanComponent(m_buttonATouch, false, 0);
        h->UpdateBooleanComponent(m_buttonBTouch, false, 0);
    }
    h->UpdateBooleanComponent(m_system,  sysBtn, 0);

    // Clear thumbstick and trackpad, then apply based on mode
    h->UpdateScalarComponent(m_thumbstickX, 0, 0);
    h->UpdateScalarComponent(m_thumbstickY, 0, 0);
    h->UpdateBooleanComponent(m_thumbstickClk,   false, 0);
    h->UpdateBooleanComponent(m_thumbstickTouch, false, 0);
    h->UpdateScalarComponent(m_trackpadX, 0, 0);
    h->UpdateScalarComponent(m_trackpadY, 0, 0);
    h->UpdateBooleanComponent(m_trackpadClk,   false, 0);
    h->UpdateBooleanComponent(m_trackpadTouch, false, 0);

    {
        float sx = NormAxis(m_isLeft ? g.sThumbLX : g.sThumbRX);
        float sy = NormAxis(m_isLeft ? g.sThumbLY : g.sThumbRY);
        // Routed stick click: lands on the thumbstick click component in
        // thumbstick mode and the trackpad click component in trackpad mode,
        // via the mode switch below -- one source button covers both.
        bool  pr = outs.stickClick;
        bool  tc = fabsf(sx) > 0.02f || fabsf(sy) > 0.02f || pr;

        switch (stickMode) {
        case GlobalMode::Thumbstick:
            h->UpdateScalarComponent(m_thumbstickX, sx, 0);
            h->UpdateScalarComponent(m_thumbstickY, sy, 0);
            h->UpdateBooleanComponent(m_thumbstickClk,   pr, 0);
            h->UpdateBooleanComponent(m_thumbstickTouch, tc, 0);
            break;
        case GlobalMode::Trackpad:
            h->UpdateScalarComponent(m_trackpadX, sx, 0);
            h->UpdateScalarComponent(m_trackpadY, sy, 0);
            h->UpdateBooleanComponent(m_trackpadClk,   pr, 0);
            h->UpdateBooleanComponent(m_trackpadTouch, tc, 0);
            break;
        default: break;
        }

        if (outs.hasTouchpad) {
            h->UpdateScalarComponent(m_trackpadX, outs.padTouch ? outs.padX : 0.f, 0);
            h->UpdateScalarComponent(m_trackpadY, outs.padTouch ? outs.padY : 0.f, 0);
            h->UpdateBooleanComponent(m_trackpadClk,   outs.padClick, 0);
            h->UpdateBooleanComponent(m_trackpadTouch, outs.padTouch || outs.padClick, 0);
        }

        if (m_thumbFreeze) {
            h->UpdateScalarComponent(m_thumbstickX, m_thumbFreezeX, 0);
            h->UpdateScalarComponent(m_thumbstickY, m_thumbFreezeY, 0);
            h->UpdateBooleanComponent(m_thumbstickTouch,
                fabsf(m_thumbFreezeX) > 0.01f || fabsf(m_thumbFreezeY) > 0.01f, 0);
        }
    }

    // Finger reporting is gated on the master finger-tracking toggle. When OFF
    // we report nothing here, so our data cannot fight external SteamVR gesture
    // bindings (the partial-curl interference). When ON we report per-finger
    // capacitive values -- index tracks trigger, others track grip, and trackpad
    // gestures override specific fingers as set above.
    if (m_fingerTracking) {
        h->UpdateScalarComponent(m_fingerIndex,  fIndex,  0);
        h->UpdateScalarComponent(m_fingerMiddle, fMiddle, 0);
        h->UpdateScalarComponent(m_fingerRing,   fRing,   0);
        h->UpdateScalarComponent(m_fingerPinky,  fPinky,  0);
        h->UpdateScalarComponent(m_fingerThumb,  fThumb,  0);

        // Skeleton consistent with the curls -- the channel VRChat animates
        // hands and detects gestures from. BOTH motion ranges every frame.
        if (m_skeletonHandle != vr::k_ulInvalidInputComponentHandle) {
            vr::VRBoneTransform_t bones[31];
            BuildHandPose(bones, fThumb, fIndex, fMiddle, fRing, fPinky, m_isLeft);
            // Both ranges use Valve's controller-fitted poses when available,
            // the way a real Index user makes gestures: the hand sits on the
            // controller and each finger lifts off (curl 0 -> Valve's open
            // pose) or closes (curl 1 -> the grip / free-air fist), the thumb
            // rests on A or lifts, and any input still moves its finger live
            // (thumb riding the stick / pad, trigger, grip) on every gesture.
            // Range 0 (WithController): SteamVR's controller view. Range 1
            // (WithoutController): the only range VRChat animates avatar hands
            // from (rotations only).
            fitted::HandInput hin;
            hin.thumb = fThumb; hin.index = fIndex; hin.middle = fMiddle; hin.ring = fRing; hin.pinky = fPinky;
            hin.rest = m_restCurl;
            if (thumbA)          hin.target = fitted::TT_A;
            else if (thumbB)     hin.target = fitted::TT_B;
            else if (thumbSys)   hin.target = fitted::TT_System;
            else if (thumbStick) hin.target = fitted::TT_Thumbstick;   // thumbstick mode only
            else if (thumbPad)   hin.target = fitted::TT_Trackpad;     // trackpad mode only
            else if (thumbOnPad) hin.target = fitted::TT_Rest;
            hin.sx = sxRaw; hin.sy = syRaw; hin.click = outs.stickClick;
            if (thumbPad && outs.hasTouchpad) { hin.sx = outs.padX; hin.sy = outs.padY; hin.click = outs.padClick; }
            vr::VRBoneTransform_t withCtl[31], freeHand[31];
            const bool fit0 = fitted::Enabled() && fitted::Build(withCtl, m_isLeft, hin);
            hin.freeHand = true;
            // Static gestures: VRChat gets the old fixed gesture shape.
            const bool fit1 = fitted::Enabled() && fitted::UseInVrc() && liveGesture &&
                              fitted::Build(freeHand, m_isLeft, hin);
            vr::VRDriverInput()->UpdateSkeletonComponent(
                m_skeletonHandle, (vr::EVRSkeletalMotionRange)0, fit0 ? withCtl : bones, 31);
            vr::VRDriverInput()->UpdateSkeletonComponent(
                m_skeletonHandle, (vr::EVRSkeletalMotionRange)1, fit1 ? freeHand : bones, 31);
        }
    }
}
