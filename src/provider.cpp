#include "provider.h"
#include "fitted_hand.h"
#include "Shared/touchpad.h"
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <cstdarg>
#include <cstdio>
#include <shellapi.h>
#include <thread>
#include <chrono>
#include <string>
#include <sstream>
#include <cmath>
#include <vector>
#include <cstddef>
#include <iomanip>
#include <locale>
#include <cwchar>

static const char* const k_InterfaceVersions[] = {
    vr::ITrackedDeviceServerDriver_Version,
    vr::IServerTrackedDeviceProvider_Version,
    nullptr
};

static const char* ActionName(int a); // developer log (defined below)

static constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\BatonVRDriver";

// ── Init / Cleanup ────────────────────────────────────────────────────────────

// Restores every binding, per-mode flag, and VR output route to the built-in
// defaults. L3/R3 are kept as ordinary remappable actions (not fixed VR
// outputs): by default they cycle axis mode in position mode, and click the
// stick (thumbstick/trackpad click) in thumbstick/trackpad mode -- but either
// can be reassigned to any other action from the Customize Controls dialog.
static rig::Vec HipHeadDisplacement(double heading,double lean,double flip,rig::Vec hip,bool connected) {
    if(!connected)return {};
    hip.y=0;
    const auto y=rig::yaw(heading);
    const auto reclined=rig::mul(y,rig::pitch(lean*rig::pi/2));
    const auto upper=rig::mul(reclined,rig::yaw(flip*rig::pi));
    const auto turn=rig::mul(upper,rig::inverse(reclined));
    return rig::rotate(turn,rig::rotate(y,hip));
}

// The same, for a turn accumulated in the body's yaw frame (m_bodyTurn).
static rig::Vec HipHeadTurned(double heading,rig::Quat turnLocal,rig::Vec hip,bool connected) {
    if(!connected)return {};
    hip.y=0;
    const auto y=rig::yaw(heading);
    return rig::rotate(y,rig::rotate(turnLocal,hip));
}

void BatonVRProvider::SetDefaultBindings() {
    for (int b = 0; b < kNumButtons; b++) {
        m_bindPerMode[b].store(0);
        for (int pr = 0; pr < kNumPress; pr++)
            for (int cx = 0; cx < kNumCtx; cx++)
                m_bindings[b][pr][cx].store((int)Act::None);
    }
    auto bind = [&](Btn b, Press pr, Act a, int cx = 0) {
        m_bindings[(int)b][(int)pr][cx].store((int)a);
    };
    // D-pad up and D-pad right are VR button outputs (Left B, Left A); their single
    // press only acts in tracker / pose mode. Mode actions live on Y and B:
    bind(Btn::Y,      Press::Single, Act::ResetPose);
    bind(Btn::Y,      Press::Double, Act::TogglePoseMode);  // double-tap: pose mode
    bind(Btn::Y,      Press::Long,   Act::ToggleFullBody);
    bind(Btn::X,      Press::Single, Act::CyclePose);       // cycles bank 0, ONLY in pose mode
    bind(Btn::DRight, Press::Single, Act::CyclePoseB);      // cycles bank 1, ONLY in pose mode
    bind(Btn::B,      Press::Single, Act::ToggleRightStick);
    bind(Btn::B,      Press::Double, Act::RightStickTrackpad);
    bind(Btn::B,      Press::Long,   Act::TogglePitch);
    bind(Btn::DDown,  Press::Single, Act::SnapLieDown);
    bind(Btn::DDown,  Press::Double, Act::CameraCapture); // VRC camera shutter
    bind(Btn::DDown,  Press::Long,   Act::TogglePositionLock);
    bind(Btn::A,      Press::Long,   Act::SavePoseA); // save bank 0, ONLY in pose mode
    bind(Btn::DUp,    Press::Single, Act::CycleTracker); // cycle tracker in tracker mode
    bind(Btn::DUp,    Press::Double, Act::ToggleBothFeet); // both-feet in tracker mode
    bind(Btn::DUp,    Press::Long,   Act::DeletePose); // delete current slot, ONLY in pose mode
    bind(Btn::DLeft,  Press::Single, Act::ToggleLeftStick);
    bind(Btn::DLeft,  Press::Double, Act::LeftStickTrackpad);
    bind(Btn::DLeft,  Press::Long,   Act::ToggleHmdPosition);
    // Guide button behavior (single press = headpat)
    // is implemented as a dedicated state machine directly in RunFrame,
    // not through the remappable bindings table below.

    m_bindPerMode[(int)Btn::L3].store(1);
    m_bindPerMode[(int)Btn::R3].store(1);
    bind(Btn::L3, Press::Single, Act::CycleLeftAxis,   0); // position mode
    bind(Btn::L3, Press::Single, Act::LeftStickClick,  1); // thumb/trackpad mode
    bind(Btn::R3, Press::Single, Act::CycleRightAxis,  0);
    bind(Btn::R3, Press::Single, Act::RightStickClick, 1);

    // Default VR output routing -- the classic layout. Every output can be
    // re-routed to any physical button from the Customize Controls dialog.
    m_vrOutSource[(int)VROut::LTrigger].store((int)Btn::LT);
    m_vrOutSource[(int)VROut::RTrigger].store((int)Btn::RT);
    m_vrOutSource[(int)VROut::LGrip   ].store((int)Btn::LB);
    m_vrOutSource[(int)VROut::RGrip   ].store((int)Btn::RB);
    m_vrOutSource[(int)VROut::RA      ].store((int)Btn::A);      // Right A <- A
    m_vrOutSource[(int)VROut::RBtnB   ].store((int)Btn::X);      // Right B <- X
    m_vrOutSource[(int)VROut::LBtnB   ].store((int)Btn::DUp);    // Left  B <- D-pad up
    m_vrOutSource[(int)VROut::LA      ].store((int)Btn::DRight); // Left  A <- D-pad right
    m_vrOutSource[(int)VROut::LSys    ].store((int)Btn::View);
    m_vrOutSource[(int)VROut::RSys    ].store((int)Btn::Menu);
}

vr::EVRInitError BatonVRProvider::Init(vr::IVRDriverContext* pContext) {
    VR_INIT_SERVER_DRIVER_CONTEXT(pContext);
    m_driverSession=GetTickCount64();
    { std::lock_guard<std::mutex> lock(s_rigMutex); s_rigPose=SharedRigPose{};
      m_standingCalibration={};m_appliedCalibrationRevision=0; }

    // Launch the companion UI from the ui\ folder next to the driver DLL.
    // The vrmanifest auto_launch flag also handles this after the installer
    // registers the manifest with SteamVR, so on subsequent launches SteamVR
    // opens the UI itself. ShellExecuteW ensures it opens on first install too.
    {
        HMODULE hMod = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&HmdDriverFactory), &hMod))
        {
            WCHAR dll[MAX_PATH]{};
            if (GetModuleFileNameW(hMod, dll, MAX_PATH)) {
                std::wstring p(dll);
                auto pos = p.rfind(L"bin\\win64\\");
                if (pos != std::wstring::npos) {
                    std::wstring ui = p.substr(0, pos) + L"ui\\BatonVR.exe";
                    ShellExecuteW(nullptr, L"open", ui.c_str(),
                                  nullptr, nullptr, SW_SHOWNORMAL);
                }
            }
        }
    }

    // Physical input and Guide recognition live in the dedicated input helper.
    // No in-process XInput fallback: it would reintroduce Steam Input interception
    // and make a stopped/released helper unexpectedly resume VR actions.

    // Restore the same preferences used by the UI even when it is not open.
    {
        HKEY settings;
        if(RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\BatonVR",0,KEY_READ,&settings)==ERROR_SUCCESS) {
            bool enabled=false;int degrees=60;
            wchar_t value[32]{};DWORD bytes=sizeof(value),type=0;
            if(RegQueryValueExW(settings,L"BodyStays",nullptr,&type,
                reinterpret_cast<BYTE*>(value),&bytes)==ERROR_SUCCESS && type==REG_SZ) {
                value[31]=0;enabled=std::wcscmp(value,L"1")==0;
            }
            bytes=sizeof(value);type=0;value[0]=0;
            if(RegQueryValueExW(settings,L"HeadTurnLimit",nullptr,&type,
                reinterpret_cast<BYTE*>(value),&bytes)==ERROR_SUCCESS && type==REG_SZ) {
                value[31]=0;wchar_t* end=nullptr;
                const long stored=std::wcstol(value,&end,10);
                if(end!=value && *end==0 && stored>=15 && stored<=360)degrees=(int)stored;
            }
            bytes=sizeof(value);type=0;value[0]=0;
            if(RegQueryValueExW(settings,L"ReclineFollowsHead",nullptr,&type,reinterpret_cast<BYTE*>(value),&bytes)==ERROR_SUCCESS && type==REG_SZ){
                value[31]=0;m_reclineFollows.store(std::wcscmp(value,L"1")==0);}
            // "Start with trackers disconnected" (UI): as after long-pressing D-pad down
            // in tracker mode; connected again the same way.
            bytes=sizeof(value);type=0;value[0]=0;
            if(RegQueryValueExW(settings,L"StartTrackersOff",nullptr,&type,
                reinterpret_cast<BYTE*>(value),&bytes)==ERROR_SUCCESS && type==REG_SZ) {
                value[31]=0;m_trackersDisconnected=std::wcscmp(value,L"1")==0;
            }
            RegCloseKey(settings);
            m_bodyStayConfig.store((enabled?1000:0)+degrees);
        }
    }

    m_left  = std::make_unique<ControllerDevice>(true);
    m_right = std::make_unique<ControllerDevice>(false);

    LoadPoseSlotsFromRegistry(); // restore saved poses across sessions
    LoadDefaultPoseFromRegistry(); // restore custom default controller pose
    LoadCamPoseFromRegistry();     // restore the saved camera-hands pose
    OscInit(); // sockets for the VRChat camera control feature

    const bool leftAdded = vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_LEFT_0", vr::TrackedDeviceClass_Controller, m_left.get());
    const bool rightAdded = vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_RIGHT_0", vr::TrackedDeviceClass_Controller, m_right.get());
    vr::VRDriverLog()->Log(leftAdded ? "Baton VR: left controller registered"
                                   : "Baton VR: LEFT controller registration FAILED");
    vr::VRDriverLog()->Log(rightAdded ? "Baton VR: right controller registered"
                                    : "Baton VR: RIGHT controller registration FAILED");

    // Full-body trackers. Roles use SteamVR's standardized tracker role
    // strings so VRChat auto-assigns them to the right body parts.
    m_trkHips  = std::make_unique<TrackerDevice>("XBOX_KNU_HIPS_0",  "TrackerRole_Waist");
    m_trkChest = std::make_unique<TrackerDevice>("XBOX_KNU_CHEST_0", "TrackerRole_Chest");
    m_trkFootL = std::make_unique<TrackerDevice>("XBOX_KNU_FOOTL_0", "TrackerRole_LeftFoot");
    m_trkFootR = std::make_unique<TrackerDevice>("XBOX_KNU_FOOTR_0", "TrackerRole_RightFoot");
    // Knees: VRChat's IK 2.0 supports up to 8 additional tracker points,
    // including knees, and uses them directly instead of guessing knee
    // position from just hip+foot -- which is what made certain seated poses
    // (bent-knee edge sit, cross-legged) impossible with only 4 trackers.
    m_trkKneeL = std::make_unique<TrackerDevice>("XBOX_KNU_KNEEL_0", "TrackerRole_LeftKnee");
    m_trkKneeR = std::make_unique<TrackerDevice>("XBOX_KNU_KNEER_0", "TrackerRole_RightKnee");
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_HIPS_0",  vr::TrackedDeviceClass_GenericTracker, m_trkHips.get());
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_CHEST_0", vr::TrackedDeviceClass_GenericTracker, m_trkChest.get());
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_FOOTL_0", vr::TrackedDeviceClass_GenericTracker, m_trkFootL.get());
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_FOOTR_0", vr::TrackedDeviceClass_GenericTracker, m_trkFootR.get());
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_KNEEL_0", vr::TrackedDeviceClass_GenericTracker, m_trkKneeL.get());
    vr::VRServerDriverHost()->TrackedDeviceAdded(
        "XBOX_KNU_KNEER_0", vr::TrackedDeviceClass_GenericTracker, m_trkKneeR.get());


    SetDefaultBindings();

    // All look/movement output is applied in the HMD hook; the UI reads floor calibration only.

    // Hook the HMD pose submission path so look mode can rotate the headset.
    InstallHmdHook();

    m_lastFrame   = std::chrono::steady_clock::now();
    m_pipeRunning = true;
    m_pipeThread  = std::thread(&BatonVRProvider::PipeServerLoop, this);
    return vr::VRInitError_None;
}

