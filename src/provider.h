#pragma once
#include <openvr_driver.h>
#define WIN32_LEAN_AND_MEAN // must precede windows.h so it doesn't pull in the
                            // old winsock.h, which conflicts with winsock2.h
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#include <Xinput.h>
#include <memory>
#include <chrono>
#include <atomic>
#include <thread>
#include <string>
#include <functional>
#include <mutex>
#include <deque>
#include "rig_pose_math.h"
#include "controller_device.h"
#include "tracker_device.h"
#include "Shared/xk_input_link.h"

extern "C" __declspec(dllexport) void* HmdDriverFactory(const char*, int*);

class BatonVRProvider : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError   Init(vr::IVRDriverContext* pContext) override;
    void               Cleanup()                            override;
    const char* const* GetInterfaceVersions()               override;
    void               RunFrame()                           override;
    bool               ShouldBlockStandbyMode()             override { return false; }
    void               EnterStandby()                       override {}
    void               LeaveStandby()                       override {}

    // Shared state -- written by RunFrame, read by the pipe thread for STATUS
    std::atomic<bool>  m_paused{false};
    std::atomic<int>   m_globalMode{0};
    std::atomic<int>   m_leftAxisMode{0};
    std::atomic<int>   m_rightAxisMode{0};
    std::atomic<float> m_hmdX{0}, m_hmdY{0}, m_hmdZ{0}, m_hmdYaw{0};
    std::atomic<bool>  m_hmdConnected{false};
    std::atomic<bool>  m_running{false};
    std::atomic<int>   m_xInputIndex{0};
    std::atomic<int>   m_totalEventsReceived{0};
    std::atomic<int>   m_hapticEventsReceived{0};
    std::atomic<int>   m_vibScale{100};      // vibration strength percent (0-200)
    std::atomic<int>   m_leftStickMode{-1};  // -1=global, 0=position, 1=thumbstick, 2=trackpad
    std::atomic<int>   m_rightStickMode{-1};