void BatonVRProvider::Cleanup() {
    OscShutdown();
    // Restore the HMD pose vtable BEFORE anything else. Our hook function lives
    // in this DLL; if the DLL unloads while the vtable still points at it, the
    // next HMD pose submission jumps into freed memory and crashes vrserver.
    if (s_hookInstalled && s_hostVtable && s_realPoseUpdated) {
        DWORD oldProtect = 0;
        if (VirtualProtect(&s_hostVtable[s_poseUpdatedSlot], sizeof(void*),
                           PAGE_READWRITE, &oldProtect)) {
            s_hostVtable[s_poseUpdatedSlot] = reinterpret_cast<void*>(s_realPoseUpdated);
            VirtualProtect(&s_hostVtable[s_poseUpdatedSlot], sizeof(void*),
                           oldProtect, &oldProtect);
        }
        s_hookInstalled = false;
    }

    // Stop any active vibration before disconnecting
    // The helper owns physical rumble and expires each request automatically.

    // Wake the pipe thread by opening a dummy connection so it exits its loop
    m_pipeRunning = false;
    HANDLE h = CreateFileW(kPipeName, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (m_pipeThread.joinable()) m_pipeThread.join();

    m_left.reset();
    m_right.reset();
    m_trkHips.reset();
    m_trkChest.reset();
    m_trkFootL.reset();
    m_trkFootR.reset();
    VR_CLEANUP_SERVER_DRIVER_CONTEXT();
}

const char* const* BatonVRProvider::GetInterfaceVersions() {
    return k_InterfaceVersions;
}

void BatonVRProvider::RunFrame() {
    m_kneeControl[0]={};m_kneeControl[1]={};
    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - m_lastFrame).count();
    dt = (dt > 0.1f) ? 0.1f : dt; // cap delta to avoid large jumps after stalls
    m_lastFrame = now;
    m_bodyIdlePhase += dt; // advance whole-body idle drift
    if (m_bodyIdlePhase > 6283.185f) m_bodyIdlePhase -= 6283.185f; // wrap to keep sinf precise

    // Which stick's mode decides the per-mode binding context for each
    // button. Left-hand buttons follow the left stick, right-hand buttons
    // the right stick; D-pad and Guide follow the right stick (documented
    // in the Customize dialog). Function-scope since both the binding
    // engine and the stick-click scan below need it.
    static const bool kBtnIsLeftSide[kNumButtons] = {
        false, false, false, false,   // d-pads -> right stick mode
        true,  false, false,          // L3=left, R3=right, guide=right
        false, false, true,  true,    // A,B=right  X,Y=left
        true,  false, true,  false,   // LB=left RB=right LT=left RT=right
        true,  false                  // View=left system, Menu=right system
    };

    // Controller input comes from the Baton VR input engine (UI process).
    xklink::Frame inputFrame{};
    auto& inputLink=xklink::DriverLink();
    const bool inputRead=inputLink.Read(inputFrame);
    inputLink.Heartbeat();
    const uint64_t inputNow=GetTickCount64();
    const bool inputOwned=inputRead && xklink::Live(inputFrame,inputNow);
    m_captureConnected.store(inputRead && (inputFrame.flags&xklink::FlagControllerPresent) &&
                             inputFrame.tick<=inputNow && inputNow-inputFrame.tick<xklink::FreshMs);
    if(inputRead) m_touchpadPad.store((inputFrame.flags&xklink::FlagTouchpad)!=0);

    // Drain SteamVR event queue and forward haptic events to XInput motors
    {
        vr::VREvent_t ev;
        while (vr::VRServerDriverHost()->PollNextEvent(&ev, sizeof(ev))) {
            m_totalEventsReceived.fetch_add(1);
            if (inputOwned && ev.eventType == vr::VREvent_Input_HapticVibration) {
                m_hapticEventsReceived.fetch_add(1);
                auto& h = ev.data.hapticVibration;
                if (h.componentHandle == m_left->GetHapticHandle()
                    || ev.trackedDeviceIndex == m_left->GetObjectId())
                    m_left->TriggerHapticVibrationAction(0,0,
                        h.fDurationSeconds, h.fFrequency, h.fAmplitude);
                else if (h.componentHandle == m_right->GetHapticHandle()
                         || ev.trackedDeviceIndex == m_right->GetObjectId())
                    m_right->TriggerHapticVibrationAction(0,0,
                        h.fDurationSeconds, h.fFrequency, h.fAmplitude);
            }
        }
    }

    XINPUT_STATE xi{};
    if(inputOwned)xi.Gamepad=inputFrame.pad;
    bool hasInput=inputOwned;
    if(!hasInput) {
        // Cancel pending actions without resetting the body, hand poses or calibration.
        for(int b=0;b<kNumButtons;b++) {
            m_btnDown[b]=m_btnArmed[b]=m_btnLongDone[b]=m_btnSuppress[b]=false;
            m_btnHoldSec[b]=0;
        }
        m_camComboWasDown=m_camComboArmed=false;m_camSeqStep=0;
        m_lookR3Was=m_l3WasDown=false;
        m_dpadFreezeActive=false;m_frozenRightX=m_frozenRightY=0;
        if(inputRead)m_captureSingles=inputFrame.headpatCount;
    }
    if(hasInput) {CameraGestureCheck(xi.Gamepad);CameraSeqStep();}
    auto vibrateConfirm=[&]() {
        WORD speed=WORD((std::min)(65535,20000*m_vibScale.load()/100));
        xklink::Rumble(speed,speed,80);
    };
    if(hasInput && inputFrame.headpatCount!=m_captureSingles) {
        m_captureSingles=inputFrame.headpatCount;
        DoAction((int)Act::ToggleHeadpat,xi.Gamepad,vibrateConfirm);
    }

    if (hasInput) {
        auto& g = xi.Gamepad;

        // ── Generic binding engine ─────────────────────────────────────────
        // Each remappable button supports three press types: single, double,
        // long. Bindings map (button, pressType) -> action and are fully
        // customisable from the UI via the SETBIND pipe command.
        // Detection logic per button:
        //   press:   if armed and within double window -> fire Double
        //            else arm the button
        //   held:    at kLongPressSec fire Long (cancels pending single)
        //   release: if nothing else is bound, fire Single instantly;
        //            otherwise Single fires when the double window expires
        const WORD kBtnMasks[kNumButtons] = {
            XINPUT_GAMEPAD_DPAD_UP,   XINPUT_GAMEPAD_DPAD_DOWN,
            XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_RIGHT,
            XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB,
            0x0400 /* guide, only via ordinal-100 XInput */,
            XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B,
            XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
            XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
            0 /* LT analog */, 0 /* RT analog */,
            XINPUT_GAMEPAD_BACK /* View */, XINPUT_GAMEPAD_START /* Menu */
        };
        // Which stick's mode decides the context for each button when
        // per-mode bindings are enabled (kBtnIsLeftSide is declared at the
        // top of RunFrame so the stick-click scan below can also use it).
        auto now = std::chrono::steady_clock::now();

        // ── Master reset combo: D-pad left + Y long press ─────────────────
        // Resets every sub-mode of the currently active mode. The combo owns
        // both buttons from the moment they are held together until BOTH are
        // released, so neither fires its own bound action.
        {
            const bool comboL = (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0;
            const bool comboY = (g.wButtons & XINPUT_GAMEPAD_Y) != 0;
            if (comboL && comboY) {
                if (!m_masterComboActive) {
                    m_masterComboActive  = true;
                    m_masterComboDone    = false;
                    m_masterComboHoldSec = 0.f;
                }
                m_masterComboHoldSec += dt;
                if (!m_masterComboDone && m_masterComboHoldSec >= kLongPressSec) {
                    MasterReset(vibrateConfirm);
                    m_masterComboDone = true;
                }
            } else if (m_masterComboActive && !comboL && !comboY) {
                m_masterComboActive = false;
            }
        }

        for (int b = 0; b < kNumButtons; b++) {
            if (b == (int)Btn::Guide) continue; // handled by dedicated state machine below
            if (m_masterComboActive && (b == (int)Btn::DLeft || b == (int)Btn::Y)) {
                m_btnArmed[b]    = false;
                m_btnLongDone[b] = true;
                m_btnSuppress[b] = true;
                m_btnHoldSec[b]  = 0.f;
                m_btnDown[b]     = (g.wButtons & kBtnMasks[b]) != 0;
                continue;
            }
            // In full-body mode, only R3 is fully consumed by the FBT block
            // (right-stick axis cycle). D-pad Left/Right fire their normal
            // actions (intercepted for FBT: right = cycle tracker / toggle left
            // foot; left = locomotion switch + reclaim). D-pad Down's long-press
            // action is intercepted for the disconnect-on-exit toggle. L3 is
            // consumed by the FBT block ONLY while the left foot is engaged;
            // otherwise it fires its normal action.
            if ((RightStickOwner() == RightOwner::Look || RightStickOwner() == RightOwner::Tracker) && b == (int)Btn::R3) {
                // R3 belongs to the active look/tracker sub-mode, not a
                // deferred generic action or a controller click.
                m_btnArmed[b] = false;
                m_btnDown[b] = (g.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
                m_btnSuppress[b] = true;
                continue;
            }
            if (HmdMoveOwnsLeft() && b == (int)Btn::L3) {
                m_btnArmed[b] = false;
                m_btnDown[b] = (g.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
                m_btnSuppress[b] = true;
                continue;
            }
            if (m_fbtActive && b == (int)Btn::L3 && m_fbtLeftFoot) continue;

            bool down;
            if (b == (int)Btn::LT)      down = g.bLeftTrigger  > 216; // ~0.85
            else if (b == (int)Btn::RT) down = g.bRightTrigger > 216;
            else                        down = (g.wButtons & kBtnMasks[b]) != 0;

            // Resolve binding context: 0 = position mode, 1 = thumb/trackpad.
            // Only consulted when this button has per-mode bindings enabled.
            int ctx = 0;
            if (m_bindPerMode[b].load()) {
                int sm = kBtnIsLeftSide[b] ? m_leftStickMode.load()
                                           : m_rightStickMode.load();
                int eff = (sm >= 0) ? sm : m_globalMode.load();
                ctx = (eff == static_cast<int>(GlobalMode::Position)) ? 0 : 1;
            }

            int actSingle = m_bindings[b][(int)Press::Single][ctx].load();
            int actDouble = m_bindings[b][(int)Press::Double][ctx].load();
            int actLong   = m_bindings[b][(int)Press::Long  ][ctx].load();

            const bool hipFollowGesture=m_fbtActive && b==(int)Btn::DDown;
            if(hipFollowGesture) actDouble=(int)Act::CameraCapture; // reserve double; defer single

            if (down && !m_btnDown[b]) {                    // press edge
                int msSince = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - m_btnArmTime[b]).count();
                if (m_btnArmed[b] && msSince < kDoublePressMs && actDouble != 0) {
                    if(hipFollowGesture) {m_hipTogglePending=!m_hipTogglePending;vibrateConfirm();}
                    else DoAction(actDouble, g, vibrateConfirm);
                    m_btnArmed[b]     = false;
                    m_btnSuppress[b]  = true;   // this hold belongs to the double
                } else {
                    m_btnArmed[b]   = true;
                    m_btnArmTime[b] = now;
                    m_btnSuppress[b] = false;
                }
                m_btnHoldSec[b]  = 0.f;
                m_btnLongDone[b] = false;
            }

            if (down) {                                      // held
                m_btnHoldSec[b] += dt;
                if (!m_btnLongDone[b] && !m_btnSuppress[b]
                    && m_btnHoldSec[b] >= kLongPressSec && actLong != 0) {
                    DoAction(actLong, g, vibrateConfirm);
                    m_btnLongDone[b] = true;
                    m_btnArmed[b]    = false;  // long press cancels pending single
                }
            }

            if (!down && m_btnDown[b]) {                     // release edge
                // Instant single when no double/long could still occur
                if (m_btnArmed[b] && actDouble == 0 && !m_btnLongDone[b]) {
                    if (actSingle != 0) DoAction(actSingle, g, vibrateConfirm);
                    m_btnArmed[b] = false;
                }
            }

            // Deferred single after double window expires (button released)
            if (m_btnArmed[b] && !down) {
                int msSince = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - m_btnArmTime[b]).count();
                if (msSince >= kDoublePressMs) {
                    if (actSingle != 0) DoAction(actSingle, g, vibrateConfirm);
                    m_btnArmed[b] = false;
                }
            }

            m_btnDown[b] = down;
        }

        // Guide is consumed by the helper; a confirmed single arrives above.
    }

    // Headpat sets the right stick to Position mode on ENTRY (in its
    // toggle handlers), but we no longer force it every frame -- so D-pad right
    // can switch the right stick to thumbstick mode while in pat mode.

    // Resolve effective per-stick mode. A per-stick override (-1 = follow global)
    // takes precedence over the global mode for that stick independently.
    GlobalMode gMode  = static_cast<GlobalMode>(m_globalMode.load());
    bool       paused = m_paused.load();
    int lm = m_leftStickMode.load(),  rm = m_rightStickMode.load();
    GlobalMode effLeft  = (lm >= 0) ? static_cast<GlobalMode>(lm) : gMode;
    GlobalMode effRight = (rm >= 0) ? static_cast<GlobalMode>(rm) : gMode;

    // Controllers stay connected always, like the trackers. They are never gated
    // on m_running (START/STOP), or they would vanish while everything else works.
    m_left->SetConnected(true);
    m_right->SetConnected(true);
    int xSlot = m_xInputIndex.load();
    m_left->SetXInputSlot(xSlot);
    m_right->SetXInputSlot(xSlot);
    float vs = m_vibScale.load() / 100.f;
    m_left->SetVibScale(vs);
    m_right->SetVibScale(vs);

    // Read the pre-offset headset captured by the hook. Reading our modified
    // pose back as physical input creates feedback in both yaw and position.
    SharedRigPose raw;
    rig::StandingCalibration standing;
    float bodyScale;
    rig::BodyDimensions dimensions; bool customDimensions;
    { std::lock_guard<std::mutex> lock(s_rigMutex);
      raw=s_rigPose;standing=m_standingCalibration;bodyScale=m_bodyScale.load();dimensions=m_dimensions;customDimensions=m_customDimensions; }
    int headQuality=rig::HeadTracking::None;   // this frame's headset pose
    if(raw.rawValid && GetTickCount64()-raw.rawTick<500) {
        m_hmdX.store((float)raw.rawPosition.x);
        m_hmdY.store((float)raw.rawPosition.y);
        m_hmdZ.store((float)raw.rawPosition.z);
        m_hmdYaw.store((float)rig::heading(raw.rawRotation,m_hmdYaw.load()));
        m_hmdConnected.store(true);
        headQuality=raw.rawTrackingOK ? rig::HeadTracking::Tracked
                   : raw.rawResult==vr::TrackingResult_Fallback_RotationOnly ? rig::HeadTracking::RotationOnly
                   : rig::HeadTracking::None;
    } else {
        vr::TrackedDevicePose_t pose{};
        vr::VRServerDriverHost()->GetRawTrackedDevicePoses(0.f,&pose,1);
        m_hmdConnected.store(pose.bDeviceIsConnected);
        if(pose.bPoseIsValid) {
            const auto& m=pose.mDeviceToAbsoluteTracking.m;
            m_hmdX.store(m[0][3]);m_hmdY.store(m[1][3]);m_hmdZ.store(m[2][3]);
            m_hmdYaw.store(atan2f(m[0][2],m[2][2]));
            if(pose.bDeviceIsConnected)
                headQuality=pose.eTrackingResult==vr::TrackingResult_Running_OK ? rig::HeadTracking::Tracked
                           : pose.eTrackingResult==vr::TrackingResult_Fallback_RotationOnly ? rig::HeadTracking::RotationOnly
                           : rig::HeadTracking::None;
        }
    }
    // At SteamVR start the headset is often connected before it tracks: its position and
    // facing are still zero. The controllers and trackers wait for its first tracked pose
    // (at most 10 s) instead of appearing at the play area's centre, facing its forward;
    // "body stays" takes the body's facing only from a steadily tracked headset (0.3 s;
    // a rotation-only headset after 10 s of it).
    const bool headSteady=m_headTracking.update(headQuality,GetTickCount64(),m_driverSession);
    m_diagHeadTracked.store(headQuality==rig::HeadTracking::Tracked);
    m_left->SetTracking(m_headTracking.seen);
    m_right->SetTracking(m_headTracking.seen);

    // HMD look mode: right stick turns the virtual head. X = yaw, Y = pitch.
    // Values accumulate while the stick is held, so it feels like a smooth
    // continuous neck turn rather than a snap.
    if (RightStickOwner() == RightOwner::Look && hasInput) {
        // R3 cycles the LOOK sub-mode: 0 = look (yaw/pitch), 1 = bend.
        bool r3L = (xi.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
        if (r3L && !m_lookR3Was) {
            m_hmdLookSub = (m_hmdLookSub + 1) % 2;
            // Changing to short-bend mode must not change the recline anchor.
            vibrateConfirm();
        }
        m_lookR3Was = r3L;

        float sX = ControllerDevice::NormAxis(xi.Gamepad.sThumbRX);
        float sY = ControllerDevice::NormAxis(xi.Gamepad.sThumbRY);
        if (m_hmdLookSub == 1) {
            // UP advances continuously; DOWN retraces the same path to zero.
            // Do not commit completed segments into an irreversible base offset.
            if(sY>0.01f) {
                if(!m_reachSessionActive) {
                    m_reachSessionActive=true;
                    m_reachStartLookYaw=m_hmdYawOffset;
                    m_reachStartLookPitch=m_hmdPitchOffset;
                }
                if(m_hmdBend==0.f)m_activeShortArcs=m_requestedShortArcs.load();
                if(fabsf(m_hmdBend)<1e-4f) {
                    m_bendAnchorYaw=m_hipFollowLatched?(float)m_hipFollowYaw:FacingYaw();
                    m_captureBendReference=true;
                }
            }
            m_reachRearmed=false;m_commitReach=false;
            m_hmdBend-=sY*kLeanSpeed*dt;
            if(m_hmdBend>0.f)m_hmdBend=0.f;
        } else {
            double turn=sX*kLookSpeed*dt;
            // The look stick turns the head at most the limit from the body whenever the
            // body does not turn with the head: body stays on, or off while a pose holds
            // the facing (lying, a recline beyond the follow, a short lean...).
            if(BodyHeld()) turn=rig::limitLookTurn(m_headTurn.total(),turn,HeadTurnLimit());
            m_hmdYawOffset=(float)rig::advanceLookYaw(m_hmdYawOffset,turn);
            m_headTurn.look+=turn;
            m_hmdPitchOffset += sY * kLookSpeed * dt;
            if (m_hmdPitchOffset >  kLookPitchMax) m_hmdPitchOffset =  kLookPitchMax;
            if (m_hmdPitchOffset < -kLookPitchMax) m_hmdPitchOffset = -kLookPitchMax;
        }
    } else {
        m_lookR3Was = false;
    }
    // Publish the current look offsets to the pose hook, which rotates the
    // HMD pose in vrserver as the headset's own driver submits it.
    s_lookYaw.store(m_hmdYawOffset);
    s_lookPitch.store(m_hmdPitchOffset);

    // HMD positional move mode (long-press D-pad left). Left stick moves the
    // HMD in space: X always drives world X; Y drives world Y, or world Z when
    // Z-mode is active, or the recline arc in lean mode. Sub-mode is cycled by
    // L3 while HMD move owns the left stick; D-pad left returns normal control.
    if(!HmdMoveOwnsLeft() || !hasInput || m_hmdMoveSub==2)m_moveVelocity={};
    if (HmdMoveOwnsLeft() && hasInput) {
        // L3 rising edge cycles the HMD-move sub-mode:
        //   0 = normal : stick X = X move, stick Y = Y (vertical)
        //   1 = Z-mode : stick Y = Z (depth)
        //   2 = lean   : stick Y sweeps the sit<->lie recline ARC
        bool l3Down = (xi.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
        if (l3Down && !m_l3WasDown) {
            m_hmdMoveSub = (m_hmdMoveSub + 1) % 3;
            m_moveVelocity={};
            m_hmdPosZMode = (m_hmdMoveSub == 1);
            if (m_hmdMoveSub == 2) {
                // Freeze the facing yaw the lean direction is built from, so
                // head movement afterwards cannot feed back into a wobble.
                if (!m_snapActive && !m_rollAnchorLatched && fabsf(m_hmdLean)<1e-4f && fabsf(m_leanFlip)<1e-4f)
                    m_leanAnchorYaw = m_hipFollowLatched?(float)m_hipFollowYaw:FacingYaw();
            }
            vibrateConfirm();
        }
        m_l3WasDown = l3Down;

        float lX = ControllerDevice::NormAxis(xi.Gamepad.sThumbLX);
        float lY = ControllerDevice::NormAxis(xi.Gamepad.sThumbLY);
        if (m_hmdMoveSub == 2) {
            m_moveVelocity={};
            m_leanLock.apply(lX,lY); // recline or turn over, never both at once
            // LEAN AXIS: stick Y drives a single recline value -1..1 (0 = sitting
            // upright, +1 = lying flat on the back, -1 = full forward bend). All
            // the lie-down components derive from it so they progress together.
            // Preserve the snap's floor anchor when adjusting its recline.
            if (!m_snapActive && !m_rollAnchorLatched && fabsf(m_hmdLean)<1e-4f && fabsf(m_leanFlip)<1e-4f)
                m_leanAnchorYaw=m_hipFollowLatched?(float)m_hipFollowYaw:FacingYaw();
            const float leanBefore=m_hmdLean;
            m_hmdLean += lY * kLeanSpeed * dt;
            // Using the recline while snapped: the next press lies down again (face
            // up) instead of turning over or standing (see SnapLieDown).
            if (m_snapActive && fabsf(lY) > 0.01f) m_snapStep = 1;
            if (m_hmdLean < -1.f) m_hmdLean = -1.f;
            if (m_hmdLean >  1.f) m_hmdLean =  1.f;
            // A small side turn (up to the UI limit, 45 degrees by default, 0 = off: not a real lie on the side,
            // just not quite face up) fades out as the recline or bend is undone, in
            // step with it, and is gone when you are upright again. A real side lie (or
            // lying face down) keeps its turn, so you can curl up on your side.
            if(fabsf(lY)>0.01f && (m_rollAnchorLatched || fabsf(m_leanFlip)>1e-4f)
               && m_sideFadeDeg.load()>0.f && rig::turnAngle(m_bodyTurn)<=m_sideFadeDeg.load()*rig::pi/180.0) {
                const bool towardUpright=(leanBefore>0.f && m_hmdLean<leanBefore)
                                      || (leanBefore<0.f && m_hmdLean>leanBefore);
                if(towardUpright) {
                    const bool upright=(leanBefore>0.f)!=(m_hmdLean>0.f) || fabsf(m_hmdLean)<1e-4f;
                    const double t=upright?0.0:m_hmdLean/leanBefore;
                    m_bodyTurn=rig::scaleTurn(m_bodyTurn,t);
                    m_leanFlip=(float)(m_leanFlip*t);
                    if(upright) { m_bodyTurn={}; m_leanFlip=0.f; m_rollAnchorLatched=false; }
                }
            }
            // Stick X rolls the whole view toward 180 degrees, so you can lie
            // face-DOWN toward the floor instead of face-up at the sky.
            if(fabsf(lX)>0.01f) m_rollAnchorLatched=true;
            m_leanFlip=(float)rig::wrapFlip(m_leanFlip+lX*kLeanSpeed*dt);
            if(fabsf(lX)>0.01f) m_bodyTurn=rig::turnFurther(m_bodyTurn,m_hmdLean,lX*kLeanSpeed*dt);
        } else {
            const rig::Vec target{lX*kPosMoveSpeed,
                m_hmdMoveSub==0?lY*kPosMoveSpeed:0,
                m_hmdMoveSub==1?lY*kPosMoveSpeed:0};
            const auto movement=rig::smoothMove(m_moveVelocity,target,dt);
            m_hmdPosX+=(float)movement.x;m_hmdPosY+=(float)movement.y;m_hmdPosZ+=(float)movement.z;
        }
        // No position clamp; headset and virtual body share the displacement.
    }
    // ── Full-body trackers ─────────────────────────────────────────────────
    // Long-press D-pad up toggles this mode. In it:
    //   D-pad left  : cycle which UPPER tracker the left stick drives (hips/chest)
    //   D-pad right : toggle FEET mode -- left stick = left foot, right = right foot
    //   L3 / R3     : cycle the axis-SET the left / right stick edits, like the
    //                 Knuckles axis cycling
    // Axis sets per tracker (each set maps stick X and stick Y to two axes):
    //   hips  : {x,z}, {x,yaw}, {x,y}          (3 sets)
    //   chest : {x,y}, {pitch,roll}, {x,z}     (3 sets)
    //   foot  : {x,z}, {x,y}, {pitch,yaw}      (3 sets)
    // Offset index map: 0=x 1=y 2=z 3=yaw 4=pitch 5=roll
    if (m_fbtActive) {
        if (hasInput) {
            // D-pad left/right are handled by the action state machine now
            // (single/double press): D-pad right single cycles the right
            // stick's tracker, double toggles the left foot; D-pad left does
            // its normal locomotion mode-switch and reclaims the left stick.
            // D-pad down LONG-press toggles disconnect-on-exit (handled via the
            // TogglePositionLock action interception, not here).

            // R3: hips/chest have 3 sets; foot has 3 foot sets + 1 knee set.
            // L3 uses the same four sets while the left foot is engaged.
            bool r3 = (xi.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
            int rMod = (m_fbtRightSel == 2) ? 4 : 3;
            if (RightStickOwner() == RightOwner::Tracker && r3 && !m_fbtR3Was) { m_fbtAxisSetR = (m_fbtAxisSetR + 1) % rMod; vibrateConfirm(); }
            m_fbtR3Was = r3;
            if (m_fbtLeftFoot) {
                bool l3 = (xi.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
                if (l3 && !m_fbtL3Was) { m_fbtAxisSetL = (m_fbtAxisSetL + 1) % 4; vibrateConfirm(); }
                m_fbtL3Was = l3;
            } else {
                m_fbtL3Was = false;
            }

            float lX = ControllerDevice::NormAxis(xi.Gamepad.sThumbLX);
            float lY = ControllerDevice::NormAxis(xi.Gamepad.sThumbLY);
            float rX = ControllerDevice::NormAxis(xi.Gamepad.sThumbRX);
            float rY = ControllerDevice::NormAxis(xi.Gamepad.sThumbRY);

            // Apply a stick to a tracker's two mapped axes.
            auto drive = [&](int trk, int aX, int aXkind, int aY, int aYkind,
                             float sx, float sy, AxisLock& lock) {
                if (aXkind==1 && aYkind==1) lock.apply(sx,sy); // two rotations: one at a time
                if((trk==2 || trk==3) && ((aX<3 && fabsf(sx)>0.01f) || (aY<3 && fabsf(sy)>0.01f))) {
                    const int leg=trk-2;
                    if(m_kneeBend[leg]>=0 && !m_kneeFold[leg].active) {
                        const auto shift=m_kneeFootAdjustment[leg];
                        m_fbtOff[trk][0]+=(float)shift.x;
                        m_fbtOff[trk][1]+=(float)shift.y;
                        m_fbtOff[trk][2]+=(float)shift.z;
                        m_kneeBend[leg]=-1;
                    }
                }
                float spX = (aXkind==0) ? kFbtMoveSpeed : kFbtRotSpeed;
                float spY = (aYkind==0) ? kFbtMoveSpeed : kFbtRotSpeed;
                m_fbtOff[trk][aX] += sx * spX * dt;
                m_fbtOff[trk][aY] += sy * spY * dt;
                auto clamp=[&](int a){ float lim=(a<3)?1.5f:1.2f;
                    if(m_fbtOff[trk][a]>lim)m_fbtOff[trk][a]=lim;
                    if(m_fbtOff[trk][a]<-lim)m_fbtOff[trk][a]=-lim; };
                clamp(aX); clamp(aY);
            };
            auto driveKnee=[&](int leg,float sx,float sy,AxisLock& lock) {
                lock.apply(sx,sy); // swivel or bend, one at a time
                m_kneeControl[leg]={sx*kFbtRotSpeed*dt,sy*kFbtRotSpeed*dt,0};
            };
            // Shared ordering for BOTH feet: X/Y, roll/Z, yaw/pitch, knee.
            const int fX[3]={0,5,3}, fXk[3]={0,1,1};
            const int fY[3]={1,2,4}, fYk[3]={0,0,1};
            // kind: 0=position axis, 1=rotation axis

            // RIGHT stick drives the selected tracker: 0=hips, 1=chest,
            // 2=right foot (including its knee sub-mode).
            // BUT if HMD look mode is active it owns the right stick (yaw/pitch),
            // and if headpat is active the right stick controls the hand --
            // in both cases skip the tracker drive to avoid the stick doing two
            // things at once.
            int R = m_fbtAxisSetR;
            if (RightStickOwner() != RightOwner::Tracker) {
                // right stick reserved for HMD look or headpat hand (whichever
                // of them was activated after tracker mode)
            } else if (m_fbtRightSel == 0) {
                // Hips sets: 0:{x,z}, 1:{yaw,y}, 2:{roll,pitch}
                // Full 6-axis coverage, no duplicates. stickX = x/yaw/roll,
                // stickY = z/y/pitch (Y/Z/pitch always on the Y axis).
                const int hX[3]={0,3,5}, hXk[3]={0,1,1};
                const int hY[3]={2,1,4}, hYk[3]={0,0,1};
                drive(0, hX[R],hXk[R], hY[R],hYk[R], rX, rY, m_trackerLockR);
            } else if (m_fbtRightSel == 1) {
                // Chest sets (VRChat uses chest ROTATION in Lock Hip/Head, and
                // position only in Lock Both, so rotation is default/primary):
                //   0:{roll,pitch}  1:{yaw,y}  2:{x,z}
                // stickX = roll/yaw/x, stickY = pitch/y/z (Y/Z/pitch on Y axis).
                const int cX[3]={5,3,0}, cXk[3]={1,1,0};
                const int cY[3]={4,1,2}, cYk[3]={1,0,0};
                drive(1, cX[R],cXk[R], cY[R],cYk[R], rX, rY, m_trackerLockR);
            } else {
                // Sets 0-2: existing foot controls. Set 3: knee swivel/bend.
                if (R < 3) drive(3, fX[R],fXk[R], fY[R],fYk[R], rX, rY, m_trackerLockR);
                else       driveKnee(1,rX,rY,m_trackerLockR);
            }

            // LEFT stick drives the LEFT foot ONLY when engaged (double-press
            // D-pad right). Otherwise the left stick is normal locomotion and
            // is untouched here. Sets 0-2 = left foot, set 3 = knee swivel/bend.
            if (m_fbtLeftFoot) {
                int L = m_fbtAxisSetL;
                if (L < 3) drive(2, fX[L],fXk[L], fY[L],fYk[L], lX, lY, m_trackerLockL);
                else       driveKnee(0,lX,lY,m_trackerLockL);
            }
        }

    } else {
        m_fbtL3Was=m_fbtR3Was=false;
    }

    rig::Input input;
    input.physicalHead=rig::standingHead({m_hmdX.load(),m_hmdY.load(),m_hmdZ.load()},standing);
    input.manual={m_hmdPosX,m_hmdPosY+(standing.active?standing.shiftY:0),m_hmdPosZ};
    input.scale=bodyScale;input.dimensions=dimensions;input.customDimensions=customDimensions;
    if(m_appliedCalibrationRevision!=standing.revision) {
        if(standing.active) {
            // Rebase the vertical component of existing pivots to the new
            // comfortable reference; retain horizontal anchors and pose angles.
            m_trackingAnchor.y=standing.referenceY;
            m_lookAnchor.y=standing.referenceY;
        }
        m_appliedCalibrationRevision=standing.revision;
    }
    input.connected=!m_trackersDisconnected;
    input.hipHeadXZFollow=m_hipHeadXZFollow;
    for(int leg=0;leg<2;++leg){input.kneeSwivel[leg]=m_kneeSwivel[leg];input.kneeBend[leg]=m_kneeBend[leg];input.kneeFold[leg]=m_kneeFold[leg];input.kneeControl[leg]=m_kneeControl[leg];}
    input.snap=m_snapActive;
    input.lean=m_hmdLean;
    input.flip=m_leanFlip;
    input.turnLocal=m_bodyTurn;input.turnValid=true;
    input.bend=m_hmdBend;
    input.successiveShortArcs=m_activeShortArcs;
    input.lookPitch=0; // Manual pitch is head-only, outside the body/position mapping.
    // Manual look belongs only to the HMD tracking transform.
    input.lookYaw=0.f;
    const bool posed=m_snapActive || m_rollAnchorLatched || fabsf(m_hmdLean)>1e-4f || fabsf(m_leanFlip)>1e-4f;
    // Body stays: the body keeps the facing it had when the switch was turned on (or the
    // headset reconnected, or a master reset); the head turns freely. Off: it faces the head.
    // Taken only once the headset tracks steadily (until then the body faces the head).
    const bool facingTaken=rig::keepBodyFacing(m_hmdConnected.load(),BodyStays(),headSteady,FollowingYaw(),
                        m_bodyYaw,m_bodyYawValid,m_recenterBody);
    // In the lie-down (sitting on the floor, lying, turned over) the view turns with the
    // body, so "where you look" is the view itself (last frame's), not the headset's own
    // heading: a body reset there turns the body to the view, and the view stays put.
    if(facingTaken && m_snapActive && m_lastViewYawValid) m_bodyYaw=m_lastViewYaw;
    // The facing of a recline, bend (lean forward), side turn or lie-down.
    // Body stays on: always the body's kept facing, live, so a body reset turns a
    // posed body at once; a hip follow turns with it (its facing and its hip-head
    // displacement), so it follows the same rule. The short lean keeps the facing it
    // started with while it is on (its path is laid out from it).
    // Body stays off, "follow the head while reclining" on: a recline or bend follows
    // the head fully upright, less and less up to 30 degrees, and not beyond it. The
    // body's offset from the head is built from the head's own turns (no frame-rate
    // dependence) and unwound as you come back up, so it is gone exactly upright.
    if(BodyStays()) {
        m_reclineBlendActive=false;
        if(m_bodyYawValid && BodyTurnAllowed()) {
            if(m_snapActive) {
                // The lie-down's view turns with its facing (rig::build: the snap's head
                // rotation is yaw * turn * recline * inverse(reference) * headset). Turn
                // the reference by the same plain yaw: upright the view does not move at
                // all, and reclined it changes only as a normal recline's would, so
                // nothing is left behind when you sit up again (no tilt).
                const double d=rig::wrapLookYaw(m_bodyYaw-m_snapYaw);
                if(std::fabs(d)>1e-6) {
                    m_snapHeadReference=rig::normalized(rig::mul(m_snapHeadReference,rig::yaw(d)));
                }
                m_snapYaw=(float)m_bodyYaw; m_leanAnchorYaw=m_snapYaw;
            }
            else if(posed) m_leanAnchorYaw=(float)m_bodyYaw;
        }
    } else if(m_snapActive && fabsf(m_hmdLean)<1e-4f && !m_rollAnchorLatched && fabsf(m_leanFlip)<=1e-4f
              && fabsf(m_hmdBend)<1e-4f && m_lastViewYawValid) {
        // Body stays off, sitting in the lie-down (its first step): the body turns with the
        // head, as when sitting normally. The lie-down's view turns with its facing, so the
        // facing follows the view (last frame's) and the reference is turned with it: the
        // view keeps following the headset and the body follows the view. Reclining or
        // turning over freezes it again.
        m_reclineBlendActive=false;
        const double d=rig::wrapLookYaw(m_lastViewYaw-m_snapYaw);
        if(std::fabs(d)>1e-6) {
            m_snapHeadReference=rig::normalized(rig::mul(m_snapHeadReference,rig::yaw(d)));
            m_snapYaw=(float)rig::wrapLookYaw(m_snapYaw+d); m_leanAnchorYaw=m_snapYaw;
        }
    } else if(m_reclineFollows.load() && posed && !m_snapActive && !m_rollAnchorLatched
              && fabsf(m_leanFlip)<=1e-4f && fabsf(m_hmdBend)<1e-4f) {
        const double live=FollowingYaw();
        double w=1.0-std::fabs(m_hmdLean)*3.0;   // 30 degrees of a 90 degree recline
        if(w<0)w=0; if(w>1)w=1;
        if(!m_reclineBlendActive) {
            m_reclineBlendActive=true;
            m_reclineOffset=rig::wrapLookYaw(live-m_leanAnchorYaw);
        } else {
            if(w>m_reclineW && m_reclineW<1.0) m_reclineOffset*=(1.0-w)/(1.0-m_reclineW);
            m_reclineOffset+=(1.0-w)*rig::wrapLookYaw(live-m_reclineLastLive);
        }
        m_reclineW=w; m_reclineLastLive=live;
        m_leanAnchorYaw=(float)rig::wrapLookYaw(live-m_reclineOffset);
    } else {
        m_reclineBlendActive=false;
    }
    input.yaw=m_snapActive ? m_snapYaw : posed ? m_leanAnchorYaw :
              fabsf(m_hmdBend)>1e-4f ? m_bendAnchorYaw : FacingYaw();
    // Hip follow never holds the facing: the body turns as it would without it. A turn
    // is taken about the (shifted) head instead, see m_hipPivotShift below, so the view
    // never swings when the body's facing changes.
    if(!m_hipHeadXZFollow && !m_hipTogglePending) m_hipFollowLatched=false;
    if(m_hipHeadXZFollow && !m_hipFollowLatched) {
        m_hipFollowYaw=input.yaw;m_hipFollowLatched=true;
    }
    if(m_hipFollowLatched && !posed && fabsf(m_hmdBend)<1e-4f)
        m_hipFollowYaw=input.yaw;
    const bool lookActive=std::fabs(m_hmdYawOffset)>1e-7 || std::fabs(m_hmdPitchOffset)>1e-7;
    if(lookActive && !m_lookSessionActive) {
        const bool liveFacing=!posed && std::fabs(m_hmdBend)<1e-4f;   // hip follow changes nothing here
        m_lookHeading=liveFacing ? m_hmdYaw.load() : input.yaw;
        m_lookAnchor=input.physicalHead;
    }
    m_lookSessionActive=lookActive;
    // Upright input.yaw follows the real headset. Freeze only the look basis;
    // leave the independently generated torso, hands and trackers unchanged.
    const auto lookFrame=[&](rig::Quat upper) {
        if(!posed && !m_reachSessionActive && std::fabs(m_hmdBend)<1e-4f)
            return rig::yaw(m_lookHeading);
        return upper;
    };
    input.snapReference=m_snapHeadReference;
    input.reachOffset=m_reachOffset;
    input.reachRotation=m_reachRotation;
    input.bendReference=m_bendReference;
    input.bendReferenceValid=m_bendReferenceValid;
    for(int i=0;i<6;++i) for(int a=0;a<6;++a) input.offsets[i][a]=m_fbtOff[i][a];
    input.headShift=m_hipHeadBias;
    if(m_commitReach) {
        const auto end=rig::build(input);
        rig::Input startInput=input;startInput.bend=0;
        const auto start=rig::build(startInput);
        m_reachOffset=m_reachOffset+(end.head-start.head);
        const auto step=rig::mul(end.upperRotation,rig::inverse(start.upperRotation));
        m_reachRotation=rig::normalized(rig::mul(step,m_reachRotation));
        m_hmdBend=0;input.bend=0;
        input.reachOffset=m_reachOffset;input.reachRotation=m_reachRotation;
        m_commitReach=false;m_captureBendReference=true;
    }
    if(fabsf(m_hmdBend)>1e-4f && (m_captureBendReference || !m_bendReferenceValid)) {
        rig::Input neutral=input;
        neutral.bend=0;
        const auto base=rig::build(neutral);
        const auto physical=raw.rawValid?raw.rawRotation:rig::yaw(m_hmdYaw.load());
        m_bendReference=rig::normalized(rig::mul(
            rig::bodyHeadLook(lookFrame(base.upperRotation),m_hmdYawOffset,m_hmdPitchOffset),
            rig::mul(base.headRotation,physical)));
        m_bendReferenceValid=true;
        m_captureBendReference=false;
    }
    input.bendReference=m_bendReference;
    input.bendReferenceValid=m_bendReferenceValid;
    m_lastBodyYaw=input.yaw;
    const auto hipContribution=HipHeadTurned(input.yaw,m_bodyTurn,
        {input.offsets[0][0],0,input.offsets[0][2]},input.connected);
    // Hip follow: the hip's left/right and forward/back move is taken in the body's frame
    // (its left is the body's left at that moment), and the head follows it. When the
    // body's facing then changes (body stays off: turning the head; on: a body reset; a
    // pose ending), the whole body turns about where the head is, not about the headset,
    // and the view stays put. The head's shift (hip follow's, and the one kept after hip
    // follow is turned off) turns with the body; what that would move the view by is
    // taken off everything. With no shift the two points are the same and nothing changes.
    // Not on the frame a recall lands: the recalled pose sets its own facing, head shift
    // and place (below); turning the old ones with it would put the head off to one side.
    if(m_hipPivotValid && !m_hipRecallPending) {
        const double dY=rig::wrapLookYaw(input.yaw-m_hipPivotYaw);
        if(std::fabs(dY)>1e-9) {
            const rig::Vec o{input.offsets[0][0],0,input.offsets[0][2]};
            const rig::Vec before=m_hipHeadXZFollow?HipHeadTurned(m_hipPivotYaw,m_bodyTurn,o,input.connected):rig::Vec{};
            const rig::Vec after=m_hipHeadXZFollow?hipContribution:rig::Vec{};
            const rig::Quat q=rig::yaw(dY);
            const rig::Vec turnedBias=rig::rotate(q,m_hipHeadBias);
            m_hipPivotShift=m_hipPivotShift+(m_hipHeadBias+before)-(turnedBias+after);
            m_hipHeadBias=turnedBias;
            m_recalledHipHead=rig::rotate(q,m_recalledHipHead);
        }
    }
    m_hipPivotYaw=input.yaw;m_hipPivotValid=true;
    const bool previousFollow=m_hipHeadXZFollow;
    if(m_hipTogglePending) {
        m_hipTogglePending=false;m_hipHeadXZFollow=!m_hipHeadXZFollow;
        if(m_hipHeadXZFollow && !m_hipFollowLatched){m_hipFollowYaw=input.yaw;m_hipFollowLatched=true;}
    }
    if(m_hipRecallPending) {
        m_hipHeadBias=m_recalledHipHead-(m_hipHeadXZFollow?hipContribution:rig::Vec{});
        m_hipRecallPending=false;
        // A recall never moves the view sideways: the pose comes back around where you
        // are looking from (its height does change). The whole body and head are placed
        // so the view keeps its left/right and forward/back place of the frame before;
        // the pose's own shape (body against head) is exactly as saved. Recalling again
        // and again while moving the head therefore leaves the view still.
        if(m_lastViewShiftValid) {
            const rig::Vec target=input.manual+m_recalledHipHead;
            m_hipPivotShift={m_lastViewShift.x-target.x,0,m_lastViewShift.z-target.z};
        }
    } else if(previousFollow!=m_hipHeadXZFollow) {
        m_hipHeadBias=m_hipHeadBias+(previousFollow?hipContribution:rig::Vec{})
            -(m_hipHeadXZFollow?hipContribution:rig::Vec{});
    }
    input.hipHeadXZFollow=m_hipHeadXZFollow;
    input.headShift=m_hipHeadBias;   // in rig::build, so a short lean bends about the real head
    rig::Output posedRig=rig::build(input);
    // How far the head is turned from the body (real head + look stick), for the look-stick
    // limit while "body stays" is on: the final headset rotation in the body's frame.
    {
        const auto physical=raw.rawValid?raw.rawRotation:rig::yaw(m_hmdYaw.load());
        // Counted on past half a turn while the body keeps its facing (limits up to 360°);
        // counted afresh when the facing is (re)taken, a pose is recalled or the switch is
        // off (the look yaw's extra turns then no longer count either).
        // The real head (without the look) in the body's frame; the look stick's part is
        // counted exactly where the stick turns it (rig::HeadTurn).
        const auto realInBody=rig::mul(rig::inverse(posedRig.upperRotation),rig::mul(posedRig.headRotation,physical));
        if(BodyHeld() && !facingTaken && !m_rebaseHeadTurn) m_headTurn.follow(realInBody);
        else m_headTurn.restart(realInBody,m_hmdYawOffset);
        m_rebaseHeadTurn=false;
        m_diagHeadTurn.store((float)(m_headTurn.total()*180/rig::pi));
        // Where the view looks (heading), for a body reset in the lie-down. The back of
        // the head plus its top: level when upright, still defined lying face up or down.
        const auto viewNow=rig::mul(posedRig.headRotation,physical);
        const rig::Vec v=rig::rotate(viewNow,{0,1,1});
        if(v.x*v.x+v.z*v.z>1e-4) {
            m_lastViewYaw=rig::wrapLookYaw(m_hmdYawOffset+std::atan2(v.x,v.z));
            m_lastViewYawValid=true;
        }
    }
    // The view's own left/right and forward/back shift from the headset (HMD move, hip
    // follow, turning about the head), for the next recall.
    {
        const rig::Vec shift=input.manual+m_hipHeadBias+(m_hipHeadXZFollow?hipContribution:rig::Vec{})+m_hipPivotShift;
        m_lastViewShift={shift.x,0,shift.z}; m_lastViewShiftValid=true;
    }
    posedRig.head=posedRig.head+m_hipPivotShift;            // m_hipHeadBias is in already
    posedRig.headOffset=posedRig.headOffset+m_hipPivotShift;
    for(auto& t:posedRig.tracker)t=t+m_hipPivotShift;
    for(int leg=0;leg<2;++leg){m_currentKneeBend[leg]=posedRig.kneeBend[leg];m_kneeFootAdjustment[leg]=posedRig.kneeFootAdjustment[leg];m_kneeFold[leg]=posedRig.kneeFold[leg];}
    const bool mappingActive=posed || m_reachSessionActive || fabsf(m_hmdBend)>1e-4f;
    if(mappingActive && !m_trackingMappingActive)m_trackingAnchor=input.physicalHead;
    m_trackingMappingActive=mappingActive;
    if(!mappingActive)m_trackingAnchor=input.physicalHead;
    const rig::Vec physicalMotion=rig::trackingPosition(input.physicalHead,m_trackingAnchor,
        {},posedRig.headRotation)-input.physicalHead;
    posedRig.head=posedRig.head+physicalMotion;
    for(auto& t:posedRig.tracker)t=t+physicalMotion;
    // "Body stays": the head moves on its own (turning, tilting, nodding, leaning the head)
    // and the body stays where it is, like a real neck. The body's place is taken with its
    // facing (switch on, headset reconnect, tracker-mode master reset) and when a pose (lean,
    // lie-down, bend) ends; poses start from the head as before. Nothing else moves it: after
    // putting the headset on or moving the chair, a tracker-mode master reset puts it back under the head.
    rig::Vec bodyShift{};
    if(BodyStays() && !mappingActive && m_hmdConnected.load()) {
        const rig::Vec head=input.physicalHead;
        if(!m_bodyAnchorValid || facingTaken) { m_bodyAnchor=head; m_bodyAnchorValid=true; }
        bodyShift={m_bodyAnchor.x-head.x,0,m_bodyAnchor.z-head.z};
        for(auto& t:posedRig.tracker)t=t+bodyShift;
    } else {
        m_bodyAnchorValid=false;
    }
    {
        std::lock_guard<std::mutex> lock(s_rigMutex);
        s_rigPose.holdHeight=standing.active;
        s_rigPose.referenceHeadY=standing.referenceY;
        s_rigPose.headOffset=posedRig.headOffset;
        s_rigPose.trackingAnchor=m_trackingAnchor;
        s_rigPose.headRotation=posedRig.headRotation;
        s_rigPose.lookRotation=rig::bodyHeadLook(lookFrame(posedRig.upperRotation),
            m_hmdYawOffset,m_hmdPitchOffset);
        s_rigPose.lookAnchor=m_lookAnchor;
    }
    // STATUS retains the existing manual + lean + body channel contract.
    // Publish the composed translation exactly once; the UI consumes it in
    // play-space mode, the hook consumes it in head-offset mode.
    s_posX.store(m_hmdPosX);s_posY.store(m_hmdPosY);s_posZ.store(m_hmdPosZ);
    s_leanX.store((float)(posedRig.headOffset.x-m_hmdPosX));
    s_leanY.store((float)(posedRig.headOffset.y-m_hmdPosY));
    s_leanZ.store((float)(posedRig.headOffset.z-m_hmdPosZ));
    s_bodyFollowX.store(0);s_bodyFollowY.store(0);s_bodyFollowZ.store(0);
    const rig::Vec external{}; // All movement is applied by the driver.
    TrackerDevice* trackers[6]={m_trkHips.get(),m_trkChest.get(),m_trkFootL.get(),
                               m_trkFootR.get(),m_trkKneeL.get(),m_trkKneeR.get()};
    for(int i=0;i<6;++i) if(trackers[i]) {
        auto* t=trackers[i];
        t->SetConnected(!m_trackersDisconnected);
        t->SetTracking(m_headTracking.seen);
        if(!m_trackersDisconnected) {
            const auto p=posedRig.tracker[i]-external;
            const auto q=posedRig.trackerRotation[i];
            t->SetTargetPosition(p.x,p.y,p.z);
            t->SetTargetRotation({q.w,q.x,q.y,q.z});
        }
        t->SubmitPose();
    }
    const auto handHead=posedRig.head-external;
    const auto handRotation=rig::mul(posedRig.upperRotation,rig::inverse(rig::yaw(input.yaw)));
    m_left->SetHmdPose((float)handHead.x,(float)handHead.y,(float)handHead.z,(float)input.yaw);
    m_right->SetHmdPose((float)handHead.x,(float)handHead.y,(float)handHead.z,(float)input.yaw);
    m_left->SetBodyRotation(handRotation);
    m_right->SetBodyRotation(handRotation);
    m_left->SetBodyOffset(0,0,0);m_right->SetBodyOffset(0,0,0);
    // Shoulders follow the chest target, independently of manual head offsets.
    // Manual chest-only edits (X/Z and yaw/pitch/roll) move the chest tracker
    // but NOT the arms, as in the older head-anchored version -- otherwise
    // every chest nudge swung both hands around the chest. Whole-body motion
    // (hips, chest Y which also lifts the head, lie-down, lean, flip, reach)
    // still carries the shoulders. When the chest is unedited this is the
    // exact same anchor as before.
    rig::Vec torsoPosition=posedRig.tracker[1];
    rig::Quat torsoRotation=posedRig.trackerRotation[1];
    if(std::fabs(input.offsets[1][0])+std::fabs(input.offsets[1][2])+std::fabs(input.offsets[1][3])
       +std::fabs(input.offsets[1][4])+std::fabs(input.offsets[1][5])>1e-9) {
        rig::Input torsoInput=input;
        torsoInput.offsets[1][0]=torsoInput.offsets[1][2]=0;
        torsoInput.offsets[1][3]=torsoInput.offsets[1][4]=torsoInput.offsets[1][5]=0;
        const rig::Output torsoRig=rig::build(torsoInput);
        torsoPosition=torsoRig.tracker[1]+physicalMotion+bodyShift+m_hipPivotShift;
        torsoRotation=torsoRig.trackerRotation[1];
    }
    m_left->SetTorsoPose(torsoPosition,torsoRotation,!m_trackersDisconnected);
    m_right->SetTorsoPose(torsoPosition,torsoRotation,
        !m_trackersDisconnected && !m_headpatActive);
    // Whole-body scale: the arm system (shoulders + reach) scales with the rest
    // of the body so everything stays proportional when the body is resized.
    {
        m_left->SetBodyScale((float)input.scale);
        m_right->SetBodyScale((float)input.scale);
        m_left->SetBodyDimensions(dimensions,customDimensions);
        m_right->SetBodyDimensions(dimensions,customDimensions);
    }

    // Idle life on the hands (Stage 3). The controller itself gates idle off in
    // Position mode and ramps it smoothly. The arm-idle UI toggle can disable it
    // entirely -- useful because the left hand anchors the VRChat menu, and idle
    // drift there makes the menu move under a right-hand cursor.
    float armIdle = m_armIdleOn.load() ? m_idleAmpScale.load() : 0.0f;
    m_left->SetIdleMotion(armIdle);
    m_right->SetIdleMotion(armIdle);
    // Manual yaw now enters the same facing consumers as physical yaw:
    // body targets, shoulders and hand/menu anchors follow the same rules.
    // Pitch remains solely in the stable HMD hook.

    // Apply right stick freeze when positioning lock is active
    // A stick consumed by look/tracker controls must not replay a latched
    // locomotion value through UpdateButtons, even after its raw axes are zeroed.
    const bool rightStickOwned=RightStickOwner()==RightOwner::Look || RightStickOwner()==RightOwner::Tracker;
    m_right->SetThumbstickFreeze(hasInput && m_dpadFreezeActive && !rightStickOwned, m_frozenRightX, m_frozenRightY);
    m_left->SetThumbstickFreeze(false);

    // Build routed VR output states from the routing table. A physical
    // button's value is analog for LT/RT sources and digital for the rest.
    auto srcVal = [&](int src) -> float {
        if (src < 0 || !hasInput) return 0.f;
        auto& gp = xi.Gamepad;
        if (src == (int)Btn::LT) return ControllerDevice::NormTrigger(gp.bLeftTrigger);
        if (src == (int)Btn::RT) return ControllerDevice::NormTrigger(gp.bRightTrigger);
        static const WORD kMask[kNumButtons] = {
            XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN,
            XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_RIGHT,
            XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB,
            0x0400, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B,
            XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
            XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
            0, 0, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START
        };
        if (src == (int)Btn::Guide) return 0.f; // reserved by ownership helper
        return (gp.wButtons & kMask[src]) ? 1.f : 0.f;
    };
    ControllerDevice::VrOuts lOuts, rOuts;
    lOuts.trigger    = srcVal(m_vrOutSource[(int)VROut::LTrigger].load());
    rOuts.trigger    = srcVal(m_vrOutSource[(int)VROut::RTrigger].load());
    lOuts.grip       = srcVal(m_vrOutSource[(int)VROut::LGrip].load());
    rOuts.grip       = srcVal(m_vrOutSource[(int)VROut::RGrip].load());
    lOuts.a          = srcVal(m_vrOutSource[(int)VROut::LA].load())    > 0.5f;
    lOuts.b          = srcVal(m_vrOutSource[(int)VROut::LBtnB].load()) > 0.5f;
    rOuts.a          = srcVal(m_vrOutSource[(int)VROut::RA].load())    > 0.5f;
    rOuts.b          = srcVal(m_vrOutSource[(int)VROut::RBtnB].load()) > 0.5f;
    // In pose mode the four pose-control buttons do pose actions, NOT their VR
    // outputs -- suppress each so nothing leaks into the game while posing:
    //   X          -> cycles bank 0  (normally Right B)
    //   D-pad right -> cycles bank 1  (normally Left A)
    //   A          -> saves bank 0   (normally Right A)
    //   D-pad up    -> deletes slot   (normally Left B)
    if (m_poseModeActive) {
        if (m_vrOutSource[(int)VROut::RBtnB].load() == (int)Btn::X)      rOuts.b = false;
        if (m_vrOutSource[(int)VROut::LA].load()    == (int)Btn::DRight) lOuts.a = false;
        if (m_vrOutSource[(int)VROut::RA].load()    == (int)Btn::A)      rOuts.a = false;
        if (m_vrOutSource[(int)VROut::LBtnB].load() == (int)Btn::DUp)    lOuts.b = false;
    }
    // In tracker mode, D-pad up cycles trackers -- suppress its Left-B VR output
    // so cycling doesn't leak a button press into the game.
    if (m_fbtActive && m_vrOutSource[(int)VROut::LBtnB].load() == (int)Btn::DUp)
        lOuts.b = false;
    // PlayStation touchpad: left half -> left trackpad, right half -> right trackpad.
    if (hasInput && (inputFrame.flags & xklink::FlagTouchpad) && m_touchpadAsTrackpad.load()) {
        lOuts.hasTouchpad = rOuts.hasTouchpad = true;
        lOuts.padTouch = (inputFrame.flags & xklink::FlagTouchLeft)  != 0;
        rOuts.padTouch = (inputFrame.flags & xklink::FlagTouchRight) != 0;
        lOuts.padClick = (inputFrame.flags & xklink::FlagClickLeft)  != 0;
        rOuts.padClick = (inputFrame.flags & xklink::FlagClickRight) != 0;
        lOuts.padX = touchpad::Unpack(inputFrame.touch[0]); lOuts.padY = touchpad::Unpack(inputFrame.touch[1]);
        rOuts.padX = touchpad::Unpack(inputFrame.touch[2]); rOuts.padY = touchpad::Unpack(inputFrame.touch[3]);
    }
    lOuts.sys        = srcVal(m_vrOutSource[(int)VROut::LSys].load())  > 0.5f;
    rOuts.sys        = srcVal(m_vrOutSource[(int)VROut::RSys].load())  > 0.5f;

    // Stick click is not a fixed VR output -- it's an ordinary remappable
    // action (Act::LeftStickClick / RightStickClick), bound to L3/R3 by
    // default in thumbstick/trackpad mode. Scan for whichever button (if
    // any) currently has that action bound in its resolved context and is
    // physically held, so remapping the action moves the click with it.
    auto stickClickHeld = [&](Act want) -> bool {
        for (int b = 0; b < kNumButtons; b++) {
            int ctx = 0;
            if (m_bindPerMode[b].load()) {
                int sm = kBtnIsLeftSide[b] ? m_leftStickMode.load()
                                           : m_rightStickMode.load();
                int eff = (sm >= 0) ? sm : m_globalMode.load();
                ctx = (eff == static_cast<int>(GlobalMode::Position)) ? 0 : 1;
            }
            if (m_bindings[b][(int)Press::Single][ctx].load() == (int)want
                && srcVal(b) > 0.5f)
                return true;
        }
        return false;
    };
    lOuts.stickClick = !HmdMoveOwnsLeft() && stickClickHeld(Act::LeftStickClick);
    rOuts.stickClick = RightStickOwner() != RightOwner::Look && stickClickHeld(Act::RightStickClick);

    m_left->SetInputEnabled(hasInput);
    m_right->SetInputEnabled(hasInput);
    m_left->m_dt  = dt;
    m_right->m_dt = dt;
    // While HMD position mode owns the left stick, feed the left controller a
    // copy of the input with its stick zeroed, so neither the arm (UpdateArm)
    // nor the thumbstick/trackpad components (UpdateButtons) respond to it.
    // Left stick is frozen only during HMD-position mode, or when the left
    // stick is actively controlling the LEFT FOOT in tracker mode. In normal
    // tracker mode the left stick stays live so the user can still move.
    bool freezeLeft = HmdMoveOwnsLeft() || (m_fbtActive && m_fbtLeftFoot);
    XINPUT_STATE xiLeft = xi;
    if (freezeLeft) {
        xiLeft.Gamepad.sThumbLX = 0;
        xiLeft.Gamepad.sThumbLY = 0;
    }
    m_left->RunFrame(xiLeft, static_cast<DriveMode>(m_leftAxisMode.load()), effLeft, paused || !hasInput || freezeLeft, lOuts);
    // Right stick drives the trackers whenever tracker mode is active, so the
    // right controller is frozen there -- UNLESS headpat is active,
    // which need the right controller to move (so they work in every mode).
    XINPUT_STATE xiRight = xi;
    // Headpat, tracker mode and HMD look can all be on at once: the one
    // activated LAST owns the right stick (see RightStickOwner).
    const RightOwner rOwner = RightStickOwner();
    bool freezeRightFbt = rOwner == RightOwner::Tracker;
    bool freezeRightLook = rOwner == RightOwner::Look;
    // paused only stops UpdateArm; UpdateButtons still publishes stick axes.
    // Consume BOTH axes here so looking/reaching cannot also turn/walk in-game.
    if (freezeRightFbt || freezeRightLook) { xiRight.Gamepad.sThumbRX = 0; xiRight.Gamepad.sThumbRY = 0; }
    // Headpat applies the official Open gesture while active; synced every
    // frame so every path that turns headpat on/off (Guide, tracker cancel,
    // HMD look, reset, pose recall) is covered.
    SyncHeadpatGesture();
    m_right->RunFrame(xiRight, static_cast<DriveMode>(m_rightAxisMode.load()),
                      effRight, paused || !hasInput || freezeRightLook || freezeRightFbt, rOuts);
    // Acknowledge only after both controllers have published neutral buttons/axes.
    // Developer log: report gesture changes (internal ids, see controller_device.h).
    const int gl = m_left->GetLatchedGesture(), gr = m_right->GetLatchedGesture();
    if (gl != m_loggedGesture[0]) { if (m_loggedGesture[0] >= 0) DebugLog("left gesture -> %d", gl);  m_loggedGesture[0] = gl; }
    if (gr != m_loggedGesture[1]) { if (m_loggedGesture[1] >= 0) DebugLog("right gesture -> %d", gr); m_loggedGesture[1] = gr; }
}

// ── HMD pose interception ────────────────────────────────────────────────────

std::atomic<float>                    BatonVRProvider::s_lookYaw{0.f};
std::atomic<float>                    BatonVRProvider::s_lookPitch{0.f};
std::atomic<float>                    BatonVRProvider::s_posX{0.f};
std::atomic<float>                    BatonVRProvider::s_leanX{0.f};
std::atomic<float>                    BatonVRProvider::s_leanY{0.f};
std::atomic<float>                    BatonVRProvider::s_leanZ{0.f};
std::atomic<float>                    BatonVRProvider::s_leanRoll{0.f};
std::atomic<float>                    BatonVRProvider::s_bodyFollowX{0.f};
std::atomic<float>                    BatonVRProvider::s_bodyFollowY{0.f};
std::atomic<float>                    BatonVRProvider::s_bodyFollowZ{0.f};
std::atomic<float>                    BatonVRProvider::s_posY{0.f};
std::atomic<float>                    BatonVRProvider::s_posZ{0.f};
std::atomic<int>   BatonVRProvider::s_hookHmdCalls{0};
std::atomic<float> BatonVRProvider::s_lastPoseX{0.f};
std::atomic<float> BatonVRProvider::s_lastPoseY{0.f};
std::atomic<float> BatonVRProvider::s_lastResult{-1.f};
BatonVRProvider::FnPoseUpdated   BatonVRProvider::s_realPoseUpdated = nullptr;
void**                                BatonVRProvider::s_hostVtable = nullptr;
int                                   BatonVRProvider::s_poseUpdatedSlot = -1;
bool                                  BatonVRProvider::s_hookInstalled = false;

std::mutex BatonVRProvider::s_rigMutex;
BatonVRProvider::SharedRigPose BatonVRProvider::s_rigPose;
BatonVRProvider::LookDiagnostic BatonVRProvider::s_lookDiagnostic;

void BatonVRProvider::HookedPoseUpdated(
    void* self, uint32_t device, const vr::DriverPose_t& pose, uint32_t size)
{
    if(device==0 && (!pose.poseIsValid || !pose.deviceIsConnected)) {
        std::lock_guard<std::mutex> lock(s_rigMutex);
        s_rigPose.rawValid=false;
    }
    if(device!=0 || !pose.poseIsValid || !pose.deviceIsConnected) {
        s_realPoseUpdated(self,device,pose,size);return;
    }
    s_hookHmdCalls.fetch_add(1);
    s_lastPoseX.store((float)pose.vecPosition[0]);
    s_lastPoseY.store((float)pose.vecPosition[1]);
    s_lastResult.store((float)pose.result);
    const auto& w=pose.qWorldFromDriverRotation;
    const auto& h=pose.qRotation;
    const rig::Quat world=rig::normalized({w.w,w.x,w.y,w.z});
    const rig::Quat head=rig::normalized({h.w,h.x,h.y,h.z});
    const auto& dh=pose.qDriverFromHeadRotation;
    const rig::Quat headFromDriver=rig::normalized({dh.w,dh.x,dh.y,dh.z});
    const rig::Vec headOffset{pose.vecDriverFromHeadTranslation[0],
                              pose.vecDriverFromHeadTranslation[1],
                              pose.vecDriverFromHeadTranslation[2]};
    const rig::Vec origin{pose.vecWorldFromDriverTranslation[0],
                          pose.vecWorldFromDriverTranslation[1],
                          pose.vecWorldFromDriverTranslation[2]};
    rig::Vec raw=origin+rig::rotate(world,
        rig::Vec{pose.vecPosition[0],pose.vecPosition[1],pose.vecPosition[2]}+rig::rotate(head,headOffset));
    SharedRigPose command;
    {
        std::lock_guard<std::mutex> lock(s_rigMutex);
        s_rigPose.rawPosition=raw;
        s_rigPose.rawRotation=rig::mul(rig::mul(world,head),headFromDriver);
        s_rigPose.rawValid=true;
        s_rigPose.rawTick=GetTickCount64();
        s_rigPose.rawTrackingOK=pose.result==vr::TrackingResult_Running_OK;
        s_rigPose.rawResult=pose.result;
        command=s_rigPose;
    }
    // Apply the virtual pose as a tracking-universe transform. Keep the
    // physical qRotation/position and its velocity derivatives in their native
    // driver frame; SteamVR then predicts and renders in one consistent space.
    const auto base=rig::normalized(command.headRotation);
    const auto q=rig::normalized(rig::mul(command.lookRotation,base));
    const auto mappedWorld=rig::normalized(rig::mul(q,world));
    // Look rotates about a captured head location. Synthetic movement remains
    // in world space. No incoming head orientation/position changes this shift.
    const auto shift=rig::headLookShift(base,q,command.trackingAnchor,
        command.lookAnchor,command.headOffset);
    const auto mappedOrigin=rig::rotate(q,origin)+shift;
    vr::DriverPose_t mod=pose;
    // Keep native IMU-to-head calibration, orientation and timestamps. The
    // calibrated height constraint below projects vertical translation and
    // its derivatives together. Manual look remains extrinsic,
    // just like recline, instead of an extra post-physical optical rotation.
    mod.qWorldFromDriverRotation={mappedWorld.w,mappedWorld.x,mappedWorld.y,mappedWorld.z};
    mod.vecWorldFromDriverTranslation[0]=mappedOrigin.x;
    mod.vecWorldFromDriverTranslation[1]=mappedOrigin.y;
    mod.vecWorldFromDriverTranslation[2]=mappedOrigin.z;
    if(command.holdHeight) {
        // Ignore physical vertical head-centre translation after calibration.
        // Preserve native rotation and X/Z motion. Match vertical velocity AND
        // acceleration to this constraint before the existing body/look mapping.
        const auto actual=origin+rig::rotate(world,
            rig::Vec{pose.vecPosition[0],pose.vecPosition[1],pose.vecPosition[2]}+rig::rotate(head,headOffset));
        const auto correction=rig::rotate(rig::inverse(world),{0,command.referenceHeadY-actual.y,0});
        mod.vecPosition[0]+=correction.x;mod.vecPosition[1]+=correction.y;mod.vecPosition[2]+=correction.z;
        const auto lever=rig::rotate(head,headOffset);
        const rig::Vec omega{pose.vecAngularVelocity[0],pose.vecAngularVelocity[1],pose.vecAngularVelocity[2]};
        const auto headVelocity=rig::rotate(world,
            rig::Vec{pose.vecVelocity[0],pose.vecVelocity[1],pose.vecVelocity[2]}+rig::cross(omega,lever));
        const auto velocityCorrection=rig::rotate(rig::inverse(world),{0,-headVelocity.y,0});
        mod.vecVelocity[0]+=velocityCorrection.x;mod.vecVelocity[1]+=velocityCorrection.y;mod.vecVelocity[2]+=velocityCorrection.z;
        const rig::Vec alpha{pose.vecAngularAcceleration[0],pose.vecAngularAcceleration[1],pose.vecAngularAcceleration[2]};
        const auto headAcceleration=rig::rotate(world,
            rig::Vec{pose.vecAcceleration[0],pose.vecAcceleration[1],pose.vecAcceleration[2]}+
            rig::cross(alpha,lever)+rig::cross(omega,rig::cross(omega,lever)));
        const auto accelerationCorrection=rig::rotate(rig::inverse(world),{0,-headAcceleration.y,0});
        mod.vecAcceleration[0]+=accelerationCorrection.x;mod.vecAcceleration[1]+=accelerationCorrection.y;mod.vecAcceleration[2]+=accelerationCorrection.z;
    }
    // Memory-only snapshot. Formatting/file I/O never runs on the pose thread.
    {
        std::lock_guard<std::mutex> lock(s_rigMutex);
        ++s_lookDiagnostic.sequence;
        s_lookDiagnostic.input=pose;
        s_lookDiagnostic.output=mod;
        s_lookDiagnostic.command=command;
    }
    s_realPoseUpdated(self,device,mod,size);
}

// Patch the IVRServerDriverHost vtable so TrackedDevicePoseUpdated routes
// through HookedPoseUpdated. Uses VirtualProtect to make the vtable slot
// writable, swaps the pointer, and remembers the original for uninstall.
void BatonVRProvider::InstallHmdHook() {
    if (s_hookInstalled) return;

    void* host = vr::VRServerDriverHost();
    if (!host) return;

    // First member of a C++ object is its vtable pointer
    void** vtable = *reinterpret_cast<void***>(host);

    // TrackedDevicePoseUpdated's slot in IVRServerDriverHost. The interface has
    // shifted across versions; the current layout (host _006/_008) places it at
    // index 1 (after TrackedDeviceAdded at 0). Verified against the SDK headers
    // shipped with this build.
    const int slot = 1;

    s_hostVtable      = vtable;
    s_poseUpdatedSlot = slot;
    s_realPoseUpdated = reinterpret_cast<FnPoseUpdated>(vtable[slot]);

    DWORD oldProtect = 0;
    if (VirtualProtect(&vtable[slot], sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        vtable[slot] = reinterpret_cast<void*>(&HookedPoseUpdated);
        VirtualProtect(&vtable[slot], sizeof(void*), oldProtect, &oldProtect);
        s_hookInstalled = true;
    }
}

// ── Action dispatch ──────────────────────────────────────────────────────────
// Executes a bound action. Called by the binding engine in RunFrame whenever
// a press event matches a configured binding. Every action that changes a
// mode fires the confirm vibration.

// Position lock: freezes both sticks in Position mode (D-pad down outside every mode).
void BatonVRProvider::TogglePositionFreeze(const XINPUT_GAMEPAD& g, const std::function<void()>& vibrate) {
    if (!m_dpadFreezeActive) {
        m_frozenRightX = ControllerDevice::NormAxis(g.sThumbRX);
        m_frozenRightY = ControllerDevice::NormAxis(g.sThumbRY);
        m_leftStickMode.store(static_cast<int>(GlobalMode::Position));
        m_rightStickMode.store(static_cast<int>(GlobalMode::Position));
        m_dpadFreezeActive = true;
    } else {
        m_frozenRightX = m_frozenRightY = 0.f;
        m_leftStickMode.store(-1);
        m_rightStickMode.store(-1);
        m_dpadFreezeActive = false;
    }
    vibrate();
}

void BatonVRProvider::DoAction(int act, const XINPUT_GAMEPAD& g,
                                     const std::function<void()>& vibrate) {
    DebugLog("action: %s", ActionName(act));
    // Safety: any action that enters a mode which repurposes the sticks must
    // release a lingering position-lock freeze. Without this, the thumbstick
    // freeze can survive into another mode and silently override thumbstick with
    // frozen values -- making thumbstick mode appear permanently dead while
    // position/trackpad still work.
    switch ((Act)act) {
        case Act::TogglePitch: case Act::ToggleHmdPosition:
        case Act::ToggleFullBody: case Act::TogglePoseMode:
        case Act::ToggleHeadpat:
            if (m_dpadFreezeActive) {
                m_dpadFreezeActive = false;
                m_frozenRightX = m_frozenRightY = 0.f;
            }
            break;
        default: break;
    }
    switch ((Act)act) {

    case Act::CycleLeftAxis:
        m_leftAxisMode.store(
            (m_leftAxisMode.load() + 1) % static_cast<int>(DriveMode::COUNT));
        vibrate();
        break;

    case Act::CycleRightAxis:
        m_rightAxisMode.store(
            (m_rightAxisMode.load() + 1) % static_cast<int>(DriveMode::COUNT));
        vibrate();
        break;

    case Act::ToggleLeftStick: {
        // Keep both HMD modes and the pose active; hand/locomotion owns
        // the left stick until HMD movement is explicitly reclaimed.
        // Exiting a mode that owns the left stick (HMD move, left-foot posing)
        // always lands in thumbstick; otherwise D-pad left toggles as before.
        // Where it lands on exit is the UI's "exit to" choice (EXITSTICK).
        const bool exitingMode = HmdMoveOwnsLeft() || m_fbtLeftFoot;
        const int  exitPrev = HmdMoveOwnsLeft() ? m_leftPrevMove : m_leftPrevFoot;
        m_hmdMoveOwnsLeft=false;
        m_moveVelocity={};
        m_fbtLeftFoot=false;
        int cur = m_leftStickMode.load();
        m_leftStickMode.store(
            exitingMode ? ExitStickTarget(exitPrev)
            : cur == static_cast<int>(GlobalMode::Trackpad) ? ExitStickTarget(m_leftPrevPad)
            : cur == static_cast<int>(GlobalMode::Thumbstick) ? static_cast<int>(GlobalMode::Position)
            : static_cast<int>(GlobalMode::Thumbstick));
        vibrate();
        break;
    }

    case Act::ToggleRightStick: {
        // While in HMD LOOK mode (right stick), B exits it. B does NOT exit HMD
        // MOVE mode -- that's a left-stick mode, so exiting it belongs to a
        // left-side control, not B.
        // B acts on whichever mode OWNS the right stick. Exiting HMD look or
        // tracker mode always lands in thumbstick. If headpat owns the stick
        // (turned on after them), B toggles the stick normally and they stay on.
        const RightOwner owner = RightStickOwner();
        if (owner == RightOwner::Look) { m_hmdLookActive = false; ExitRightStick(m_rightPrevLook); vibrate(); break; }
        if (owner == RightOwner::Tracker) {
            // In tracker mode, B single-press EXITS tracker mode. Tracker
            // CYCLING is on D-pad up. Save the selection so re-entry restores it.
            m_savedFbtRightSel = m_fbtRightSel;
            m_savedFbtAxisSetR = m_fbtAxisSetR;
            m_savedFbtAxisSetL = m_fbtAxisSetL;
            m_fbtSelSaved = true;
            m_fbtActive = false;
            m_fbtLeftFoot = false;
            ExitRightStick(m_rightPrevFbt);
            vibrate();
            break;
        }
        int cur = m_rightStickMode.load();
        m_rightStickMode.store(
            cur == static_cast<int>(GlobalMode::Trackpad) ? ExitStickTarget(m_rightPrevPad)  // exiting trackpad
            : cur == static_cast<int>(GlobalMode::Thumbstick)
            ? static_cast<int>(GlobalMode::Position)
            : static_cast<int>(GlobalMode::Thumbstick));
        // Explicitly choosing a stick mode releases any position-lock freeze --
        // otherwise a lingering freeze silently overrides thumbstick with frozen
        // values, making thumbstick mode appear dead while other modes work.
        if (m_dpadFreezeActive) { m_dpadFreezeActive = false; m_frozenRightX = m_frozenRightY = 0.f; }
        vibrate();
        break;
    }

    case Act::LeftStickTrackpad:
        // With the touchpad as the trackpads the sticks have no trackpad mode.
        if (TouchpadTrackpads()) break;
        // Deliberate exception to the "Leaving a mode" setting: D-pad left
        // double in HMD move or left-foot posing exits straight into trackpad.
        m_hmdMoveOwnsLeft=false;
        m_moveVelocity={};
        m_fbtLeftFoot=false;
        if (m_leftStickMode.load() != static_cast<int>(GlobalMode::Trackpad)) m_leftPrevPad = m_leftStickMode.load();
        m_leftStickMode.store(static_cast<int>(GlobalMode::Trackpad));
        vibrate();
        break;

    case Act::RightStickTrackpad:
        if (TouchpadTrackpads()) break;
        // Deliberate exceptions to the "Leaving a mode" setting:
        //  B double in HMD look or tracker mode exits it straight into trackpad.
        // B does NOT exit HMD move (left-stick mode).
        if (RightStickOwner() == RightOwner::Tracker) {
            // Save the selection so re-entry restores it (as B single does).
            m_savedFbtRightSel = m_fbtRightSel;
            m_savedFbtAxisSetR = m_fbtAxisSetR;
            m_savedFbtAxisSetL = m_fbtAxisSetL;
            m_fbtSelSaved = true;
            m_fbtActive = false;
            m_fbtLeftFoot = false;                                            // then on to trackpad
        } else if (RightStickOwner() == RightOwner::Look) m_hmdLookActive = false;   // then on to trackpad
        if (m_rightStickMode.load() != static_cast<int>(GlobalMode::Trackpad)) m_rightPrevPad = m_rightStickMode.load();
        m_rightStickMode.store(static_cast<int>(GlobalMode::Trackpad));
        if (m_dpadFreezeActive) { m_dpadFreezeActive = false; m_frozenRightX = m_frozenRightY = 0.f; }
        vibrate();
        break;

    case Act::ToggleBothFeet:
        // D-pad up DOUBLE-press in tracker mode: toggle the LEFT stick between
        // normal locomotion and controlling the LEFT foot (both-feet dance). On
        // engage, snap the RIGHT stick to the right foot and take the left stick
        // from HMD move if it was active (last action wins).
        if (m_fbtActive) {
            m_fbtLeftFoot = !m_fbtLeftFoot;
            if (m_fbtLeftFoot) { m_leftPrevFoot = m_leftStickMode.load(); m_fbtRightSel = 2; m_hmdMoveOwnsLeft = false; m_moveVelocity={}; vibrate(); }
            vibrate();
        }
        break;

    case Act::ResetPose:
        // In pose mode, Y single EXITS pose mode (same as double-tap, more
        // convenient). X / D-pad right cycle, D-pad up long deletes.
        if (m_poseModeActive) { m_poseModeActive = false; vibrate(); break; }
        // Y resets ONLY what you are currently editing:
        //   HMD look  -> the current R3 axis set (look yaw/pitch, or reach/bend)
        //   HMD move  -> the current L3 axis set (X/Y, X/Z, or lean/flip)
        //   Tracker   -> only the selected tracker (plus the left foot when the
        //                left stick is driving it)
        // HMD move counts only while it OWNS the left stick. After D-pad left
        // hands the stick back, its pose is retained but Y resets the hands.
        // Use D-pad left + Y long press to reset every sub-mode at once.
        {
            bool didAny = false;
            if (m_hmdLookActive)   { ResetHmdLookAxes(false);    didAny = true; }
            if (HmdMoveOwnsLeft()) { ResetHmdMoveAxes(false);    didAny = true; }
            if (m_fbtActive)       { ResetTrackerOffsets(false); didAny = true; }
            if (didAny) { vibrate(); break; }
        }
        // Outside all modes: reset ONLY the controllers.
        ResetHands();
        vibrate();
        break;

    case Act::TogglePitch:
        m_hmdLookActive = !m_hmdLookActive;
        if (m_hmdLookActive) {
            // Preserve the R3 sub-mode across exit/re-entry, like HMD move.
            m_lookR3Was = (g.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
            // Headpat stays on; look was activated later so it owns the stick.
            m_lookSeq = ++m_modeSeq;
            m_rightPrevLook = m_rightStickMode.load();   // for "exit to previous"
            m_poseModeActive = false; // always exits pose mode
            if (m_modeExclusive.load()) {
                // Exclusive: exit tracker mode too. HMD MOVE may stay (move+look
                // coexist by design -- different sticks, no button collision).
                if (m_fbtActive) {
                    m_savedFbtRightSel = m_fbtRightSel;
                    m_savedFbtAxisSetR = m_fbtAxisSetR;
                    m_savedFbtAxisSetL = m_fbtAxisSetL;
                    m_fbtSelSaved = true;
                    m_fbtActive = false; m_fbtLeftFoot = false;
                }
            }
        } else {
            ExitRightStick(m_rightPrevLook);   // exiting HMD look (see EXITSTICK)
        }
        vibrate();
        break;

    case Act::ToggleHmdPosition:
        // Reclaim from normal left controls without toggling the retained mode
        // off. A subsequent long press while already editing exits move only.
        if (HmdMoveOwnsLeft()) {
            m_hmdPositionActive=false;
            m_hmdMoveOwnsLeft=false;
            m_leftStickMode.store(ExitStickTarget(m_leftPrevMove)); // exit (see EXITSTICK)
        } else {
            m_leftPrevMove = m_leftStickMode.load();
            m_hmdPositionActive=true;
            m_hmdMoveOwnsLeft=true;
        }
        m_moveVelocity={};
        m_l3WasDown=(g.wButtons & XINPUT_GAMEPAD_LEFT_THUMB)!=0;
        // HMD move uses the LEFT stick. The left stick is contested only by
        // left-foot posing: activating HMD move (the later action) takes it.
        if (m_hmdPositionActive) {
            m_fbtLeftFoot = false;
            m_poseModeActive = false; // always exits pose mode
            if (m_modeExclusive.load()) {
                // Exclusive: exit tracker mode too. HMD LOOK may stay (coexist).
                if (m_fbtActive) {
                    m_savedFbtRightSel = m_fbtRightSel;
                    m_savedFbtAxisSetR = m_fbtAxisSetR;
                    m_savedFbtAxisSetL = m_fbtAxisSetL;
                    m_fbtSelSaved = true;
                    m_fbtActive = false;
                }
            }
        }
        // Sub-mode (normal/Z/lean) is intentionally NOT reset on exit -- it is
        // remembered across exit/re-entry, same as tracker selection persists.
        // (Use the explicit reset button to zero it if you want a clean slate.)
        vibrate();
        break;

    case Act::ToggleFullBody:
        m_fbtActive = !m_fbtActive;
        if (m_fbtActive) {
            // Headpat stays on; tracker was activated later so it owns the stick.
            m_fbtSeq = ++m_modeSeq;
            m_rightPrevFbt = m_rightStickMode.load();    // for "exit to previous"
            // Restore the tracker selection + axis sets from last exit, so you
            // come back controlling the same tracker on the same axis. First
            // time (nothing saved yet) defaults to hips / axis set 0.
            if (m_fbtSelSaved) {
                m_fbtRightSel = m_savedFbtRightSel;
                m_fbtAxisSetR = m_savedFbtAxisSetR;
                m_fbtAxisSetL = m_savedFbtAxisSetL;
            } else {
                m_fbtRightSel = 0;
            }
            m_fbtLeftFoot = false;
            m_poseModeActive = false; // entering tracker mode exits pose mode
            if (m_modeExclusive.load()) {
                // Exclusive: entering tracker mode exits BOTH HMD modes, so the
                // shared buttons (D-pad up/down) unambiguously mean tracker
                // controls while you're in tracker mode.
                m_hmdLookActive = false;
                m_hmdPositionActive = false; m_hmdMoveOwnsLeft=false;
                // Sub-mode NOT reset -- remembered for next time HMD move is used.
            }
            // Trackers are NOT auto-reconnected on entry (persistent disconnect).
        } else {
            // Exiting tracker mode: SAVE which tracker + axis + left-foot state we
            // were controlling so re-entry restores it exactly. HMD move (if
            // active) is left untouched.
            m_savedFbtRightSel = m_fbtRightSel;
            m_savedFbtAxisSetR = m_fbtAxisSetR;
            m_savedFbtAxisSetL = m_fbtAxisSetL;
            m_fbtSelSaved = true;
            m_fbtLeftFoot = false;
        }
        vibrate();
        break;

    case Act::TogglePoseMode:
        m_poseModeActive = !m_poseModeActive;
        if (m_poseModeActive) {
            if (m_modeExclusive.load()) {
                // Exclusive: leaving all other modes on entry to pose mode.
                m_fbtActive = false;
                m_hmdLookActive = false;
                m_hmdPositionActive = false; m_hmdMoveOwnsLeft=false;
            }
            m_poseCurrent[0] = -1;
            m_poseCurrent[1] = -1;
        }
        vibrate();
        break;

    case Act::SavePoseA:
    case Act::SavePoseB:
        // Save the current pose into the first empty slot of the bank (bank 0
        // for A, bank 1 for D-pad down). Only in pose mode. If all 5 slots are
        // full, replaces slot 1. Double-buzz confirms the save.
        if (m_poseModeActive) {
            int bank = ((Act)act == Act::SavePoseA) ? 0 : 1;
            SavePoseFirstEmpty(bank);
            vibrate(); vibrate();
        }
        break;

    case Act::CyclePose:
    case Act::CyclePoseB: {
        // Only acts in pose mode. Each button has its own bank of 5 slots and
        // its own cycle index. Advances to the next USED slot and snaps to it.
        if (!m_poseModeActive) break;
        int bank = ((Act)act == Act::CyclePose) ? 0 : 1;
        int start = m_poseCurrent[bank];
        for (int step = 1; step <= kNumPoseSlots; ++step) {
            int idx = (start + step) % kNumPoseSlots;
            if (idx < 0) idx += kNumPoseSlots;
            if (m_poseSlots[bank][idx].used) {
                ApplyPose(bank, idx);
                m_poseCurrent[bank] = idx;
                m_poseLastBank = bank;   // remember for delete
                vibrate();
                break;
            }
        }
        break;
    }

    case Act::DeletePose:
        // Only in pose mode. Deletes the slot you last recalled (in whichever
        // bank you last cycled -- X's bank 0 or D-pad right's bank 1). You STAY
        // in the current pose; only the saved slot is emptied, so it becomes
        // available to save into again. Triple-buzz confirms the delete.
        if (m_poseModeActive && m_poseLastBank >= 0) {
            int bank = m_poseLastBank;
            int idx  = m_poseCurrent[bank];
            if (idx >= 0 && idx < kNumPoseSlots && m_poseSlots[bank][idx].used) {
                m_poseSlots[bank][idx] = PoseSlot{}; // empty it
                SavePoseSlotsToRegistry();
                m_poseCurrent[bank] = -1; // nothing "current" now (pose stays live)
                vibrate(); vibrate(); vibrate();
            }
        }
        break;

    case Act::CycleTracker:
        // D-pad up single-press in tracker mode. If headpat owns the right
        // stick (it was turned on after tracker mode), this press hands the
        // stick back to the trackers -- headpat STAYS on (Guide turns it off).
        // Otherwise cycle which tracker the RIGHT
        // stick controls: hips -> chest -> right foot -> hips. (Knees are NOT a
        // separate stop -- they live inside "right foot"/"left foot" as axis
        // set 3, reached via R3/L3, see the axis-cycle comment above.)
        if (m_fbtActive) {
            if (RightStickOwner() == RightOwner::Headpat) {
                m_fbtSeq = ++m_modeSeq;
                vibrate();
                break; // this press just takes the stick back
            }
            m_fbtRightSel = (m_fbtRightSel + 1) % 3;
            // The shared axis-set index can be 0-3 while on the foot (which
            // reaches the knee too). Switching to hips/chest (only 3 sets) must
            // clamp it back into range, or a stale value of 3 would index
            // past the end of hips'/chest's 3-entry axis arrays.
            if (m_fbtRightSel != 2 && m_fbtAxisSetR > 2) m_fbtAxisSetR %= 3;
            vibrate();
        }
        break;

    case Act::CameraCapture:
        // D-pad Down double-click: fire the VRChat camera shutter.
        FireCameraCapture();
        vibrate();
        break;

    case Act::SnapLieDown:
        // Outside every mode (not tracker, pose, HMD move or HMD look): the position lock.
        if(!m_fbtActive) {
            if(!m_poseModeActive && !HmdMoveOwnsLeft() && !m_hmdLookActive) TogglePositionFreeze(g, vibrate);
            break;
        }
        if(m_fbtActive) {
            if(!m_snapActive) {
                // 1st press: sit down on the floor, legs out. The cycle is fixed: it
                // does the same from any pose. Tracker edits, knees, the hip-follow
                // displacement and the HMD move offset are set aside (m_snapLayer)
                // and cleared, so a seated or posed body can't bend it; standing up
                // puts them back. The body lies down in the facing it has now, the
                // same facing a recline, bend or short lean would keep (see input.yaw).
                const bool posedNow=m_rollAnchorLatched || fabsf(m_hmdLean)>1e-4f || fabsf(m_leanFlip)>1e-4f;
                const float snapFacing=posedNow ? m_leanAnchorYaw
                    : fabsf(m_hmdBend)>1e-4f ? m_bendAnchorYaw
                    : m_hipFollowLatched ? (float)m_hipFollowYaw : FacingYaw();
                {
                    SnapLayer l;
                    l.valid=true;
                    for(int i=0;i<6;++i) for(int a=0;a<6;++a) l.off[i][a]=m_fbtOff[i][a];
                    for(int leg=0;leg<2;++leg){l.kneeSwivel[leg]=m_kneeSwivel[leg];l.kneeBend[leg]=m_kneeBend[leg];l.kneeFold[leg]=m_kneeFold[leg];}
                    l.hipHeadBias=m_hipHeadBias;l.recalledHipHead=m_recalledHipHead;l.hipPivotShift=m_hipPivotShift;
                    l.hipRecallPending=m_hipRecallPending;l.hipTogglePending=m_hipTogglePending;
                    l.hipFollowLatched=m_hipFollowLatched;l.hipFollowYaw=m_hipFollowYaw;
                    l.hmdPos[0]=m_hmdPosX;l.hmdPos[1]=m_hmdPosY;l.hmdPos[2]=m_hmdPosZ;
                    ResetTrackerOffsets(true); // drops any older layer
                    m_snapLayer=l;
                }
                m_hmdPosX=m_hmdPosY=m_hmdPosZ=0.f;m_moveVelocity={};
                m_snapActive=true;
                m_snapProne=false;
                m_snapYaw=snapFacing;
                {
                    std::lock_guard<std::mutex> lock(s_rigMutex);
                    m_snapHeadReference=s_rigPose.rawValid?s_rigPose.rawRotation:rig::yaw(m_hmdYaw.load());
                }
                m_leanAnchorYaw=m_snapYaw;
                // Trackers edited while snapped are kept by the later presses.
                m_hmdLean=0.f;
                m_hmdBend=0.f;
                m_reachOffset={};m_reachRotation={};
                m_reachSessionActive=m_reachRearmed=m_commitReach=false;
                m_bendReferenceValid=false;m_captureBendReference=false;
                m_hmdPitchOffset=0.f;
                // The look yaw (the neck's turn) is honoured. "Body stays" on: the body lies
                // down in its kept facing and the head keeps its turn. Off: the body faces
                // the head, so the turn is folded into the captured facing and given back
                // when the lie-down ends (stand up, tracker reset), so nothing jumps.
                const double lookBefore=m_hmdYawOffset;
                if(BodyStays()) m_snapLookYaw=0;
                else { m_snapLookYaw=m_headTurn.look; SetLookYaw(0); }
                SetFlip(0.f);m_rollAnchorLatched=false;
                // The view keeps looking where it did (levelled): turn the reference by
                // the difference between the body's facing and where you looked, so the
                // look stick's turn is never counted twice and nothing jumps.
                m_snapHeadReference=rig::normalized(rig::mul(m_snapHeadReference,
                    rig::yaw(rig::wrapLookYaw(m_snapYaw+m_hmdYawOffset-m_hmdYaw.load()-lookBefore))));
                m_snapStep=1;
            } else if(m_snapStep==1) {
                // 2nd press (or the next press after using the recline): lie down on
                // the back, face up. The snap's anchor is kept.
                m_hmdLean=1.f;
                SetFlip(0.f);m_rollAnchorLatched=false;
                m_snapProne=false;
                m_snapStep=2;
            } else if(m_snapStep>=3) {
                // 4th press: stand up. Clears the lie-down and its recline/flip, and
                // puts back the pose set aside by the 1st press (tracker edits made
                // while snapped are replaced by it).
                m_snapActive=false;m_snapProne=false;m_leanFromSnap=false;
                m_hmdLean=0.f;SetFlip(0.f);m_rollAnchorLatched=false;
                m_snapChestWX=m_snapChestWZ=0.f;m_snapFeetWX=m_snapFeetWZ=0.f;
                m_snapHeadDown=0.f;m_snapHeadWX=m_snapHeadWZ=0.f;
                m_snapStep=0;
                RestoreSnapLook();
                if(m_snapLayer.valid) {
                    const SnapLayer& l=m_snapLayer;
                    for(int i=0;i<6;++i) for(int a=0;a<6;++a) m_fbtOff[i][a]=l.off[i][a];
                    for(int leg=0;leg<2;++leg){m_kneeSwivel[leg]=l.kneeSwivel[leg];m_kneeBend[leg]=l.kneeBend[leg];m_kneeFold[leg]=l.kneeFold[leg];m_kneeControl[leg]={};}
                    m_hipHeadBias=l.hipHeadBias;m_recalledHipHead=l.recalledHipHead;m_hipPivotShift=l.hipPivotShift;
                    m_hipRecallPending=l.hipRecallPending;m_hipTogglePending=l.hipTogglePending;
                    m_hipFollowLatched=l.hipFollowLatched;m_hipFollowYaw=l.hipFollowYaw;
                    m_hmdPosX=l.hmdPos[0];m_hmdPosY=l.hmdPos[1];m_hmdPosZ=l.hmdPos[2];m_moveVelocity={};
                    m_snapLayer.valid=false;
                }
                vibrate();
                break;
            } else {
                // 3rd press: turn over. Use the current continuous flip as the starting state.
                m_snapProne=!rig::faceDown(m_leanFlip);
                SetFlip(m_snapProne?1.f:0.f);
                m_snapStep=3;
            }
            m_leanFromSnap=true;
            vibrate();vibrate();
        }
        break;

    case Act::ToggleHeadpat:
        if (m_headpatActive) {
            // Turn off -- restore the arm pose and the saved axis/stick modes.
            m_right->SetArmState(m_savedRightArm);
            m_rightAxisMode.store(m_savedRightAxisMode);
            m_globalMode.store(m_savedGlobalMode);
            m_rightStickMode.store(m_savedRightStickMode);
            m_headpatActive = false;
        } else {
            m_savedRightArm       = m_right->GetArmState();
            m_savedRightAxisMode  = m_rightAxisMode.load();
            m_savedGlobalMode     = m_globalMode.load();
            m_savedRightStickMode = m_rightStickMode.load();
            // Headpat needs its own drive mode so the stick can move the hand.
            // We set it here and restore the saved modes on exit -- this is what
            // makes headpat work in EVERY mode (tracker, HMD look, normal). The
            // saved modes are what get restored, so tracker/look setup returns
            // intact when headpat ends.
            m_rightAxisMode.store(static_cast<int>(DriveMode::YX));
            m_rightStickMode.store(static_cast<int>(GlobalMode::Position));
            m_right->SnapHeadpatPose();
            m_headpatActive = true;
            m_headpatSeq = ++m_modeSeq;   // activated last -> owns the right stick
        }
        vibrate();
        break;

    case Act::TogglePositionLock:
        // In pose mode, D-pad down long-press SAVES the current pose to bank 1's
        // first empty slot (pairs with D-pad right cycling bank 1).
        if (m_poseModeActive) {
            SavePoseFirstEmpty(1);
            vibrate(); vibrate();
            break;
        }
        // Tracker disconnect/reconnect takes priority: it works even if HMD move
        // or look is also active (free-coexistence), because those modes don't
        // use D-pad down for anything -- so the disconnect must remain reachable.
        if (m_fbtActive) {
            if (m_trackersDisconnected) {
                // Trackers off + in tracker mode: RECONNECT and STAY in tracker
                // mode. Single buzz confirms.
                m_trackersDisconnected = false;
                vibrate();
                break;
            }
            // Trackers on: disconnect AND exit tracker mode in one action so GoGo
            // Loco works immediately. Persistent -- reconnect by re-entering
            // tracker mode and long-pressing D-pad down again. Double-buzz.
            m_trackersDisconnected = true;
            m_fbtActive = false;
            m_fbtLeftFoot = false;
            m_savedFbtRightSel = m_fbtRightSel;
            m_savedFbtAxisSetR = m_fbtAxisSetR;
            m_savedFbtAxisSetL = m_fbtAxisSetL;
            m_fbtSelSaved = true;
            vibrate(); vibrate();
            break;
        }
        // Not in tracker or pose mode (outside every mode, or in HMD move or look, which
        // don't use D-pad down): the body reset (body stays only). The
        // body is set up again under the head, facing where you look; poses and tracker
        // edits are kept. A pose keeps the facing it started with, so the reset only
        // works where the body can turn (see BodyTurnAllowed); elsewhere no buzz.
        if (!BodyStays() || !BodyTurnAllowed()) break;
        m_recenterBody = true;
        vibrate(); vibrate();
        break;

    default: break;
    }
}

// ── Scoped resets ─────────────────────────────────────────────────────────────
// all == false: Y single press, resets only the axis set / tracker in use.
// all == true : master reset (D-pad left + Y long), every sub-mode of the mode.

void BatonVRProvider::ResetHmdLookAxes(bool all) {
    // Sub-mode 0 = look (yaw/pitch), 1 = short reach/bend.
    if (all || m_hmdLookSub == 0) {
        SetLookYaw(0);   // the head's counted turn comes back by all the turns it made
        m_hmdPitchOffset = 0.f;
    }
    if (all || m_hmdLookSub == 1) {
        m_hmdBend = 0.f;
        m_reachOffset = {}; m_reachRotation = {};
        m_bendReferenceValid = false; m_captureBendReference = false;
        m_reachSessionActive = m_reachRearmed = m_commitReach = false;
    }
}

void BatonVRProvider::ResetHmdMoveAxes(bool all) {
    // Sub-mode 0 = X/Y, 1 = X/Z, 2 = lean (recline) / flip.
    m_moveVelocity = {};
    if (all || m_hmdMoveSub == 0 || m_hmdMoveSub == 1) m_hmdPosX = 0.f;
    if (all || m_hmdMoveSub == 0) m_hmdPosY = 0.f;
    if (all || m_hmdMoveSub == 1) m_hmdPosZ = 0.f;
    if (all || m_hmdMoveSub == 2) {
        m_hmdLean = 0.f;
        SetFlip(0.f); m_rollAnchorLatched = false;
        // Retain the tracker snap's seated base. Only tracker master reset
        // clears it; zero recline on that base is sitting, not standing.
        m_snapProne = false;
    }
    if (all) m_hmdBend = 0.f; // matches the previous full HMD-move reset
    // Sub-mode selection itself is NOT changed.
}

void BatonVRProvider::ResetTrackerOffsets(bool all) {
    if (all) {
        // Full tracker reset also clears the retained hip-follow displacement,
        // and forgets a pose set aside by the snap.
        m_snapLayer.valid=false;
        m_hipHeadBias={};m_recalledHipHead={};m_hipPivotShift={};
        m_hipRecallPending=m_hipTogglePending=false;m_hipFollowLatched=false;
        // Full tracker reset (previous Y behaviour): every tracker, both knees
        // and the lie-down snap.
        for (int i=0;i<6;i++) for(int a=0;a<6;a++) m_fbtOff[i][a]=0.f;
        for(int leg=0;leg<2;++leg){m_kneeSwivel[leg]=0;m_kneeBend[leg]=-1;m_kneeFold[leg]={};m_kneeControl[leg]={};}
        m_hmdLean = 0.f;
        m_hmdBend = 0.f;
        m_leanFromSnap = false;
        m_snapChestWX = m_snapChestWZ = 0.f;
        m_snapFeetWX  = m_snapFeetWZ  = 0.f;
        m_snapHeadDown = 0.f;
        m_snapHeadWX = m_snapHeadWZ = 0.f;
        m_snapActive = false;
        m_snapProne = false;
        RestoreSnapLook();   // the look yaw folded into the lie-down's facing comes back
        SetFlip(0.f); m_rollAnchorLatched=false;
        return;
    }
    auto clearTracker = [&](int t) { for (int a=0;a<6;a++) m_fbtOff[t][a]=0.f; };
    // A foot owns its knee (knee is the foot's axis set 3).
    auto clearLeg = [&](int leg) {
        clearTracker(2+leg);            // 2 = left foot, 3 = right foot
        clearTracker(4+leg);            // 4 = left knee, 5 = right knee
        m_kneeSwivel[leg]=0; m_kneeBend[leg]=-1; m_kneeFold[leg]={}; m_kneeControl[leg]={};
    };
    if (m_fbtRightSel == 0) {
        clearTracker(0); // hips
        // The head displacement created by "HMD follows hip X/Z" belongs to
        // the hip, including any displacement retained after follow was
        // switched off. Captured facing (m_hipFollowLatched) is kept.
        m_hipHeadBias={}; m_recalledHipHead={}; m_hipRecallPending=false; m_hipPivotShift={};
    }
    else if (m_fbtRightSel == 1) clearTracker(1); // chest
    else {
        clearLeg(1);                           // right foot + knee
        // Left foot only in feet mode, and only while the left stick drives it.
        if (m_fbtLeftFoot) clearLeg(0);        // left foot + knee
    }
}

void BatonVRProvider::ResetHands() {
    // If a custom default pose has been saved from the UI, reset to THAT
    // instead of the hardcoded factory arm positions.
    if (m_hasCustomDefault) {
        m_left->SetArmState(m_defaultLeftArm);
        m_right->SetArmState(m_defaultRightArm);
    } else {
        m_left->ResetPose();
        m_right->ResetPose();
    }
    if (m_headpatActive) {
        m_rightAxisMode.store(m_savedRightAxisMode);
        m_globalMode.store(m_savedGlobalMode);
        m_rightStickMode.store(m_savedRightStickMode);
        m_headpatActive = false;
    }
}

// ── Developer debug log ───────────────────────────────────────────────────────
// Off by default (UI: Settings > Developer). When on, notable events are kept
// in a small ring buffer that the UI's console reads with GETLOG.
static const char* ActionName(int a) {
    static const char* k[] = { "None", "CycleLeftAxis", "CycleRightAxis", "ToggleLeftStick",
        "ToggleRightStick", "LeftStickTrackpad", "RightStickTrackpad", "ResetPose", "TogglePitch (HMD look)",
        "ToggleHeadpat", "TogglePositionLock", "LeftStickClick", "RightStickClick",
        "ToggleHmdPosition (HMD move)", "ToggleFullBody (tracker mode)", "TogglePoseMode", "CyclePose",
        "CyclePoseB", "SavePoseA", "SavePoseB", "DeletePose", "SnapLieDown", "CycleTracker",
        "ToggleBothFeet", "CameraCapture" };
    static_assert(sizeof(k) / sizeof(k[0]) == (size_t)BatonVRProvider::kActionCount, "action names");
    return (a >= 0 && a < (int)(sizeof(k) / sizeof(k[0]))) ? k[a] : "?";
}
void BatonVRProvider::DebugLog(const char* fmt, ...) {
    static_assert(kActionCount == (int)Act::COUNT, "update kActionCount / ActionName");
    if (!m_debug.load()) return;
    char msg[400];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof(msg), fmt, ap); va_end(ap);
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_logStart).count();
    char line[460]; snprintf(line, sizeof(line), "[%9.3f] %s", t, msg);
    std::lock_guard<std::mutex> lock(m_logMutex);
    m_log.emplace_back(++m_logSeq, line);
    while (m_log.size() > 300) m_log.pop_front();
}
std::string BatonVRProvider::GetLogJson(uint64_t after) {
    std::lock_guard<std::mutex> lock(m_logMutex);
    std::string out;
    uint64_t last = after < m_logSeq ? after : m_logSeq;
    int n = 0; bool first = true;
    for (const auto& e : m_log) {
        if (e.first <= after) continue;
        if (++n > 150) break;          // the rest comes on the next GETLOG
        last = e.first;
        if (!first) out += ',';
        first = false; out += '"';
        for (char c : e.second) {
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if ((unsigned char)c < 0x20) out += ' ';
            else out += c;
        }
        out += '"';
    }
    return "{\"seq\":" + std::to_string(last) + ",\"lines\":[" + out + "]}";
}

BatonVRProvider::RightOwner BatonVRProvider::RightStickOwner() const {
    // Look keeps its old priority over tracker mode; headpat wins only when it
    // was activated after every other active right-stick mode.
    uint64_t other = 0;
    if (m_hmdLookActive && m_lookSeq > other) other = m_lookSeq;
    if (m_fbtActive && m_fbtSeq > other) other = m_fbtSeq;
    if (m_headpatActive && m_headpatSeq > other) return RightOwner::Headpat;
    if (m_hmdLookActive) return RightOwner::Look;
    if (m_fbtActive) return RightOwner::Tracker;
    return m_headpatActive ? RightOwner::Headpat : RightOwner::None;
}

int BatonVRProvider::ExitStickTarget(int prev) const {
    switch (m_exitStickMode.load()) {
        case 1:  return static_cast<int>(GlobalMode::Position);
        case 2:  return prev;                                   // as before the mode
        default: return static_cast<int>(GlobalMode::Thumbstick);
    }
}

void BatonVRProvider::ExitRightStick(int prev) {
    // Leaving HMD look / tracker mode / trackpad lands the right stick in the
    // mode chosen in the UI (thumbstick by default). If headpat is still on it
    // keeps that stick mode, and its release restores its own saved modes.
    m_rightStickMode.store(ExitStickTarget(prev));
    if (m_dpadFreezeActive) { m_dpadFreezeActive = false; m_frozenRightX = m_frozenRightY = 0.f; }
}

void BatonVRProvider::EndHeadpat() {
    if (!m_headpatActive) return;
    m_right->SetArmState(m_savedRightArm);
    m_rightAxisMode.store(m_savedRightAxisMode);
    m_globalMode.store(m_savedGlobalMode);
    m_rightStickMode.store(m_savedRightStickMode);
    m_headpatActive = false;
    SyncHeadpatGesture();   // restore the gesture right away
}

void BatonVRProvider::SyncHeadpatGesture() {
    if (m_headpatActive && !m_headpatGestureOn) {
        m_headpatPrevGesture = m_right->GetLatchedGesture();
        m_right->SetLatchedGesture(kHeadpatGesture);
        m_headpatGestureOn = true;
        DebugLog("headpat on: right gesture Open (was %d)", m_headpatPrevGesture);
    } else if (!m_headpatActive && m_headpatGestureOn) {
        // Restore only if the hand still shows headpat's Open; a gesture the
        // user picked during headpat is kept.
        if (m_right->GetLatchedGesture() == kHeadpatGesture)
            m_right->SetLatchedGesture(m_headpatPrevGesture);
        m_headpatGestureOn = false;
        DebugLog("headpat off: right gesture %d", m_right->GetLatchedGesture());
    }
}

void BatonVRProvider::MasterReset(const std::function<void()>& vibrate) {
    if (m_poseModeActive) return; // pose mode has nothing to reset
    // Body stays: only the body reset (D-pad down long press) sets the body up again,
    // under the headset and facing where you look (and switching "body stays" on, and the
    // headset reconnecting). The master reset keeps the body's facing and place; in tracker
    // mode it clears the trackers and ends every pose.
    bool didAny = false;
    if (m_hmdLookActive)   { ResetHmdLookAxes(true);    didAny = true; }
    if (HmdMoveOwnsLeft()) { ResetHmdMoveAxes(true);    didAny = true; }
    if (m_fbtActive)       { ResetTrackerOffsets(true); didAny = true; }
    if (!didAny) ResetHands();
    vibrate(); vibrate(); // double buzz distinguishes it from a normal Y reset
}

// ── Pose save/recall helpers ──────────────────────────────────────────────────

// Poses persist under HKCU so they survive across sessions. Each slot is stored
// as a raw blob of its fields (all trivially-copyable: floats and ints).
static const wchar_t* kPoseRegPath = L"Software\\BatonVR\\Poses";

void BatonVRProvider::SavePoseSlotsToRegistry() {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    for (int b = 0; b < kNumPoseBanks; ++b)
      for (int i = 0; i < kNumPoseSlots; ++i) {
        wchar_t name[24];
        swprintf(name, 24, L"Bank%d_Slot%d", b, i);
        RegSetValueExW(key, name, 0, REG_BINARY,
                       reinterpret_cast<const BYTE*>(&m_poseSlots[b][i]),
                       sizeof(PoseSlot));
    }
    RegCloseKey(key);
}

void BatonVRProvider::LoadPoseSlotsFromRegistry() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return;
    for (int b = 0; b < kNumPoseBanks; ++b)
      for (int i = 0; i < kNumPoseSlots; ++i) {
        wchar_t name[24];
        swprintf(name, 24, L"Bank%d_Slot%d", b, i);
        PoseSlot tmp{};
        DWORD sz = sizeof(PoseSlot), type = 0;
        if (RegQueryValueExW(key, name, nullptr, &type,
                             reinterpret_cast<BYTE*>(&tmp), &sz) == ERROR_SUCCESS
            && type == REG_BINARY && (sz == sizeof(PoseSlot) || sz == offsetof(PoseSlot,bend) || sz == offsetof(PoseSlot,bendReference) || sz == offsetof(PoseSlot,reachOffset) || sz == offsetof(PoseSlot,kneeSwivel) || sz == offsetof(PoseSlot,kneeFold) || sz == offsetof(PoseSlot,hipFollowYaw) || sz == offsetof(PoseSlot,hipHeadDisplacement) || sz == offsetof(PoseSlot,shortLeanFlags) || sz == offsetof(PoseSlot,headpatPrevGesture) || sz == offsetof(PoseSlot,headpatStickMode) || sz == offsetof(PoseSlot,bodyTurn) || sz == offsetof(PoseSlot,facingYaw))) {
            m_poseSlots[b][i] = tmp;
        }
    }
    RegCloseKey(key);
}

void BatonVRProvider::SaveDefaultPoseToRegistry() {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    RegSetValueExW(key, L"DefaultLeftArm", 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(&m_defaultLeftArm), sizeof(ArmState));
    RegSetValueExW(key, L"DefaultRightArm", 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(&m_defaultRightArm), sizeof(ArmState));
    DWORD has = m_hasCustomDefault ? 1u : 0u;
    RegSetValueExW(key, L"HasDefaultPose", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&has), sizeof(has));
    RegCloseKey(key);
}

void BatonVRProvider::LoadDefaultPoseFromRegistry() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return;
    ArmState l{}, r{};
    DWORD sz = sizeof(ArmState), type = 0;
    bool okL = (RegQueryValueExW(key, L"DefaultLeftArm", nullptr, &type,
                                 reinterpret_cast<BYTE*>(&l), &sz) == ERROR_SUCCESS
                && type == REG_BINARY && sz == sizeof(ArmState));
    sz = sizeof(ArmState); type = 0;
    bool okR = (RegQueryValueExW(key, L"DefaultRightArm", nullptr, &type,
                                 reinterpret_cast<BYTE*>(&r), &sz) == ERROR_SUCCESS
                && type == REG_BINARY && sz == sizeof(ArmState));
    DWORD has = 0; sz = sizeof(has); type = 0;
    RegQueryValueExW(key, L"HasDefaultPose", nullptr, &type,
                     reinterpret_cast<BYTE*>(&has), &sz);
    if (okL && okR && has) {
        m_defaultLeftArm = l; m_defaultRightArm = r; m_hasCustomDefault = true;
    }
    RegCloseKey(key);
}

void BatonVRProvider::SaveCamPoseToRegistry() {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    RegSetValueExW(key, L"CamPoseLeftArm", 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(&m_camPoseLeftArm), sizeof(ArmState));
    RegSetValueExW(key, L"CamPoseRightArm", 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(&m_camPoseRightArm), sizeof(ArmState));
    DWORD vals[6] = { (DWORD)m_camPoseLeftGesture, (DWORD)m_camPoseRightGesture,
                      (DWORD)m_camPoseLeftStick,   (DWORD)m_camPoseRightStick,
                      (DWORD)m_camPoseLeftAxis,    (DWORD)m_camPoseRightAxis };
    RegSetValueExW(key, L"CamPoseModes", 0, REG_BINARY,
                   reinterpret_cast<const BYTE*>(vals), sizeof(vals));
    DWORD gm = (DWORD)m_camPoseGlobal;
    RegSetValueExW(key, L"CamPoseGlobal", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&gm), sizeof(gm));
    DWORD has = m_hasCamPose ? 1u : 0u;
    RegSetValueExW(key, L"HasCamPose", 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&has), sizeof(has));
    RegCloseKey(key);
}

void BatonVRProvider::LoadCamPoseFromRegistry() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPoseRegPath, 0, KEY_READ, &key)
        != ERROR_SUCCESS)
        return;
    ArmState l{}, r{};
    DWORD sz = sizeof(ArmState), type = 0;
    bool okL = (RegQueryValueExW(key, L"CamPoseLeftArm", nullptr, &type,
                                 reinterpret_cast<BYTE*>(&l), &sz) == ERROR_SUCCESS
                && type == REG_BINARY && sz == sizeof(ArmState));
    sz = sizeof(ArmState); type = 0;
    bool okR = (RegQueryValueExW(key, L"CamPoseRightArm", nullptr, &type,
                                 reinterpret_cast<BYTE*>(&r), &sz) == ERROR_SUCCESS
                && type == REG_BINARY && sz == sizeof(ArmState));
    DWORD vals[6] = {}; sz = sizeof(vals); type = 0;
    bool okM = (RegQueryValueExW(key, L"CamPoseModes", nullptr, &type,
                                 reinterpret_cast<BYTE*>(vals), &sz) == ERROR_SUCCESS
                && type == REG_BINARY && sz == sizeof(vals));
    DWORD gm = 0; sz = sizeof(gm); type = 0;
    RegQueryValueExW(key, L"CamPoseGlobal", nullptr, &type,
                     reinterpret_cast<BYTE*>(&gm), &sz);
    DWORD has = 0; sz = sizeof(has); type = 0;
    RegQueryValueExW(key, L"HasCamPose", nullptr, &type,
                     reinterpret_cast<BYTE*>(&has), &sz);
    if (okL && okR && okM && has) {
        m_camPoseLeftArm = l; m_camPoseRightArm = r;
        m_camPoseLeftGesture = (int)vals[0]; m_camPoseRightGesture = (int)vals[1];
        m_camPoseLeftStick   = (int)vals[2]; m_camPoseRightStick   = (int)vals[3];
        m_camPoseLeftAxis    = (int)vals[4]; m_camPoseRightAxis    = (int)vals[5];
        m_camPoseGlobal      = (int)gm;
        m_hasCamPose = true;
    }
    RegCloseKey(key);
}