private:
    std::unique_ptr<ControllerDevice> m_left;
    std::unique_ptr<ControllerDevice> m_right;
    std::unique_ptr<TrackerDevice> m_trkHips;
    std::unique_ptr<TrackerDevice> m_trkChest;
    std::unique_ptr<TrackerDevice> m_trkFootL;
    std::unique_ptr<TrackerDevice> m_trkFootR;
    std::unique_ptr<TrackerDevice> m_trkKneeL;
    std::unique_ptr<TrackerDevice> m_trkKneeR;

    std::atomic<bool> m_captureConnected{false};
    // The controller has a touchpad (PlayStation): it supplies both trackpads, and the
    // sticks have no trackpad mode.
    std::atomic<bool> m_touchpadPad{false};
    // Setting (TOUCHPADTRACK): use the touchpad as the trackpads (default). Off: the
    // touchpad is ignored and the sticks get their trackpad mode back, as on other controllers.
    std::atomic<bool> m_touchpadAsTrackpad{true};
    bool TouchpadTrackpads() const { return m_touchpadPad.load() && m_touchpadAsTrackpad.load(); }
    uint32_t m_captureSingles=0;

    // ── Remappable bindings ──────────────────────────────────────────────
    // Buttons and press types form a 7x3 grid; each cell holds an Action id.
    // 0 = no action. Set from the UI via the SETBIND pipe command.
    enum class Btn   : int { DUp=0, DDown, DLeft, DRight, L3, R3, Guide,
                             A, B, X, Y, LB, RB, LT, RT, View, Menu };
    enum class Press : int { Single=0, Double, Long };
    enum class Act   : int {
        None=0, CycleLeftAxis, CycleRightAxis,
        ToggleLeftStick, ToggleRightStick,
        LeftStickTrackpad, RightStickTrackpad,
        ResetPose, TogglePitch, ToggleHeadpat,
        TogglePositionLock, LeftStickClick, RightStickClick,
        ToggleHmdPosition, ToggleFullBody, TogglePoseMode, CyclePose, CyclePoseB,
        SavePoseA, SavePoseB, DeletePose, SnapLieDown, CycleTracker, ToggleBothFeet,
        CameraCapture, COUNT
    };
    static constexpr int kNumButtons = 17;
    static constexpr int kNumPress   = 3;
    static constexpr int kNumCtx     = 2;  // 0 = position mode, 1 = thumb/trackpad
    // bindings[button][press][context]. When m_bindPerMode[b] is false only
    // context 0 is used regardless of the current stick mode.
    std::atomic<int> m_bindings[kNumButtons][kNumPress][kNumCtx];
    std::atomic<int> m_bindPerMode[kNumButtons]; // 0/1: separate actions per mode

    // ── VR output routing ────────────────────────────────────────────────
    // Each VR controller output is driven by a chosen physical button
    // (or -1 for none). Stick click is NOT here: it lives in Act as
    // LeftStickClick/RightStickClick so it stays an ordinary remappable
    // action on L3/R3 (default) rather than a fixed essential output.
    enum class VROut : int { LTrigger=0, RTrigger, LGrip, RGrip,
                             LA, LBtnB, RA, RBtnB, LSys, RSys, COUNT };
    static constexpr int kNumVrOuts = (int)VROut::COUNT;
    std::atomic<int> m_vrOutSource[kNumVrOuts]; // Btn index or -1

    // Restores every binding, per-mode flag, and VR output route to the
    // built-in defaults. Called from Init() and from the RESETCONTROLS
    // pipe command.
    void SetDefaultBindings();

    // Per-button press detection state
    bool  m_btnDown[kNumButtons]     = {};
    bool  m_btnArmed[kNumButtons]    = {};
    bool  m_btnLongDone[kNumButtons] = {};
    bool  m_btnSuppress[kNumButtons] = {};
    float m_btnHoldSec[kNumButtons]  = {};
    std::chrono::steady_clock::time_point m_btnArmTime[kNumButtons]{};

    // Positioning lock state (used by TogglePositionLock action)
    bool  m_dpadFreezeActive = false;
    float m_frozenRightX = 0.f, m_frozenRightY = 0.f;

    void DoAction(int act, const XINPUT_GAMEPAD& g,
                  const std::function<void()>& vibrate);

    static constexpr float kLongPressSec = 0.50f;
    static constexpr int   kDoublePressMs = 350;

    // Scoped resets used by Y (current axis set / selected tracker only) and
    // by the master reset (all == true: every sub-mode of the active mode).
    void ResetHmdLookAxes(bool all);
    void ResetHmdMoveAxes(bool all);
    void TogglePositionFreeze(const XINPUT_GAMEPAD& g, const std::function<void()>& vibrate);
    void ResetTrackerOffsets(bool all);
    void ResetHands();
    void MasterReset(const std::function<void()>& vibrate);
    // Master reset combo: hold D-pad left + Y together for kLongPressSec.
    // While the combo is held, both buttons are withheld from the binding
    // engine so neither fires its own single/double/long action.
    bool  m_masterComboActive  = false;
    bool  m_masterComboDone    = false;
    float m_masterComboHoldSec = 0.f;

    // Headpat mode: snaps right controller to palm-down pose; toggling off
    // restores the full controller state saved at activation
    bool     m_headpatActive       = false;
    ArmState m_savedRightArm{};    int      m_savedRightAxisMode  = 0;
    int      m_savedGlobalMode     = 0;
    int      m_savedRightStickMode = -1;

    // Headpat applies the official Open gesture (internal id 2 = VRChat
    // HandOpen) while active. The gesture it replaced is restored on release
    // -- unless a different gesture was picked during headpat, which stays.
    static constexpr int kHeadpatGesture = 2;
    // Developer debug log (UI console): ring buffer read with GETLOG.
    std::atomic<bool> m_debug{false};
    std::mutex m_logMutex;
    std::deque<std::pair<uint64_t, std::string>> m_log;
    uint64_t m_logSeq = 0;
    std::chrono::steady_clock::time_point m_logStart = std::chrono::steady_clock::now();
    int m_loggedGesture[2] = { -1, -1 };
    void DebugLog(const char* fmt, ...);
    std::string GetLogJson(uint64_t after);
public:
    static constexpr int kActionCount = 25; // Act::COUNT (checked in provider.cpp)