int BatonVRProvider::SavePoseFirstEmpty(int bank) {
    if (bank < 0 || bank >= kNumPoseBanks) return -1;
    // Find the first empty slot; if all are full, replace slot 0.
    int target = 0;
    for (int i = 0; i < kNumPoseSlots; ++i) {
        if (!m_poseSlots[bank][i].used) { target = i; break; }
        if (i == kNumPoseSlots - 1) target = 0; // all full -> replace first
    }
    CapturePose(bank, target);
    SavePoseSlotsToRegistry();
    return target;
}

void BatonVRProvider::CapturePose(int bank, int idx) {
    if (bank < 0 || bank >= kNumPoseBanks) return;
    if (idx < 0 || idx >= kNumPoseSlots) return;
    PoseSlot& s = m_poseSlots[bank][idx];
    for (int t = 0; t < 6; ++t)
        for (int a = 0; a < 6; ++a) s.off[t][a] = m_fbtOff[t][a];
    s.axisSetR       = m_fbtAxisSetR;
    s.axisSetL       = m_fbtAxisSetL;
    s.rightSel       = m_fbtRightSel;
    s.leftStickMode  = m_leftStickMode.load();
    s.rightStickMode = m_rightStickMode.load();
    s.globalMode     = m_globalMode.load();
    s.leftAxisMode   = m_leftAxisMode.load();
    s.rightAxisMode  = m_rightAxisMode.load();
    s.leftArm        = m_left->GetArmState();
    // Latched hand gestures (fist / open / finger-gun / peace) are part of the
    // pose too, so recalling a pose brings back the hand shape, not just the
    // arm position.
    s.leftGesture    = m_left->GetLatchedGesture();
    s.rightGesture   = m_right->GetLatchedGesture();
    // Reset the headpat extras: this slot may be overwriting an older save.
    s.headpatPrevGesture = 0; s.headpatFlags = 0; s.headpatStickMode = 0; s.headpatAxisMode = 0;
    if (m_headpatActive) {
        // Store what is UNDER headpat (like the arm below): the right stick /
        // axis modes headpat replaced and the gesture it will restore.
        s.rightStickMode = m_savedRightStickMode;
        s.rightAxisMode  = m_savedRightAxisMode;
        // rightGesture keeps the VISIBLE gesture (the one picked during
        // headpat); the one headpat restores on release is stored beside it.
        if (m_headpatGestureOn) { s.headpatPrevGesture = m_headpatPrevGesture; s.headpatFlags |= 1; }
        // And the stick / axis mode headpat is in right now (B may have
        // switched it to thumbstick or trackpad), so recall comes back the same.
        s.headpatStickMode = m_rightStickMode.load();
        s.headpatAxisMode  = m_rightAxisMode.load();
        s.headpatFlags |= 2;
    }
    // Headpat state. If headpat is ON, the live right arm IS the headpat pose and
    // m_savedRightArm holds the underlying arm -- store them separately so recall
    // can restore headpat AND let you toggle it back to the underlying pose.
    s.headpatOn = m_headpatActive;
    if (m_headpatActive) {
        s.rightArm   = m_savedRightArm;        // underlying (pre-headpat) arm
        s.headpatArm = m_right->GetArmState();  // the headpat hand pose
    } else {
        s.rightArm   = m_right->GetArmState();
        s.headpatArm = ArmState{};
    }
    // HMD state so recall restores a lie-down / reclined view exactly.
    s.hmdPosX = m_hmdPosX; s.hmdPosY = m_hmdPosY; s.hmdPosZ = m_hmdPosZ;
    s.hipFollowYaw=m_hipFollowYaw;
    s.hipFollowFlags=(m_hipHeadXZFollow?1ull:0ull)|(m_hipFollowLatched?2ull:0ull)|4ull;
    s.hipHeadDisplacement=m_hipRecallPending?m_recalledHipHead:m_hipHeadBias+
        (m_hipHeadXZFollow?HipHeadTurned(m_lastBodyYaw,m_bodyTurn,
            {m_fbtOff[0][0],0,m_fbtOff[0][2]},!m_trackersDisconnected):rig::Vec{});
    s.shortLeanFlags=m_activeShortArcs?1ull:0ull;
    s.hmdLean = m_hmdLean;
    s.hmdYaw  = m_hmdYawOffset; s.hmdPitch = m_hmdPitchOffset;
    s.bodyTurn=m_bodyTurn;s.bodyTurnFlags=1;
    s.facingYaw=m_lastBodyYaw;s.facingFlags=1;
    s.bend=m_hmdBend;s.flip=m_leanFlip;s.anchorYaw=m_leanAnchorYaw;s.snapYaw=m_snapYaw;
    s.reachOffset=m_reachOffset;s.reachRotation=m_reachRotation;
    s.reachSessionActive=m_reachSessionActive;
    s.reachStartLookYaw=m_reachStartLookYaw;s.reachStartLookPitch=m_reachStartLookPitch;
    for(int leg=0;leg<2;++leg){s.kneeSwivel[leg]=m_kneeSwivel[leg];s.kneeBend[leg]=m_kneeBend[leg];s.kneeFold[leg]=m_kneeFold[leg];}
    s.bendReference=m_bendReference;s.bendReferenceValid=m_bendReferenceValid;
    s.rollAnchorLatched=m_rollAnchorLatched;
    s.bendAnchorYaw=m_bendAnchorYaw;
    s.snapActive=m_snapActive;s.snapHeadReference=m_snapHeadReference;
    s.used           = true;
}

void BatonVRProvider::ApplyPose(int bank, int idx) {
    if (bank < 0 || bank >= kNumPoseBanks) return;
    if (idx < 0 || idx >= kNumPoseSlots) return;
    const PoseSlot& s = m_poseSlots[bank][idx];
    if (!s.used) return;
    // A recalled recline, bend, side turn, lie-down, short lean or hip follow faces where the body
    // faces now (body stays on: its kept facing; off: the head, with the recalled look),
    // never the direction it was saved in. The whole pose is turned as one about the
    // vertical: its facing, hip follow, hip-head displacement and the short lean's
    // path (its reference frame, reach offset and reach rotation), so it keeps its
    // amount and shape and only its direction changes.
    float turnToNow=0.f;
    {
        const bool slotPosed=s.snapActive || s.rollAnchorLatched
            || std::fabs(s.hmdLean)>1e-4 || std::fabs(s.flip)>1e-4;
        const bool slotLean=std::fabs(s.bend)>1e-4 || s.reachSessionActive
            || rig::vecLength(s.reachOffset)>1e-6 || std::fabs(s.reachRotation.w)<1-1e-9;
        const bool slotHip=(s.hipFollowFlags&2)!=0;
        const bool slotFacing=(s.facingFlags&1)!=0;
        if(slotPosed || slotLean || slotHip || slotFacing) {
            const double now=(BodyStays() && m_bodyYawValid) ? m_bodyYaw
                : rig::followingYaw(m_hmdYaw.load(),rig::wrapLookYaw(s.hmdYaw));
            const double saved=s.snapActive?s.snapYaw : slotPosed?s.anchorYaw
                : slotLean?s.bendAnchorYaw : slotHip?s.hipFollowYaw : s.facingYaw;
            turnToNow=(float)rig::wrapLookYaw(now-saved);
        }
    }
    // Snap trackers.
    for (int t = 0; t < 6; ++t)
        for (int a = 0; a < 6; ++a) m_fbtOff[t][a] = s.off[t][a];
    // Restore axis-set selections and stick modes.
    m_fbtAxisSetR = s.axisSetR>3?3:s.axisSetR;
    m_fbtAxisSetL = s.axisSetL>3?3:s.axisSetL;
    m_fbtRightSel = s.rightSel;
    m_leftStickMode.store(s.leftStickMode);
    m_rightStickMode.store(s.rightStickMode);
    m_globalMode.store(s.globalMode);
    m_leftAxisMode.store(s.leftAxisMode);
    m_rightAxisMode.store(s.rightAxisMode);
    // Snap the left arm always. The right arm depends on the saved headpat
    // state so that recalling a headpat pose restores headpat correctly.
    m_left->SetArmState(s.leftArm);
    m_left->SetLatchedGesture(s.leftGesture);
    m_right->SetLatchedGesture(s.rightGesture);
    if (s.headpatOn) {
        // Restore headpat: hand goes to the saved headpat pose, headpat is marked
        // active, and the underlying arm is stored so pressing pat again toggles
        // off and snaps back to that underlying pose (as expected).
        m_savedRightArm       = s.rightArm;
        m_savedRightAxisMode  = s.rightAxisMode;
        m_savedGlobalMode     = s.globalMode;
        m_savedRightStickMode = s.rightStickMode;
        m_right->SetArmState(s.headpatArm);
        if (s.headpatFlags & 2) {
            // Headpat's own stick / axis mode as saved (e.g. thumbstick).
            m_rightAxisMode.store(s.headpatAxisMode);
            m_rightStickMode.store(s.headpatStickMode);
        } else {
            m_rightAxisMode.store(static_cast<int>(DriveMode::YX));
            m_rightStickMode.store(static_cast<int>(GlobalMode::Position));
        }
        m_headpatActive = true;
        m_headpatSeq = ++m_modeSeq;   // recalled headpat owns the right stick
        if (s.headpatFlags & 1) {
            // The saved visible gesture comes back as it was; releasing
            // headpat later returns to the gesture that was under it.
            m_headpatPrevGesture = s.headpatPrevGesture;
            m_right->SetLatchedGesture(s.rightGesture);
        } else {
            // Older slot: it stored only the gesture under headpat.
            m_headpatPrevGesture = s.rightGesture;
            m_right->SetLatchedGesture(kHeadpatGesture);
        }
        m_headpatGestureOn = true;
    } else {
        // No headpat: restore the plain arm, and make sure headpat is off.
        m_right->SetArmState(s.rightArm);
        m_headpatActive = false;
        m_headpatGestureOn = false;   // the pose's gesture stands as recalled
    }
    // A recalled pose defines the stick modes, so release any position-lock
    // freeze that would otherwise override the thumbstick.
    if (m_dpadFreezeActive) { m_dpadFreezeActive = false; m_frozenRightX = m_frozenRightY = 0.f; }
    // Restore HMD move / lean / look so a saved lie-down or reclined view comes
    // back exactly. These feed the hook + STATUS on the next frame.
    m_moveVelocity={};
    {   // HMD move's shift is in the room; turn it with the pose.
        const rig::Vec moved=rig::rotate(rig::yaw(turnToNow),rig::Vec{s.hmdPosX,0,s.hmdPosZ});
        m_hmdPosX=(float)moved.x; m_hmdPosY=s.hmdPosY; m_hmdPosZ=(float)moved.z;
    }
    // Restore position and captured facing, without changing the live switch.
    m_hipFollowLatched=(s.hipFollowFlags&2)!=0;
    m_hipFollowYaw=s.hipFollowYaw+turnToNow;m_hipTogglePending=false;
    m_recalledHipHead=rig::rotate(rig::yaw(turnToNow),s.hipHeadDisplacement);
    if(!(s.hipFollowFlags&4)) {
        const double savedYaw=s.snapActive?s.snapYaw+turnToNow:
            (s.rollAnchorLatched || std::fabs(s.hmdLean)>1e-4 || std::fabs(s.flip)>1e-4)?s.anchorYaw+turnToNow:
            std::fabs(s.bend)>1e-4?s.bendAnchorYaw+turnToNow:
            m_hipFollowLatched?m_hipFollowYaw:FollowingYaw();
        m_recalledHipHead=(s.hipFollowFlags&1)?HipHeadDisplacement(savedYaw,s.hmdLean,s.flip,
            {s.off[0][0],0,s.off[0][2]},!m_trackersDisconnected):rig::Vec{};
    }
    m_hipRecallPending=true;m_hipPivotShift={};
    m_activeShortArcs=(s.shortLeanFlags&1)!=0;
    m_hmdLean = s.hmdLean;
    m_hmdYawOffset = (float)rig::wrapLookYaw(s.hmdYaw); m_hmdPitchOffset = s.hmdPitch;
    m_headTurn.look = m_hmdYawOffset; m_rebaseHeadTurn = true; m_snapLookYaw = 0;
    m_hmdBend=s.bend;m_leanAnchorYaw=s.anchorYaw+turnToNow;m_snapYaw=s.snapYaw+turnToNow;m_reclineBlendActive=false;
    SetFlip(s.flip); // older slots: the turn their lean and flip describe
    if(s.bodyTurnFlags&1) m_bodyTurn=s.bodyTurn;
    const rig::Quat turnQ=rig::yaw(turnToNow);
    m_reachOffset=rig::rotate(turnQ,s.reachOffset);
    m_reachRotation=rig::normalized(rig::mul(rig::mul(turnQ,s.reachRotation),rig::inverse(turnQ)));
    m_reachSessionActive=s.reachSessionActive;
    m_reachStartLookYaw=s.reachStartLookYaw;m_reachStartLookPitch=s.reachStartLookPitch;
    for(int leg=0;leg<2;++leg){m_kneeSwivel[leg]=s.kneeSwivel[leg];m_kneeBend[leg]=s.kneeBend[leg];m_kneeFold[leg]=s.kneeFold[leg];m_kneeControl[leg]={};}
    m_reachRearmed=m_commitReach=false;
    m_bendReference=rig::normalized(rig::mul(turnQ,s.bendReference));m_bendReferenceValid=s.bendReferenceValid;
    m_captureBendReference=false;m_rollAnchorLatched=s.rollAnchorLatched;
    m_bendAnchorYaw=s.bendAnchorYaw+turnToNow;
    m_snapActive=s.snapActive;m_snapHeadReference=s.snapHeadReference;
    // A recalled lie-down: the body takes its facing (above), and the view is the real
    // head carried by the body's recline and turn, exactly as in a recline without the
    // lie-down (head rotation = yaw * turn * recline * inverse(yaw) * headset). It does not
    // depend on where you look when you recall it, so recalling again changes nothing.
    // (The saved reference belonged to the headset as it was then.)
    if(m_snapActive) m_snapHeadReference=rig::yaw(m_snapYaw);
    m_snapLayer.valid=false; // the recalled pose replaces whatever the snap set aside
    // Continue the cycle from the recalled pose: lying face down -> stand next,
    // lying on the back -> turn over next, sitting -> lie down next.
    m_snapStep=!m_snapActive?0 : rig::faceDown(m_leanFlip)?3 : m_hmdLean>0.5f?2 : 1;
    m_snapProne=rig::faceDown(m_leanFlip);m_leanFromSnap=m_snapActive;
}