private:
    int      m_headpatPrevGesture = 0;
    bool     m_headpatGestureOn   = false;
    void     SyncHeadpatGesture();   // per frame: apply / restore on edges
    void     EndHeadpat();           // turn headpat off, restoring arm + modes
    // Right-stick ownership: headpat coexists with tracker mode and HMD look;
    // whichever of them was activated LAST owns the right stick.
    enum class RightOwner { None, Headpat, Tracker, Look };
    uint64_t m_modeSeq = 0, m_headpatSeq = 0, m_fbtSeq = 0, m_lookSeq = 0;
    RightOwner RightStickOwner() const;
    // Where a stick lands when you EXIT a mode (HMD look / tracker mode /
    // trackpad on the right; HMD move / left foot / trackpad on the left):
    // 0 = thumbstick (default), 1 = position, 2 = whatever the stick was in
    // when that mode was turned on. Set from the UI (EXITSTICK).
    std::atomic<int> m_exitStickMode{0};
    int  m_rightPrevLook = 1, m_rightPrevFbt = 1, m_rightPrevPad = 1;   // GlobalMode values
    int  m_leftPrevMove  = 1, m_leftPrevFoot = 1, m_leftPrevPad  = 1;
    int  ExitStickTarget(int prev) const;
    void ExitRightStick(int prev);

    // HMD look: right-stick X turns about the body flip axis, headset only.
    // Right-stick Y retains the existing pitch path; R3 selects short reach.
    double m_kneeSwivel[2]{}, m_kneeBend[2]{-1,-1}, m_currentKneeBend[2]{};
    rig::Vec m_kneeFootAdjustment[2];
    rig::KneeFold m_kneeFold[2];
    rig::Vec m_kneeControl[2];
    // Head-only toggle compensation, independent of the captured body facing.
    rig::Vec m_hipHeadBias, m_recalledHipHead;
    rig::Vec m_hipPivotShift{}; double m_hipPivotYaw=0; bool m_hipPivotValid=false; // hip follow: turns about the shifted head
    rig::Vec m_lastViewShift{}; bool m_lastViewShiftValid=false; // the view's sideways shift, kept by a recall
    bool m_hipRecallPending=false, m_hipTogglePending=false;
    double m_lastBodyYaw=0;
    double m_hipFollowYaw=0;
    bool m_hipFollowLatched=false;
    bool m_hipHeadXZFollow = false; // retained across mode changes
    bool  m_hmdLookActive  = false;
    rig::Vec m_moveVelocity;
    float m_hmdYawOffset   = 0.f;
    float m_hmdPitchOffset = 0.f;
    float m_hmdLean        = 0.f; // recline arc -1=forward bend..1=lying back, HMD move lean sub-mode
    // Straight bend (HMD move sub-mode 3): tips you down/forward from exactly
    // where you are, with no backward arc -- for reaching something just below
    // you. -1..1.
    std::atomic<bool> m_requestedShortArcs{false};
    bool m_activeShortArcs=false; // latched at the start; avoids a mid-pose jump
    float m_hmdBend        = 0.f;
    int   m_hmdLookSub     = 0;    // HMD look sub-mode: 0=look, 1=bend (R3 cycles)
    bool  m_lookR3Was      = false;
    float m_leanFlip       = 0.f;  // 0 = face up, 1 = rolled 180 to face the floor
    rig::Quat m_snapHeadReference;
    rig::Quat m_bendReference;
    bool m_bendReferenceValid=false, m_captureBendReference=false;
    bool m_rollAnchorLatched=false;
    rig::Vec m_reachOffset;
    rig::Quat m_reachRotation;
    bool m_reachSessionActive=false, m_reachRearmed=false, m_commitReach=false;
    float m_reachStartLookYaw=0.f, m_reachStartLookPitch=0.f;
    rig::Vec m_trackingAnchor;
    bool m_trackingMappingActive=false;
    bool m_lookSessionActive=false;
    double m_lookHeading=0;
    rig::Vec m_lookAnchor; // raw head position captured once, never chased

    float m_bendAnchorYaw = 0.f;
    float m_snapYaw = 0.f; // independent snap facing, retained when flipping
    float m_leanAnchorYaw  = 0.f; // yaw snapshot captured on entering lean sub-mode (frozen, no wobble)
    // Snap's chest/feet back-forward offset, computed ONCE at snap time directly
    // in WORLD space using m_leanAnchorYaw -- the SAME yaw reference the head's
    // own lean direction uses. This guarantees the body and head always agree on
    // which way is "backward", regardless of what the LIVE yaw does afterward
    // (a local value re-rotated by the live yaw would disagree with the head's
    // frozen anchor).
    float m_snapChestWX = 0.f, m_snapChestWZ = 0.f;
    float m_snapFeetWX  = 0.f, m_snapFeetWZ  = 0.f;
    // True when m_hmdLean was set by the instant lie-down SNAP rather than by
    // actively pushing the lean stick. The counter-offset (which shifts the
    // WHOLE body to keep it "planted" while the head arcs away) is meant for
    // the smooth, continuous, stick-driven recline -- applying it to a snap's
    // value as well pushes the whole already-final body an extra ~0.5-0.9 m
    // (the full lean distance) away from where it was placed, which is what
    // made the snap look broken. Cleared the moment you push the lean stick,
    // so continuing to recline further after a snap still works normally.
    bool m_leanFromSnap = false;
    int   m_hmdMoveSub     = 0;   // HMD move sub-mode: 0=Y, 1=Z, 2=lean(roll)
    static constexpr float kLookPitchMax = 1.05f;  // ~60 deg up/down
    static constexpr float kLookSpeed    = 1.20f;  // rad/sec at full stick

    // HMD positional move mode (long-press D-pad left). Left stick X drives the
    // HMD X offset; left stick Y drives Y, or Z when m_hmdPosZMode is on
    // (toggled by L3 while this mode is active). Offsets are in metres and are
    // added to the HMD position by the pose hook.
    bool  m_hmdPositionActive = false;
    bool  m_hmdMoveOwnsLeft = false;
    // One atomic configuration: 1000 = enabled, low digits = threshold degrees.
    // "Body stays when the head turns": 1000 + limit degrees when on, else the limit only.
    // On, the body keeps its facing (m_bodyYaw) whatever the head does; the look stick
    // stops at the limit. Off: the body always faces the head (yaw).
    std::atomic<int> m_bodyStayConfig{60};
    double m_lastViewYaw=0; bool m_lastViewYawValid=false; // where the view looks (last frame)
    std::atomic<bool> m_reclineFollows{false}; // body stays off: a recline follows the head up to 30 degrees
    bool m_reclineBlendActive=false; double m_reclineOffset=0, m_reclineW=1, m_reclineLastLive=0;
    double m_bodyYaw=0; bool m_bodyYawValid=false; bool m_recenterBody=false;
    // Whether the headset is tracked (rig::HeadTracking). Before its first tracked pose the
    // controllers and trackers report "not tracking" instead of standing at the play
    // area's centre; the kept body facing is only taken from a steadily tracked headset.
    rig::HeadTracking m_headTracking;
    std::atomic<bool> m_diagHeadTracked{false};   // STATUS
    rig::HeadTurn m_headTurn;   // the head's turn from the body: look stick (every turn) + real head
    bool m_rebaseHeadTurn=false;   // count the head's turn afresh next frame (pose recall)
    // Sets the look yaw (radians, any number of turns); the head's counted turn follows it.
    void SetLookYaw(double total) {
        m_headTurn.look=total;
        m_hmdYawOffset=(float)rig::wrapLookYaw(total);
    }
    // The look yaw folded into a lie-down's facing ("body stays" off: the body faces the head),
    // given back when the lie-down ends, so the view and body keep their direction.
    double m_snapLookYaw=0;
    void RestoreSnapLook() {
        if(m_snapLookYaw!=0) SetLookYaw(m_headTurn.look+m_snapLookYaw);
        m_snapLookYaw=0;
    }
    std::atomic<float> m_diagHeadTurn{0};   // STATUS: the same in degrees
    // Body stays on: where the body's facing may change (a body reset, or a new facing taken
    // while a pose is on). A pose keeps the facing it started with, like body stays off:
    // upright, and a recline or forward bend up to 30 degrees with "follow the head while
    // reclining a little" on; the same in the lie-down (sitting, or reclined a little from
    // there). Nothing is left behind either way. Never during a side turn or a short lean.
    bool BodyTurnAllowed() const {
        if (m_rollAnchorLatched || std::fabs(m_leanFlip) > 1e-4f) return false;
        if (std::fabs(m_hmdBend) > 1e-4f || m_reachSessionActive) return false;
        if (!m_reclineFollows.load()) return std::fabs(m_hmdLean) < 1e-4f;
        return std::fabs(m_hmdLean) <= 1.f/3.f + 1e-6f;
    }
    // The body does not turn with the head right now: body stays on, or off while a pose
    // holds the facing. Off, the body turns with the head when upright (also sitting in the
    // lie-down) and, with the follow option, in a recline up to 30 degrees.
    bool BodyHeld() const {
        if (BodyStays()) return true;
        if (m_rollAnchorLatched || std::fabs(m_leanFlip) > 1e-4f) return true;
        if (std::fabs(m_hmdBend) > 1e-4f || m_reachSessionActive) return true;
        if (std::fabs(m_hmdLean) < 1e-4f) return false;
        return m_snapActive || !m_reclineFollows.load() || std::fabs(m_hmdLean) > 1.f/3.f;
    }
    bool BodyStays() const { return m_bodyStayConfig.load()>=1000; }
    double HeadTurnLimit() const { return (m_bodyStayConfig.load()%1000)*rig::pi/180.0; }
    // The body's yaw when nothing else (pose, bend, hip follow) fixes it: its kept facing
    // while "body stays" is on, else the head's.
    float FacingYaw() const { return BodyStays() && m_bodyYawValid ? (float)m_bodyYaw : FollowingYaw(); }

    bool HmdMoveOwnsLeft() const { return m_hmdPositionActive && m_hmdMoveOwnsLeft; }
    float FollowingYaw() const { return (float)rig::followingYaw(m_hmdYaw.load(),m_hmdYawOffset); }

    bool  m_hmdPosZMode       = false; // false: stickY->Y, true: stickY->Z
    bool  m_l3WasDown         = false; // for L3 rising-edge in position mode

    // Full-body trackers. Control model:
    //   RIGHT stick always controls one tracker, selected by D-pad right
    //   (single press) cycling: hips -> chest -> right foot -> hips.
    //   LEFT stick is normally your usual locomotion (position/thumbstick/HMD
    //   modes via D-pad left). Double-pressing D-pad right toggles the LEFT
    //   stick to control the LEFT FOOT (for two-foot dancing). It is released
    //   back to locomotion by double-pressing D-pad right again, or by any
    //   press/long-press of D-pad left (which reclaims the left side normally).
    bool  m_fbtActive     = false;
    int   m_fbtRightSel   = 0;     // 0=hips, 1=chest, 2=right foot (right stick)
    bool  m_fbtLeftFoot   = false; // left stick controls left foot when true
    // Offsets: [tracker 0..3][ x,y,z, yaw,pitch,roll ]; 0=hips 1=chest 2=leftfoot 3=rightfoot
    float m_fbtOff[6][6] = {}; // 0=hips,1=chest,2=footL,3=footR,4=kneeL,5=kneeR
    int   m_fbtAxisSetR  = 0;      // right stick axis set (per selected tracker)
    int   m_fbtAxisSetL  = 0;      // left stick axis set (left foot)
    // Saved on tracker-mode EXIT so re-entering restores the same selection.
    int   m_savedFbtRightSel = 0;
    int   m_savedFbtAxisSetR = 0;
    int   m_savedFbtAxisSetL = 0;
    bool  m_fbtSelSaved      = false;
    bool  m_fbtL3Was = false, m_fbtR3Was = false;
    // Latching toggle (D-pad down while in tracker mode): when true, EXITING
    // tracker mode disconnects the trackers (drops to Off, so GoGo Loco etc.
    // work). When false (default), exiting keeps them connected holding the
    // posed body (Active-but-hands-free). Trackers are always connected while
    // IN tracker mode regardless; this only affects what happens on exit.
    // Persistent tracker disconnect. When true, ALL trackers are disconnected
    // and stay that way -- even in tracker mode and across re-entry -- so GoGo
    // Loco etc. work. Toggled only by D-pad down long-press in tracker mode.
    bool  m_trackersDisconnected = false;
    float m_bodyIdlePhase = 0.f; // advancing phase for whole-body idle motion
    std::atomic<bool> m_armIdleOn{true}; // UI toggle: idle motion on the arms/hands
    std::atomic<float> m_idleAmpScale{1.0f}; // UI slider: idle amplitude multiplier
    // UI toggle: when true, the four modes (HMD move, HMD look, tracker, pose) are
    // mutually exclusive -- entering one exits the others. EXCEPTION: HMD move and
    // HMD look may always coexist (different sticks, no button collision).
    std::atomic<bool> m_modeExclusive{true};
    // One workflow: saved avatar size + session-local comfortable head height.
    // Access m_standingCalibration under s_rigMutex; RunFrame publishes a
    // coherent hook command after constructing the corresponding rig.
    rig::StandingCalibration m_standingCalibration;
    rig::BodyDimensions m_dimensions;
    bool m_customDimensions=false;
    unsigned long long m_appliedCalibrationRevision=0;
    uint64_t m_driverSession=0;

    // ── VRChat OSC camera control ───────────────────────────────────────────
    // Double-tap BOTH triggers together: 1st double-tap opens a Photo-mode
    // flying camera positioned in front of where you're looking; 2nd
    // double-tap captures. We read VRChat's OWN reported head pose (OSC in on
    // 9001) rather than our raw OpenVR head position, because VRChat's in-game
    // world space (where the camera lives) is NOT the same coordinate frame as
    // our OpenVR tracking space -- they differ by your avatar's position,
    // facing, and world scale.
    SOCKET m_oscSendSock = INVALID_SOCKET; // UDP, sends TO VRChat on 9000 (send only)
    bool   m_oscInitDone = false;

    bool   m_camComboWasDown = false;
    bool   m_camComboArmed = false;
    std::chrono::steady_clock::time_point m_camComboLastPress;
    // Camera command sequence. The camera itself must already exist (opened
    // from the action menu) -- OSC cannot reliably spawn it, so we don't try.
    // This just undocks the lens and repositions it.
    int    m_camSeqStep = 0; // 0 = idle
    std::chrono::steady_clock::time_point m_camSeqNext;
    static constexpr float kCamStepSec  = 0.20f;
    static constexpr float kCamDistance = 0.8f; // metres in front of your view

    // Saved "camera pose": the arm/controller positions and stick modes applied
    // automatically whenever the camera is opened, so your hands are already
    // holding the camera the way you like it.
    ArmState m_camPoseLeftArm{}, m_camPoseRightArm{};
    int      m_camPoseLeftGesture = 0, m_camPoseRightGesture = 0;
    int      m_camPoseLeftStick = -1, m_camPoseRightStick = -1;
    int      m_camPoseLeftAxis = 0, m_camPoseRightAxis = 0, m_camPoseGlobal = 0;
    bool     m_hasCamPose = false;
    // Lie-down SNAP head offsets, in world space, computed once at snap time
    // from the same anchor yaw the lean uses. The lean arc alone cannot reach
    // the floor (its radius is far smaller than head height), so the snap needs
    // its own explicit drop/back offset to actually lay the head down.
    bool     m_snapActive = false;   // currently snapped to a lying pose
    bool     m_snapProne  = false;   // false = on your back, true = face down
    // D-pad down cycle in tracker mode: 1 = sitting on the floor (after the 1st
    // press), 2 = lying on the back (2nd), 3 = turned over (3rd); the 4th press
    // stands up and returns to 0. Using the recline while snapped sets it to 1:
    // the next press lies down (face up) again, then turns over, then stands.
    int      m_snapStep   = 0;
    float    m_snapHeadDown = 0.f;   // metres down to floor level
    float    m_snapHeadWX = 0.f, m_snapHeadWZ = 0.f; // world backward offset
    void SaveCamPoseToRegistry();
    void LoadCamPoseFromRegistry();
    void ApplyCamPose();

    void OscInit();
    void OscShutdown();
    void OscSendBool(const char* addr, bool v);
    void OscSendInt(const char* addr, int v);
    void OscSendString(const char* addr, const char* s);
    void OscSendFloats(const char* addr, const float* vals, int count);
    void CameraGestureCheck(const XINPUT_GAMEPAD& g);
    void FireCameraOpen();
    void FireCameraCapture();
    void CameraSeqStep();
    // Manual body vertical SCALE, adjusted live from the UI. Multiplies every
    // tracker's distance-below-the-head, so the body STRETCHES down from the
    // fixed HMD anchor to reach the floor (a scale, not a translation -- the head
    // stays put, the feet move). 1.0 = default reference body.
    std::atomic<float> m_bodyScale{1.f};
    static constexpr float kFbtMoveSpeed = 0.40f;  // metres/sec
    // How far DOWN the arm/shoulder anchor is allowed to follow the body as it
    // sinks (metres, negative = down). Scaled to a fraction of max arm reach
    // (kAL=0.65 m) so the hands always keep enough reach headroom to move up and
    // to headpat. At 65% the anchor can drop ~0.42 m; the trackers/avatar sink
    // further (they are NOT clamped), only the arm anchor stops here.
    static constexpr float kArmFollowFrac = 0.65f;         // fraction of arm length
    static constexpr float kArmFollowMinY = -(0.65f * 0.65f); // -(frac * kAL) = -0.4225 m
    static constexpr float kFbtRotSpeed  = 1.20f;  // rad/sec

    // ── Pose save/recall ────────────────────────────────────────────────────
    // A saved pose captures the whole body+hands+mode state. Slots 0..4 map to
    // UI slots 1..5. Persisted to registry so poses survive across sessions.
    struct PoseSlot {
        bool     used = false;
        float    off[6][6] = {};   // tracker offsets (hips,chest,footL,footR,kneeL,kneeR)
        int      axisSetR = 0, axisSetL = 0, rightSel = 0;
        int      leftStickMode = -1, rightStickMode = -1, globalMode = 0;
        int      leftAxisMode = 0, rightAxisMode = 0; // DriveMode per stick (positioning axis)
        ArmState leftArm{}, rightArm{};
        int      leftGesture = 0, rightGesture = 0; // latched hand shapes
        bool     headpatOn = false;   // was headpat active when saved
        ArmState headpatArm{};        // the right-arm pose headpat was in (if on)
        // HMD state so a saved pose captures a full lie-down / reclined view.
        float    hmdPosX = 0.f, hmdPosY = 0.f, hmdPosZ = 0.f; // manual move offset
        float    hmdLean = 0.f;       // recline arc value
        float    hmdYaw = 0.f, hmdPitch = 0.f; // view look offsets
        float bend = 0.f, flip = 0.f, anchorYaw = 0.f, snapYaw = 0.f;
        float bendAnchorYaw = 0.f;
        bool snapActive = false;
        rig::Quat snapHeadReference;
        // Append-only extension: older saved poses retain their prefix.
        rig::Quat bendReference;
        bool bendReferenceValid=false, rollAnchorLatched=false;
        rig::Vec reachOffset;
        rig::Quat reachRotation;
        bool reachSessionActive=false;
        float reachStartLookYaw=0.f, reachStartLookPitch=0.f;
        double kneeSwivel[2]{}, kneeBend[2]{-1,-1};
        rig::KneeFold kneeFold[2];
        double hipFollowYaw=0;
        uint64_t hipFollowFlags=0; // bit 0: enabled; bit 1: captured heading; bit 2: explicit displacement
        rig::Vec hipHeadDisplacement; // append-only saved head contribution
        uint64_t shortLeanFlags=0; // bit 0: successive arcs; old slots default to tangent
        // Headpat pose: rightGesture is the VISIBLE gesture; this is the one
        // headpat restores on release. Valid when headpatFlags bit 0 is set.
        int32_t  headpatPrevGesture=0;
        uint32_t headpatFlags=0;   // bit 1: headpatStickMode/AxisMode valid
        // The right stick / axis mode headpat itself was in (e.g. thumbstick
        // after pressing B during headpat). Older slots recall Position / Y+X.
        int32_t  headpatStickMode=0;
        int32_t  headpatAxisMode=0;
        rig::Quat bodyTurn;          // turning over (m_bodyTurn); valid with bodyTurnFlags bit 0
        uint32_t bodyTurnFlags=0;
        double   facingYaw=0;        // the body's facing when saved; valid with facingFlags bit 0
        uint32_t facingFlags=0;
    };
    static constexpr int kNumPoseSlots = 5;
    static constexpr int kNumPoseBanks = 2; // 0 = X button, 1 = D-pad right
    PoseSlot m_poseSlots[kNumPoseBanks][kNumPoseSlots];
    bool     m_poseModeActive = false;
    int      m_poseCurrent[kNumPoseBanks] = { -1, -1 }; // last applied slot per bank
    int      m_poseLastBank = -1; // which bank was cycled most recently (for delete)
    float m_hmdPosX = 0.f, m_hmdPosY = 0.f, m_hmdPosZ = 0.f;
    static constexpr float kPosMoveSpeed = 0.60f;  // metres/sec at full stick
    // Recline arc (HMD move lean sub-mode). Lean value ramps 0..1; at full lean
    // the view pitches up ~90 deg and the head sinks back and down onto a pillow.
    static constexpr float kLeanSpeed    = 0.60f;  // lean units/sec at full stick
    std::atomic<float> m_sideFadeDeg{45.f}; // UI: a side turn up to this (degrees, 0 = off) fades as the recline is undone
    // One stick axis at a time where a stick drives two rotations (recline and turning
    // over, a tracker's two rotation axes, a knee's swivel and bend). Pushed diagonally,
    // two rotations at once combine into a twist about a slanted axis that neither
    // direction asks for. The axis pushed further wins; the other must clearly overtake
    // it (1.5x) to take over, so a stick held near 45 degrees does not flicker.
    struct AxisLock {
        int axis=0; // 0 none, 1 X, 2 Y
        void apply(float& x,float& y) {
            const float ax=fabsf(x), ay=fabsf(y);
            if(ax<0.01f && ay<0.01f) { axis=0; return; }
            if(axis==0) axis=ax>=ay?1:2;
            else if(axis==1 && ay>ax*1.5f) axis=2;
            else if(axis==2 && ax>ay*1.5f) axis=1;
            if(axis==1) y=0.f; else x=0.f;
        }
    };
    AxisLock m_leanLock, m_trackerLockR, m_trackerLockL;
    // Turning over (HMD move lean, stick X; the snap's turn over), accumulated about the
    // back's axis as it is at that moment, in the body's yaw frame (rig::turnFurther).
    // A later recline or bend then works in the turned body's own frame: lying on the
    // side, it curls the back along the floor instead of sitting up sideways.
    // m_leanFlip keeps counting the half-turns for STATUS and face-down checks.
    rig::Quat m_bodyTurn;
    rig::Vec m_bodyAnchor{}; bool m_bodyAnchorValid=false;
    // "Body stays": where the body stands (x, z), while the head moves on its own.
    // The pose set aside by the snap's first press (tracker edits, knees, hip-to-head,
    // HMD move position). The snap starts from a clean body; standing up (4th press)
    // puts this pose back. Dropped by a tracker reset or a pose recall while snapped.
    struct SnapLayer {
        bool valid=false;
        float off[6][6]{};
        double kneeSwivel[2]{}, kneeBend[2]{-1,-1};
        rig::KneeFold kneeFold[2];
        rig::Vec hipHeadBias, recalledHipHead, hipPivotShift;
        bool hipRecallPending=false, hipTogglePending=false, hipFollowLatched=false;
        double hipFollowYaw=0;
        float hmdPos[3]{};
    } m_snapLayer;
    void SetFlip(float flip) { m_leanFlip=flip; m_bodyTurn=rig::flipTurn(m_hmdLean,flip); }
    // Recline and forward bend turn the back about the hips (rig::build): the radius is
    // the hip-to-head length, so it follows the body size and the measurements.
    // Straight bend: how far the head drops and moves forward at full bend.
    // Straight bend: a SMALL forward rotation about X, pivoting at about chest
    // height -- not a wide sweeping arc. The rotation and the small amount of
    // travel it produces are derived from one angle, so they stay physically
    // consistent: the head tips forward and, because the pivot is below it,
    // moves slightly forward and down as a consequence.
    static constexpr float kBendMaxAngle = 0.60f;  // radians (~35 deg) max tip
    static constexpr float kBendPivotR   = 0.35f;  // metres head-to-pivot (chest)
    // One-press lie-down snap offsets (metres, relative to standing defaults).
    // A lying person laid flat: hips/chest drop to the floor, chest & head go
    // back (toward the pillow), feet extend forward. Tune to taste.
    static constexpr float kLieHipDrop   = -0.45f; // hips down to floor (raised so not below floor)
    static constexpr float kLieChestDrop = -0.20f; // chest down to floor
    static constexpr float kLieChestBack = 0.15f; // chest-to-head distance (direction comes from yaw, not this sign)
    static constexpr float kLieFeetFwd   = 0.60f; // feet-away-from-head distance (direction comes from yaw, not this sign)
    static constexpr float kLieFeetLift  =  0.85f; // feet up from standing-floor to bed

    // ── HMD pose interception ────────────────────────────────────────────
    // All SteamVR drivers share vrserver.exe. The HMD's own driver reports its
    // pose by calling IVRServerDriverHost::TrackedDevicePoseUpdated. We hook
    // that one vtable entry so that, whenever any driver submits a pose for the
    // HMD (device index 0), we rotate it by the current look offset before
    // vrserver receives it. Ownership stays with the HMD's driver -- we only
    // edit the pose in transit -- which is what lets a controller driver move
    // the headset when it cannot legitimately submit poses for it itself. This
    // is the OpenVR-era equivalent of an OpenXR layer, and being driver-side it
    // works in OpenVR apps like VRChat without touching the game.
    using FnPoseUpdated = void(*)(void* self, uint32_t unWhichDevice,
                                  const vr::DriverPose_t& newPose,
                                  uint32_t unPoseStructSize);
    void InstallHmdHook();
    static void HookedPoseUpdated(void* self, uint32_t unWhichDevice,
                                  const vr::DriverPose_t& newPose,
                                  uint32_t unPoseStructSize);
    struct SharedRigPose {
        bool rawValid = false;
        uint64_t rawTick=0;
        bool rawTrackingOK=false;
        int rawResult=0;           // vr::ETrackingResult of the last valid headset pose
        rig::Vec rawPosition;
        rig::Quat rawRotation;
        rig::Vec headOffset;
        rig::Vec trackingAnchor;
        rig::Quat headRotation;
        rig::Quat lookRotation; // world-space, fixed against physical head shaking
        rig::Vec lookAnchor;
        bool holdHeight=false;
        double referenceHeadY=0;

    };
    static std::mutex s_rigMutex;
    static SharedRigPose s_rigPose;
    struct LookDiagnostic {
        uint64_t sequence=0;
        vr::DriverPose_t input{}, output{};
        SharedRigPose command;
    };
    static LookDiagnostic s_lookDiagnostic;

    static std::atomic<float>   s_lookYaw;
    static std::atomic<float>   s_lookPitch;
    static std::atomic<float>   s_posX, s_posY, s_posZ; // HMD position offset, metres
    // Recline-arc position, applied by the hook UNCONDITIONALLY (like look
    // pitch), independent of the play-space/head-offset method -- the lean is a
    // view adjustment, not a play-space move, so it must not depend on that gate.
    static std::atomic<float>   s_leanX, s_leanY, s_leanZ;
    static std::atomic<float>   s_leanRoll;   // 180-degree face-up/face-down flip
    static std::atomic<float>   s_bodyFollowX, s_bodyFollowY, s_bodyFollowZ;
    // Diagnostics surfaced in STATUS: how many times the hook saw the HMD,
    // the last raw pose x/y it received, and the pose result enum.
    static std::atomic<int>     s_hookHmdCalls;
    static std::atomic<float>   s_lastPoseX;
    static std::atomic<float>   s_lastPoseY;
    static std::atomic<float>   s_lastResult;
    static FnPoseUpdated        s_realPoseUpdated;
    static void**               s_hostVtable;      // vtable we patched
    static int                  s_poseUpdatedSlot; // slot index within it
    static bool                 s_hookInstalled;

    std::chrono::steady_clock::time_point m_lastFrame;

    // Vibration test triggered by the UI test button
    bool  m_vibrateTest = false;
    std::chrono::steady_clock::time_point m_vibrateStopTime{};

    // Named pipe IPC -- a background thread runs PipeServerLoop, receives
    // commands from the companion UI and writes JSON responses back
    std::thread       m_pipeThread;
    std::atomic<bool> m_pipeRunning{false};
    void PipeServerLoop();
    void HandleCommand(const std::string& cmd, HANDLE pipe);
    void ApplyPose(int bank, int idx);    // snap all state from slot idx in bank
    // Custom default controller pose. When set, pressing Y with no other mode
    // active resets the arms to THIS instead of the hardcoded factory defaults.
    ArmState m_defaultLeftArm{}, m_defaultRightArm{};
    bool     m_hasCustomDefault = false;
    void SaveDefaultPoseToRegistry();
    void LoadDefaultPoseFromRegistry();
    void CapturePose(int bank, int idx);  // save current state into slot idx in bank
    int  SavePoseFirstEmpty(int bank);    // save into first empty slot (or slot 0 if full); returns slot
    void SavePoseSlotsToRegistry();  // persist all slots
    void LoadPoseSlotsFromRegistry(); // restore all slots on launch
};