// ── VRChat OSC camera control ──────────────────────────────────────────────
// Minimal, self-contained OSC 1.0 encoder/decoder -- no external OSC library.
// Strings are null-terminated then padded with extra nulls to a 4-byte
// boundary; floats/ints are 4-byte big-endian; bools use the OSC 1.0 'T'/'F'
// type tags, which carry NO argument bytes at all (the type tag IS the value,
// same convention VRChat itself documents for /input/* addresses).
static void OscPad4(std::vector<uint8_t>& b) { while (b.size() & 3) b.push_back(0); }
static void OscWriteStr(std::vector<uint8_t>& b, const char* s) {
    for (const char* p = s; *p; ++p) b.push_back((uint8_t)*p);
    b.push_back(0);
    OscPad4(b);
}
static void OscWriteF32(std::vector<uint8_t>& b, float v) {
    uint32_t u; memcpy(&u, &v, 4);
    b.push_back((uint8_t)(u >> 24)); b.push_back((uint8_t)(u >> 16));
    b.push_back((uint8_t)(u >> 8));  b.push_back((uint8_t)u);
}
static void OscWriteI32(std::vector<uint8_t>& b, int32_t v) {
    uint32_t u = (uint32_t)v;
    b.push_back((uint8_t)(u >> 24)); b.push_back((uint8_t)(u >> 16));
    b.push_back((uint8_t)(u >> 8));  b.push_back((uint8_t)u);
}

void BatonVRProvider::OscInit() {
    if (m_oscInitDone) return;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    m_oscInitDone = true;

    m_oscSendSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    // Send-only. We take no data back from VRChat at all -- the camera feature
    // only needs to push commands out, so there is no receive socket.
}

void BatonVRProvider::OscShutdown() {
    if (m_oscSendSock != INVALID_SOCKET) { closesocket(m_oscSendSock); m_oscSendSock = INVALID_SOCKET; }
    if (m_oscInitDone) { WSACleanup(); m_oscInitDone = false; }
}

void BatonVRProvider::OscSendBool(const char* addr, bool v) {
    if (m_oscSendSock == INVALID_SOCKET) return;
    std::vector<uint8_t> buf;
    OscWriteStr(buf, addr);
    OscWriteStr(buf, v ? ",T" : ",F"); // no data bytes for T/F
    sockaddr_in dst{}; dst.sin_family = AF_INET; dst.sin_port = htons(9000);
    dst.sin_addr.s_addr = inet_addr("127.0.0.1");
    sendto(m_oscSendSock, (const char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&dst, sizeof(dst));
}

void BatonVRProvider::OscSendInt(const char* addr, int v) {
    if (m_oscSendSock == INVALID_SOCKET) return;
    std::vector<uint8_t> buf;
    OscWriteStr(buf, addr);
    OscWriteStr(buf, ",i");
    OscWriteI32(buf, v);
    sockaddr_in dst{}; dst.sin_family = AF_INET; dst.sin_port = htons(9000);
    dst.sin_addr.s_addr = inet_addr("127.0.0.1");
    sendto(m_oscSendSock, (const char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&dst, sizeof(dst));
}

void BatonVRProvider::OscSendString(const char* addr, const char* s) {
    if (m_oscSendSock == INVALID_SOCKET) return;
    std::vector<uint8_t> buf;
    OscWriteStr(buf, addr);
    OscWriteStr(buf, ",s");
    OscWriteStr(buf, s); // string arg: null-terminated, padded to 4 bytes
    sockaddr_in dst{}; dst.sin_family = AF_INET; dst.sin_port = htons(9000);
    dst.sin_addr.s_addr = inet_addr("127.0.0.1");
    sendto(m_oscSendSock, (const char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&dst, sizeof(dst));
}

void BatonVRProvider::OscSendFloats(const char* addr, const float* vals, int count) {
    if (m_oscSendSock == INVALID_SOCKET) return;
    std::vector<uint8_t> buf;
    OscWriteStr(buf, addr);
    std::string tags = ",";
    for (int i = 0; i < count; ++i) tags += "f";
    OscWriteStr(buf, tags.c_str());
    for (int i = 0; i < count; ++i) OscWriteF32(buf, vals[i]);
    sockaddr_in dst{}; dst.sin_family = AF_INET; dst.sin_port = htons(9000);
    dst.sin_addr.s_addr = inet_addr("127.0.0.1");
    sendto(m_oscSendSock, (const char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&dst, sizeof(dst));
}

void BatonVRProvider::FireCameraOpen() {
    // Apply the saved camera pose FIRST so the hands are already holding the
    // camera the way you want, then run the camera commands as timed steps:
    // Flying off -> Flying on -> reposition the lens. The camera itself must
    // already exist (opened from the action menu) -- OSC cannot reliably spawn
    // one, so this does not try to.
    ApplyCamPose();
    m_camSeqStep = 1;
    m_camSeqNext = std::chrono::steady_clock::now();
}

void BatonVRProvider::FireCameraCapture() {
    OscSendBool("/usercamera/Capture", true);
}

void BatonVRProvider::CameraSeqStep() {
    if (m_camSeqStep == 0) return;
    if (std::chrono::steady_clock::now() < m_camSeqNext) return;
    auto schedule = [&](int nextStep) {
        m_camSeqStep = nextStep;
        m_camSeqNext = std::chrono::steady_clock::now()
                     + std::chrono::milliseconds((int)(kCamStepSec * 1000));
    };
    switch (m_camSeqStep) {
        case 1: // undock the lens. We deliberately do NOT write /usercamera/Pose:
                // VRChat does not expose a reliable avatar world position, so any
                // computed placement was guesswork. Flying alone is the useful part.
            OscSendBool("/usercamera/Flying", true);
            m_camSeqStep = 0;
            break;
        default:
            m_camSeqStep = 0;
            break;
    }
}

void BatonVRProvider::CameraGestureCheck(const XINPUT_GAMEPAD& g) {
    bool lt = g.bLeftTrigger  > 216; // same ~0.85 threshold the binding engine uses
    bool rt = g.bRightTrigger > 216;

    // BOTH triggers DOUBLE-pressed together: applies the saved camera pose and
    // then runs the camera commands, as one gesture. (Capture lives on D-pad
    // Down double-click, so the triggers do exactly one thing here.)
    bool comboDown = lt && rt;
    if (comboDown && !m_camComboWasDown) {
        auto now = std::chrono::steady_clock::now();
        if (m_camComboArmed) {
            int msSince = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                now - m_camComboLastPress).count();
            if (msSince < kDoublePressMs) {
                FireCameraOpen();
                m_camComboArmed = false;
            } else {
                m_camComboLastPress = now; // too slow -- this press starts fresh
            }
        } else {
            m_camComboArmed = true;
            m_camComboLastPress = now;
        }
    }
    m_camComboWasDown = comboDown;
}

void BatonVRProvider::ApplyCamPose() {
    if (!m_hasCamPose) return;
    m_left->SetArmState(m_camPoseLeftArm);
    m_right->SetArmState(m_camPoseRightArm);
    m_left->SetLatchedGesture(m_camPoseLeftGesture);
    m_right->SetLatchedGesture(m_camPoseRightGesture);
    m_leftStickMode.store(m_camPoseLeftStick);
    m_rightStickMode.store(m_camPoseRightStick);
    m_leftAxisMode.store(m_camPoseLeftAxis);
    m_rightAxisMode.store(m_camPoseRightAxis);
    m_globalMode.store(m_camPoseGlobal);
}

// ── Named pipe command handler ────────────────────────────────────────────────

void BatonVRProvider::HandleCommand(const std::string& cmd, HANDLE pipe) {
    std::string resp;
    // Developer log: every UI command except the frequent polling ones.
    if (cmd != "STATUS" && cmd.rfind("GETLOG", 0) != 0 && cmd.rfind("HMDPOS", 0) != 0 &&
        cmd != "LOOKDIAG" && cmd != "FITTEDSTATUS")
        DebugLog("ui: %s", cmd.c_str());

    if (cmd == "LOOKDIAG") {
        LookDiagnostic d;
        { std::lock_guard<std::mutex> lock(s_rigMutex); d=s_lookDiagnostic; }
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << std::setprecision(17);
        const auto quat=[&](const auto& q){ss << '[' << q.w << ',' << q.x << ',' << q.y << ',' << q.z << ']';};
        const auto vec=[&](const double* v){ss << '[' << v[0] << ',' << v[1] << ',' << v[2] << ']';};
        const auto point=[&](rig::Vec v){ss << '[' << v.x << ',' << v.y << ',' << v.z << ']';};
        const auto pose=[&](const vr::DriverPose_t& v){
            ss << "{\"worldRotation\":";quat(v.qWorldFromDriverRotation);
            ss << ",\"worldTranslation\":";vec(v.vecWorldFromDriverTranslation);
            ss << ",\"headCalibration\":";quat(v.qDriverFromHeadRotation);
            ss << ",\"headTranslation\":";vec(v.vecDriverFromHeadTranslation);
            ss << ",\"rotation\":";quat(v.qRotation);
            ss << ",\"position\":";vec(v.vecPosition);
            ss << ",\"velocity\":";vec(v.vecVelocity);
            ss << ",\"acceleration\":";vec(v.vecAcceleration);
            ss << ",\"angularVelocity\":";vec(v.vecAngularVelocity);
            ss << ",\"angularAcceleration\":";vec(v.vecAngularAcceleration);
            ss << ",\"timeOffset\":" << v.poseTimeOffset << '}';
        };
        ss << "{\"build\":\"look-pitch-diagnostic-1\",\"route\":\"HMD-hook\",\"sequence\":" << d.sequence;
        ss << ",\"heightHeld\":" << (d.command.holdHeight?"true":"false");
        ss << ",\"referenceHeadY\":" << d.command.referenceHeadY;
        ss << ",\"input\":";pose(d.input);
        ss << ",\"output\":";pose(d.output);
        ss << ",\"baseRotation\":";quat(d.command.headRotation);
        ss << ",\"lookRotation\":";quat(d.command.lookRotation);
        ss << ",\"baseAnchor\":";point(d.command.trackingAnchor);
        ss << ",\"lookAnchor\":";point(d.command.lookAnchor);
        ss << ",\"offset\":";point(d.command.headOffset);
        ss << '}';
        resp=ss.str();
    }
    else if (cmd == "TOUCHPADTRACK 0" || cmd == "TOUCHPADTRACK 1") {
        m_touchpadAsTrackpad.store(cmd == "TOUCHPADTRACK 1");
        resp = "OK";
    }
    else if (cmd == "SHORTARCS 0" || cmd == "SHORTARCS 1") {
        m_requestedShortArcs.store(cmd=="SHORTARCS 1");
        resp="OK";
    }
    else if (cmd == "STATUS") {
        bool xboxOk=m_captureConnected.load();
        bool s0=false,s1=false,s2=false,s3=false; // XInput slots are no longer used
        std::ostringstream ss;
        rig::StandingCalibration calibration;
        {std::lock_guard<std::mutex> lock(s_rigMutex);calibration=m_standingCalibration;}
        ss << "{\"driverSession\":\"" << m_driverSession << "\",\"floorCalibrated\":" << (calibration.active?"true":"false")
           << ",\"floorShiftY\":" << calibration.shiftY
           << ",\"paused\":"        << (m_paused.load()             ? "true" : "false")
           << ",\"running\":"       << (m_running.load()            ? "true" : "false")
           << ",\"globalMode\":"    <<  m_globalMode.load()
           << ",\"leftAxis\":"      <<  m_leftAxisMode.load()
           << ",\"rightAxis\":"     <<  m_rightAxisMode.load()
           << ",\"xbox\":"          << (xboxOk                      ? "true" : "false")
           << ",\"touchpad\":"      << (m_touchpadPad.load()        ? "true" : "false")
           << ",\"touchpadTrack\":" << (m_touchpadAsTrackpad.load() ? "true" : "false")
           << ",\"leftOverride\":"  << (m_leftStickMode.load() >= 0  ? "true" : "false")
           << ",\"rightOverride\":" << (m_rightStickMode.load() >= 0 ? "true" : "false")
           << ",\"thumbFreeze\":"   << (m_dpadFreezeActive ? "true" : "false")
           << ",\"hapticCount\":"   <<  m_hapticEventsReceived.load()
           << ",\"totalEvents\":"   <<  m_totalEventsReceived.load()
           << ",\"leftIndex\":"     <<  m_left->GetObjectId()
           << ",\"rightIndex\":"    <<  m_right->GetObjectId()
           << ",\"xInputIndex\":"   <<  m_xInputIndex.load()
           << ",\"slot0\":"         << (s0 ? "true" : "false")
           << ",\"slot1\":"         << (s1 ? "true" : "false")
           << ",\"slot2\":"         << (s2 ? "true" : "false")
           << ",\"slot3\":"         << (s3 ? "true" : "false")
           // DIAGNOSTIC: chest (index 1) and hip (index 0) offsets so we can see
           // live which slot each axis set actually writes.
           << ",\"chestX\":"        <<  m_fbtOff[1][0]
           << ",\"chestY\":"        <<  m_fbtOff[1][1]
           << ",\"chestZ\":"        <<  m_fbtOff[1][2]
           << ",\"chestPitch\":"    <<  m_fbtOff[1][4]
           << ",\"chestRoll\":"     <<  m_fbtOff[1][5]
           << ",\"hipHeadXZFollow\":" << (m_hipHeadXZFollow ? "true" : "false")
           << ",\"hipX\":"          <<  m_fbtOff[0][0]
           << ",\"hipY\":"          <<  m_fbtOff[0][1]
           << ",\"hipZ\":"          <<  m_fbtOff[0][2]
           << ",\"fbtSel\":"        <<  m_fbtRightSel
           << ",\"fbtAxisR\":"      <<  m_fbtAxisSetR
           << ",\"hmdX\":"          <<  m_hmdX.load()
           << ",\"hmdY\":"          <<  m_hmdY.load()
           << ",\"hmdZ\":"          <<  m_hmdZ.load()
           << ",\"hmdConnected\":"  << (m_hmdConnected.load()       ? "true" : "false")
           << ",\"hmdTracked\":"    << (m_diagHeadTracked.load()    ? "true" : "false")
           << ",\"viewPitch\":"     <<  m_hmdPitchOffset
           << ",\"viewYaw\":"       <<  rig::wrapLookYaw(m_hmdYawOffset)
           << ",\"hmdPosX\":"       << (m_hmdPosX + s_leanX.load() + s_bodyFollowX.load())
           << ",\"hmdPosY\":"       << (m_hmdPosY + s_leanY.load() + s_bodyFollowY.load())
           << ",\"hmdPosZ\":"       << (m_hmdPosZ + s_leanZ.load() + s_bodyFollowZ.load())
           << ",\"leanVal\":"       <<  m_hmdLean
           << ",\"leanSub\":"       <<  m_hmdMoveSub
           << ",\"bodyStays\":"    << (m_bodyStayConfig.load()>=1000?"true":"false")
           << ",\"headTurnLimit\":" << (m_bodyStayConfig.load()%1000)
           << ",\"headTurn\":"     << m_diagHeadTurn.load()
           << ",\"hmdMoveActive\":" << (m_hmdPositionActive ? "true" : "false")
           << ",\"hmdMoveOwnsLeft\":" << (HmdMoveOwnsLeft() ? "true" : "false")
           << ",\"hmdLookActive\":" << (m_hmdLookActive ? "true" : "false")
           << ",\"hmdLookSub\":"    << m_hmdLookSub
           << ",\"bendVal\":"       << m_hmdBend
           << ",\"leanY\":"         <<  s_leanY.load()
           << ",\"leanZ\":"         <<  s_leanZ.load()
           << ",\"hookCalls\":"     <<  s_hookHmdCalls.load()
           << ",\"poseX\":"         <<  s_lastPoseX.load()
           << ",\"poseY\":"         <<  s_lastPoseY.load()
           << ",\"poseResult\":"    <<  s_lastResult.load()
           << ",\"vibScale\":"      <<  m_vibScale.load()
           << ",\"fingersL\":"      << (m_left->FingersOk()  ? "true" : "false")
           << ",\"fingersR\":"      << (m_right->FingersOk() ? "true" : "false")
           << ",\"skelLeft\":"      << (m_left->HasSkeleton()  ? "true" : "false")
           << ",\"skelRight\":"     << (m_right->HasSkeleton() ? "true" : "false")
           << ",\"hapticL\":"       << (m_left->HapticOk()  ? "true" : "false")
           << ",\"hapticR\":"       << (m_right->HapticOk() ? "true" : "false");
        // Live mode state for the dashboard.
        {
            int used[kNumPoseBanks] = {0, 0};
            for (int bk = 0; bk < kNumPoseBanks; ++bk)
                for (int i = 0; i < kNumPoseSlots; ++i) if (m_poseSlots[bk][i].used) used[bk] |= 1 << i;
            ss << ",\"headpatActive\":" << (m_headpatActive ? "true" : "false")
               << ",\"rightOwner\":"    << (int)RightStickOwner()   // 0 none, 1 headpat, 2 tracker, 3 look
               << ",\"fbtActive\":"     << (m_fbtActive ? "true" : "false")
               << ",\"fbtAxisL\":"      << m_fbtAxisSetL
               << ",\"fbtLeftFoot\":"   << (m_fbtLeftFoot ? "true" : "false")
               << ",\"trackersOff\":"   << (m_trackersDisconnected ? "true" : "false")
               << ",\"poseMode\":"      << (m_poseModeActive ? "true" : "false")
               << ",\"poseA\":"         << m_poseCurrent[0]
               << ",\"poseB\":"         << m_poseCurrent[1]
               << ",\"poseUsedA\":"     << used[0]
               << ",\"poseUsedB\":"     << used[1]
               << ",\"gestureL\":"      << m_left->GetLatchedGesture()
               << ",\"gestureR\":"      << m_right->GetLatchedGesture()
               << ",\"leftStick\":"     << m_leftStickMode.load()
               << ",\"rightStick\":"    << m_rightStickMode.load()
               << ",\"snapStep\":"      << (m_snapActive ? m_snapStep : 0)
               << ",\"snapProne\":"     << (m_snapProne ? "true" : "false")
               << ",\"exitStick\":"     << m_exitStickMode.load()
               << ",\"modeExcl\":"      << (m_modeExclusive.load() ? "true" : "false");
        }
        // Live arm state for both controllers -- useful for tuning poses
        auto la = m_left->GetArmState();
        auto ra = m_right->GetArmState();
        ss << ",\"lAz\":"     << la.azimuth   << ",\"lEl\":"     << la.elevation
           << ",\"lReach\":"  << la.reach     << ",\"lYaw\":"    << la.yaw
           << ",\"lPitch\":"  << la.pitch     << ",\"lRoll\":"   << la.roll
           << ",\"rAz\":"     << ra.azimuth   << ",\"rEl\":"     << ra.elevation
           << ",\"rReach\":"  << ra.reach     << ",\"rYaw\":"    << ra.yaw
           << ",\"rPitch\":"  << ra.pitch     << ",\"rRoll\":"   << ra.roll
           << "}";
        resp = ss.str();
    }
    else if (cmd == "PAUSE")  { m_paused.store(true);  resp = "OK"; }
    else if (cmd == "RESUME") { m_paused.store(false); resp = "OK"; }
    else if (cmd == "STOP")   { m_running.store(false); resp = "OK"; }
    else if (cmd == "START")  { m_running.store(true);  resp = "OK"; }
    else if (cmd == "RESET")  { m_left->ResetPose(); m_right->ResetPose(); resp = "OK"; }
    else if (cmd == "SETCAMPOSE") {
        // Capture the CURRENT hand/controller setup as the pose applied
        // automatically whenever the camera is opened.
        m_camPoseLeftArm      = m_left->GetArmState();
        m_camPoseRightArm     = m_headpatActive ? m_savedRightArm : m_right->GetArmState();
        m_camPoseLeftGesture  = m_left->GetLatchedGesture();
        m_camPoseRightGesture = (m_headpatActive && m_headpatGestureOn)
            ? m_headpatPrevGesture : m_right->GetLatchedGesture();
        m_camPoseLeftStick    = m_leftStickMode.load();
        m_camPoseRightStick   = m_rightStickMode.load();
        m_camPoseLeftAxis     = m_leftAxisMode.load();
        m_camPoseRightAxis    = m_rightAxisMode.load();
        m_camPoseGlobal       = m_globalMode.load();
        m_hasCamPose = true;
        SaveCamPoseToRegistry();
        resp = "OK";
    }
    else if (cmd == "CLEARCAMPOSE") {
        m_hasCamPose = false;
        SaveCamPoseToRegistry();
        resp = "OK";
    }
    else if (cmd == "SETDEFAULTPOSE") {
        // Capture the CURRENT arm positions as the new reset target. If headpat
        // is active its arm is a temporary overlay, so save the underlying arm
        // instead -- otherwise the headpat pose would become your default.
        m_defaultLeftArm  = m_left->GetArmState();
        m_defaultRightArm = m_headpatActive ? m_savedRightArm : m_right->GetArmState();
        m_hasCustomDefault = true;
        SaveDefaultPoseToRegistry();
        resp = "OK";
    }
    else if (cmd == "CLEARDEFAULTPOSE") {
        m_hasCustomDefault = false;
        SaveDefaultPoseToRegistry();
        resp = "OK";
    }
    else if (cmd.rfind("FINGERTRACK ", 0) == 0) {
        bool on = cmd.substr(12) == "1";
        m_left->SetFingerTracking(on); m_right->SetFingerTracking(on);
        resp = "OK";
    }
    else if (cmd.rfind("TRACKPADGEST ", 0) == 0) {
        bool on = cmd.substr(13) == "1";
        m_left->SetTrackpadGestures(on); m_right->SetTrackpadGestures(on);
        resp = "OK";
    }
    else if (cmd == "FITTEDHAND 0" || cmd == "FITTEDHAND 1" ||
             cmd == "FITTEDVRC 0" || cmd == "FITTEDVRC 1") {
        // The controller-fitted hand is always on (SteamVR view and VRChat).
        // Accepted for older UIs, but it can no longer be switched off.
        fitted::Enabled() = true; fitted::UseInVrc() = true;
        resp = "OK";
    }
    else if (cmd == "FITTEDSTATUS") {
        resp = fitted::Available() ? "LOADED" : "MISSING";
    }
    else if (cmd == "GESTSTICKY 0" || cmd == "GESTSTICKY 1") {
        bool on = cmd == "GESTSTICKY 1";
        m_left->SetStickyGestures(on); m_right->SetStickyGestures(on);
        resp = "OK";
    }
    else if (cmd == "GESTSTATIC 0" || cmd == "GESTSTATIC 1") {
        // Static gestures: inputs do not move the fingers while a gesture is on.
        bool on = cmd == "GESTSTATIC 1";
        m_left->SetStaticGestures(on); m_right->SetStaticGestures(on);
        resp = "OK";
    }
    else if (cmd.rfind("FINGERINPUTS ", 0) == 0) {
        // Bit masks of inputs that drive finger/thumb tracking (see
        // ControllerDevice::FingerInput): 1 trigger, 2 grip, 4 A, 8 B,
        // 16 system, 32 thumbstick, 64 trackpad.
        // "FINGERINPUTS <both>" or "FINGERINPUTS <left> <right>".
        char* end = nullptr;
        const char* p = cmd.c_str() + 13;
        long l = strtol(p, &end, 10);
        long r = l;
        bool ok = end && end != p;
        if (ok && *end == ' ') { const char* q = end + 1; r = strtol(q, &end, 10); ok = end && end != q; }
        if (ok && *end == 0 && l >= 0 && l <= ControllerDevice::FI_All && r >= 0 && r <= ControllerDevice::FI_All) {
            m_left->SetFingerInputMask((int)l); m_right->SetFingerInputMask((int)r);
            resp = "OK";
        } else resp = "ERR FINGERINPUTS expects 0..127 [0..127]";
    }
    else if (cmd == "DEBUG 0" || cmd == "DEBUG 1") {
        const bool on = cmd == "DEBUG 1";
        if (!on) DebugLog("debug logging off");
        m_debug.store(on);
        if (on) DebugLog("debug logging on (fitted hand: %s)", fitted::Available() ? "Valve poses loaded" : "built-in hand");
        resp = "OK";
    }
    else if (cmd.rfind("GETLOG", 0) == 0) {
        unsigned long long after = 0;
        if (cmd.size() > 7) after = strtoull(cmd.c_str() + 7, nullptr, 10);
        resp = GetLogJson(after);
    }
    else if (cmd.rfind("RESTCURL ", 0) == 0) {
        std::istringstream v(cmd.substr(9));
        v.imbue(std::locale::classic());
        double c = 0; std::string extra;
        if ((v >> c) && !(v >> extra) && std::isfinite(c) && c >= 0.2 && c <= 0.8) {
            m_left->SetRestCurl((float)c); m_right->SetRestCurl((float)c);
            resp = "OK";
        } else resp = "ERR RESTCURL expects 0.2..0.8";
    }
    else if (cmd.rfind("ARMIDLE ", 0) == 0) {
        m_armIdleOn.store(cmd.substr(8) == "1");
        resp = "OK";
    }
    else if (cmd.rfind("SIDEFADE ", 0) == 0) {
        // Straighten a side turn up to this many degrees when the recline is undone.
        float deg=(float)atof(cmd.c_str()+9);
        if(!(deg>=0.f))deg=0.f; if(deg>60.f)deg=60.f;
        m_sideFadeDeg.store(deg);
        resp = "OK";
    }
    else if (cmd.rfind("IDLEAMP ", 0) == 0) {
        m_idleAmpScale.store((float)atof(cmd.c_str() + 8));
        resp = "OK";
    }
    else if (cmd == "RECLINEFOLLOW 0" || cmd == "RECLINEFOLLOW 1") {
        // Body stays off: a recline or bend follows the head up to 30 degrees.
        m_reclineFollows.store(cmd.back()=='1');
        resp = "OK";
    }
    else if (cmd.rfind("BODYSTAY ", 0) == 0) {
        // Body stays when the head turns: on/off and the head-turn limit (degrees).
        std::istringstream values(cmd.substr(9));
        values.imbue(std::locale::classic());
        int on=0;double degrees=0;std::string extra;
        if((values>>on>>degrees) && !(values>>extra) && (on==0 || on==1) &&
            std::isfinite(degrees) && degrees>=15 && degrees<=360) {
            m_bodyStayConfig.store((on?1000:0)+(int)std::lround(degrees));
            resp="OK";
        } else resp="ERR BODYSTAY expects 0/1 and 15..360 degrees";
    }
    else if (cmd == "EXITSTICK 0" || cmd == "EXITSTICK 1" || cmd == "EXITSTICK 2") {
        // Where a stick lands when a mode is exited: 0 thumbstick, 1 position,
        // 2 the mode it had when that mode was turned on.
        m_exitStickMode.store(cmd.back() - '0');
        resp = "OK";
    }
    else if (cmd.rfind("MODEEXCL ", 0) == 0) {
        m_modeExclusive.store(cmd.substr(9) == "1");
        resp = "OK";
    }
    else if (cmd.rfind("RECALIBRATE ",0)==0 || cmd.rfind("FLOORCAL ",0)==0) {
        std::istringstream values(cmd.substr(cmd.find(' ')+1));
        values.imbue(std::locale::classic());
        rig::FloorPlane floor;std::string extra;
        if(!(values>>floor.normal.x>>floor.normal.y>>floor.normal.z>>floor.d) || (values>>extra))
            resp="ERR invalid floor plane";
        else {
            std::lock_guard<std::mutex> lock(s_rigMutex);
            const auto& raw=s_rigPose;
            double correction=0;
            if(!raw.rawValid || !raw.rawTrackingOK || GetTickCount64()-raw.rawTick>500)
                resp="ERR no fresh headset tracking; wait for SteamVR tracking";
            else if(!rig::floorCalibration(raw.rawPosition,m_bodyScale.load(),floor,correction))
                resp="ERR invalid floor or headset height; check SteamVR room setup";
            else {
                m_standingCalibration.active=true;
                m_standingCalibration.referenceY=raw.rawPosition.y;
                m_standingCalibration.shiftY=correction;
                ++m_standingCalibration.revision;
                resp="OK";
            }
        }
    }
    else if(cmd=="FLOORCLEAR") {
        std::lock_guard<std::mutex> lock(s_rigMutex);
        m_standingCalibration.active=false;m_standingCalibration.shiftY=0;
        ++m_standingCalibration.revision;resp="OK";
    }
    else if(cmd.rfind("BODYDIM ",0)==0) {
        std::istringstream values(cmd.substr(8));values.imbue(std::locale::classic());
        rig::BodyDimensions d;std::string extra;
        if(!(values>>d.height>>d.shoulderWidth>>d.shoulderHeight>>d.thigh>>d.shin>>d.torso>>d.leftArm>>d.rightArm>>d.footOffset) ||
           (values>>extra) || !d.valid())resp="ERR invalid body dimensions or incompatible lengths";
        else {
            std::lock_guard<std::mutex> lock(s_rigMutex);
            if(!m_customDimensions || !m_dimensions.same(d)) {
                m_dimensions=d;m_customDimensions=true;m_bodyScale.store((float)(d.height/1.68));
                m_standingCalibration.active=false;m_standingCalibration.shiftY=0;
                ++m_standingCalibration.revision;
            }
            resp="OK";
        }
    }
    else if(cmd.rfind("BODYSIZE ",0)==0) {
        std::istringstream values(cmd.substr(9));values.imbue(std::locale::classic());
        double height=0;std::string extra;
        if(!(values>>height)||(values>>extra)||!std::isfinite(height)||height<1.0||height>2.2)
            resp="ERR body size must be 1.00 to 2.20 metres";
        else {
            const float scale=(float)(height/1.68);
            std::lock_guard<std::mutex> lock(s_rigMutex);
            const bool scaleChanged=std::fabs(m_bodyScale.exchange(scale)-scale)>1e-6f;
            if(scaleChanged || m_customDimensions) {
                m_customDimensions=false;
                m_standingCalibration.active=false;m_standingCalibration.shiftY=0;
                ++m_standingCalibration.revision;
            }
            resp="OK";
        }
    }
    else if(cmd.rfind("HEIGHTMODE ",0)==0 || cmd.rfind("BODYSCALE ",0)==0 ||
            cmd.rfind("CALIBRATE ",0)==0 || cmd=="CALIBRATECLEAR" || cmd.rfind("AUTOCAL ",0)==0) {
        resp="ERR legacy height modes retired; use the updated UI and Recalibrate";
    }
    else if (cmd.rfind("SAVEPOSE ", 0) == 0) {
        // "SAVEPOSE <bank> <slot>" -- bank 0/1, slot 1..5 (1-based).
        int bank = 0, slot1 = 0;
        sscanf(cmd.c_str() + 9, "%d %d", &bank, &slot1);
        int slot = slot1 - 1;
        if (bank >= 0 && bank < kNumPoseBanks && slot >= 0 && slot < kNumPoseSlots) {
            CapturePose(bank, slot);
            SavePoseSlotsToRegistry();
            resp = "OK";
        } else resp = "ERR bad slot";
    }
    else if (cmd.rfind("CLEARPOSE ", 0) == 0) {
        int bank = 0, slot1 = 0;
        sscanf(cmd.c_str() + 10, "%d %d", &bank, &slot1);
        int slot = slot1 - 1;
        if (bank >= 0 && bank < kNumPoseBanks && slot >= 0 && slot < kNumPoseSlots) {
            m_poseSlots[bank][slot] = PoseSlot{}; // reset to empty
            SavePoseSlotsToRegistry();
            resp = "OK";
        } else resp = "ERR bad slot";
    }
    else if (cmd == "VIBRATE") {
        WORD speed=WORD((std::min)(65535,52428*m_vibScale.load()/100));
        xklink::Rumble(speed,speed,300);
        resp = "OK";
    }
    else if (cmd.rfind("SETHOOKYAW ", 0) == 0 || cmd.rfind("SETPOSMODE ", 0) == 0) {
        // Legacy clients may still send these. Driver-only behavior is fixed.
        resp = "OK";
    }
    else if (cmd == "VIBRATE_LEFT" || cmd == "VIBRATE_RIGHT") {
        WORD speed=WORD((std::min)(65535,52428*m_vibScale.load()/100));
        xklink::Rumble(cmd=="VIBRATE_LEFT"?speed:0,cmd=="VIBRATE_RIGHT"?speed:0,300);
        resp = "OK";
    }
    else if (cmd.rfind("GLOBALMODE ", 0) == 0) {
        int v = std::stoi(cmd.substr(11));
        if (v >= 0 && v < static_cast<int>(GlobalMode::COUNT)) m_globalMode.store(v);
        resp = "OK";
    }
    else if (cmd.rfind("SETBIND ", 0) == 0) {
        // SETBIND <button 0-14> <press 0-2> <ctx 0-1> <action id>
        int b = -1, pr = -1, cx = -1, a = -1;
        std::istringstream ss(cmd.substr(8));
        ss >> b >> pr >> cx >> a;
        if (b >= 0 && b < kNumButtons && pr >= 0 && pr < kNumPress
            && cx >= 0 && cx < kNumCtx && a >= 0 && a < (int)Act::COUNT) {
            m_bindings[b][pr][cx].store(a);
            resp = "OK";
        } else resp = "ERR range";
    }
    else if (cmd.rfind("SETPERMODE ", 0) == 0) {
        // SETPERMODE <button 0-14> <0|1>
        int b = -1, v = -1;
        std::istringstream ss(cmd.substr(11));
        ss >> b >> v;
        if (b >= 0 && b < kNumButtons && (v == 0 || v == 1)) {
            m_bindPerMode[b].store(v);
            resp = "OK";
        } else resp = "ERR range";
    }
    else if (cmd.rfind("SETVROUT ", 0) == 0) {
        // SETVROUT <output 0-11> <source button 0-16 or -1>
        // A physical button can only drive one VR output at a time. Assigning
        // it to a new output clears whichever output previously used it, so
        // the UI can offer that button somewhere else immediately.
        int o = -1, s = -2;
        std::istringstream ss(cmd.substr(9));
        ss >> o >> s;
        if (o >= 0 && o < kNumVrOuts && s >= -1 && s < kNumButtons) {
            if (s >= 0) {
                for (int o2 = 0; o2 < kNumVrOuts; o2++) {
                    if (o2 != o && m_vrOutSource[o2].load() == s)
                        m_vrOutSource[o2].store(-1);
                }
            }
            m_vrOutSource[o].store(s);
            resp = "OK";
        } else resp = "ERR range";
    }
    else if (cmd == "GETVROUTS") {
        std::ostringstream ss;
        for (int o = 0; o < kNumVrOuts; o++) {
            if (o) ss << " ";
            ss << m_vrOutSource[o].load();
        }
        resp = ss.str();
    }
    else if (cmd == "RESETCONTROLS") {
        SetDefaultBindings();
        resp = "OK";
    }
    else if (cmd == "GETBINDS") {
        // Returns 15 perMode flags, then 90 action ids ordered
        // button-major, press, context: index = b*6 + press*2 + ctx
        std::ostringstream ss;
        for (int b = 0; b < kNumButtons; b++) {
            if (b) ss << " ";
            ss << m_bindPerMode[b].load();
        }
        for (int b = 0; b < kNumButtons; b++)
            for (int pr = 0; pr < kNumPress; pr++)
                for (int cx = 0; cx < kNumCtx; cx++)
                    ss << " " << m_bindings[b][pr][cx].load();
        resp = ss.str();
    }
    else if (cmd.rfind("VIBSCALE ", 0) == 0) {
        int v = std::stoi(cmd.substr(9));
        if (v < 0) v = 0; if (v > 200) v = 200;
        m_vibScale.store(v);
        resp = "OK";
    }
    else if (cmd.rfind("SETCONTROLLER ", 0) == 0) {
        int v = std::stoi(cmd.substr(14));
        if (v >= 0 && v <= 3) m_xInputIndex.store(v);
        resp = "OK";
    }
    else if (cmd.rfind("HMDPOS ", 0) == 0) {
        // Fallback HMD pose from the companion UI's own OpenVR session.
        // RunFrame also reads pose directly via GetRawTrackedDevicePoses,
        // so this path only matters if that call returns an invalid pose.
        float x = 0, y = 0, z = 0, yaw = 0;
        std::istringstream ss(cmd.substr(7));
        ss >> x >> y >> z >> yaw;
        std::lock_guard<std::mutex> lock(s_rigMutex);
        if(!s_rigPose.rawValid && std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(yaw)) {
            m_hmdX.store(x);m_hmdY.store(y);m_hmdZ.store(z);m_hmdYaw.store(yaw);
        }
        resp = "OK";
    }
    else { resp = "ERR unknown"; }

    resp += "\n";
    DWORD w;
    WriteFile(pipe, resp.c_str(), static_cast<DWORD>(resp.size()), &w, nullptr);
}

// ── Named pipe server ─────────────────────────────────────────────────────────
// Each connection is a single request/response pair. The server creates a new
// pipe instance for every connection so the UI and driver never block each other.

void BatonVRProvider::PipeServerLoop() {
    while (m_pipeRunning) {
        HANDLE pipe = CreateNamedPipeW(kPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(500); continue; }
        if (!ConnectNamedPipe(pipe, nullptr) &&
            GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe); continue;
        }
        char buf[512]{};
        DWORD read = 0;
        if (ReadFile(pipe, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
            std::string cmd(buf, read);
            while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r'))
                cmd.pop_back();
            if (!cmd.empty()) HandleCommand(cmd, pipe);
        }
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}
