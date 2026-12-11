#pragma once
// Reads one physical controller through SDL2's game-controller API.
//
// SDL gives one consistent, positional button layout for Xbox, PlayStation, Switch,
// 8BitDo and most other pads. Hints:
//   * background events ON  - the UI is rarely the focused window while in VR
//   * button labels OFF     - positions, not printed letters (Nintendo A is "East")
//   * HIDAPI ON             - Switch/PlayStation/Bluetooth Xbox with rumble + Home
//   * RawInput + XInput ON  - wired Xbox pads; XInput correlation provides the Guide
//                             button and separate LT/RT
//   * Windows.Gaming.Input OFF - it only delivers input to the focused window
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <string>
#include <vector>
#include <algorithm>
#include "../Shared/pad_types.h"
#include "../Shared/hid_battery.h"
#include "../Shared/touchpad.h"

namespace sdl {

inline std::wstring Wide(const char* s)
{
    if (!s || !*s) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    w.pop_back();
    return w;
}

struct Candidate {
    int index = -1;
    std::wstring path, name;
};

class Reader {
public:
    ~Reader() { Shutdown(); }

    bool Init(std::wstring& error)
    {
        if (ready_) return true;
        SDL_SetMainReady();
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT_CORRELATE_XINPUT, "1");
        SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_WGI, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH_HOME_LED, "1");
        // PlayStation 4 / 5: full reports (rumble, touchpad click, mic button) also over
        // Bluetooth. Other programs never see the pad anyway: it is hidden with HidHide.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_PLAYER_LED, "1");
        if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) { error = Wide(SDL_GetError()); return false; }
        ready_ = true;
        return true;
    }

    void Shutdown()
    {
        Close();
        if (ready_) SDL_Quit();
        ready_ = false;
    }

    // Pumps SDL; returns true when the list of connected devices changed.
    bool Pump()
    {
        SDL_PumpEvents();
        bool changed = false;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_CONTROLLERDEVICEADDED || e.type == SDL_CONTROLLERDEVICEREMOVED ||
                e.type == SDL_JOYDEVICEADDED || e.type == SDL_JOYDEVICEREMOVED)
                changed = true;
        }
        SDL_GameControllerUpdate();
        return changed;
    }

    std::vector<Candidate> Candidates() const
    {
        std::vector<Candidate> out;
        for (int i = 0; i < SDL_NumJoysticks(); ++i) {
            if (!SDL_IsGameController(i)) continue;
            Candidate c;
            c.index = i;
            c.path = Wide(SDL_JoystickPathForIndex(i));
            c.name = Wide(SDL_GameControllerNameForIndex(i));
            if (!c.path.empty()) out.push_back(c);
        }
        return out;
    }

    // container / bluetooth: for the battery percentage (Windows' Bluetooth battery value).
    bool Open(int index, const std::wstring& container = std::wstring(), bool bluetooth = false)
    {
        Close();
        pad_ = SDL_GameControllerOpen(index);
        if (!pad_) return false;
        name_ = Wide(SDL_GameControllerName(pad_));
        // Switch-protocol controllers over Bluetooth (Pro Controller; 8BitDo and others in
        // Switch mode) stay in SDL's "simple" reports, which carry no battery level. SDL
        // switches them to the full reports (the ones a Switch uses, with the battery) while
        // their motion sensor is on, so turn it on (its data is not used).
        batteryViaSensor_ = false;
        if (SDL_GameControllerGetType(pad_) == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO &&
            SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(pad_)) == SDL_JOYSTICK_POWER_UNKNOWN &&
            SDL_GameControllerHasSensor(pad_, SDL_SENSOR_ACCEL))
            batteryViaSensor_ = SDL_GameControllerSetSensorEnabled(pad_, SDL_SENSOR_ACCEL, SDL_TRUE) == 0;
        // Battery percentage straight from the controller's reports (PlayStation, Switch
        // protocol), else Windows' value for Bluetooth devices (hid_battery.h).
        // (PlayStation: Sony's own controllers only; look-alikes put other data there.)
        const SDL_GameControllerType type = SDL_GameControllerGetType(pad_);
        const bool sony = SDL_GameControllerGetVendor(pad_) == 0x054C;
        const hidbat::Kind kind = type == SDL_CONTROLLER_TYPE_PS4 && sony ? hidbat::Kind::DualShock4
                                : type == SDL_CONTROLLER_TYPE_PS5 && sony ? hidbat::Kind::DualSense
                                : type == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO ? hidbat::Kind::Switch : hidbat::Kind::None;
        const char* path = SDL_GameControllerPath(pad_);
        battery_.Start(path ? Wide(path) : std::wstring(), kind, container, bluetooth);
        return true;
    }

    // Battery percentage (percent -1 = unknown) and where it came from (1 reports, 2 Windows).
    hidbat::Reading BatteryPercent() const { return pad_ ? battery_.Get() : hidbat::Reading{}; }
    int BatteryPercentSource() const { return pad_ ? battery_.Source() : 0; }

    // The battery is read through the full reports turned on above (log only).
    bool BatteryViaSensor() const { return pad_ && batteryViaSensor_; }

    void Close()
    {
        battery_.Stop();
        if (pad_) { SDL_GameControllerRumble(pad_, 0, 0, 0); SDL_GameControllerClose(pad_); }
        pad_ = nullptr;
        lastLow_ = lastHigh_ = 0;
        lastRumble_ = 0;
    }

    bool IsOpen() const { return pad_ != nullptr; }
    bool Attached() const { return pad_ && SDL_GameControllerGetAttached(pad_); }
    const std::wstring& Name() const { return name_; }

    bool Read(pad::Pad& out) const
    {
        if (!Attached()) return false;
        out = pad::Pad{};
        static const struct { SDL_GameControllerButton b; uint32_t bit; } map[] = {
            { SDL_CONTROLLER_BUTTON_A, pad::South },       { SDL_CONTROLLER_BUTTON_B, pad::East },
            { SDL_CONTROLLER_BUTTON_X, pad::West },        { SDL_CONTROLLER_BUTTON_Y, pad::North },
            { SDL_CONTROLLER_BUTTON_BACK, pad::Back },     { SDL_CONTROLLER_BUTTON_GUIDE, pad::Guide },
            { SDL_CONTROLLER_BUTTON_START, pad::Start },   { SDL_CONTROLLER_BUTTON_LEFTSTICK, pad::LeftStick },
            { SDL_CONTROLLER_BUTTON_RIGHTSTICK, pad::RightStick },
            { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, pad::LeftShoulder },
            { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, pad::RightShoulder },
            { SDL_CONTROLLER_BUTTON_DPAD_UP, pad::DpadUp }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, pad::DpadDown },
            { SDL_CONTROLLER_BUTTON_DPAD_LEFT, pad::DpadLeft }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, pad::DpadRight },
            { SDL_CONTROLLER_BUTTON_MISC1, pad::Capture }, { SDL_CONTROLLER_BUTTON_PADDLE1, pad::Paddle1 },
            { SDL_CONTROLLER_BUTTON_PADDLE2, pad::Paddle2 }, { SDL_CONTROLLER_BUTTON_PADDLE3, pad::Paddle3 },
            { SDL_CONTROLLER_BUTTON_PADDLE4, pad::Paddle4 }, { SDL_CONTROLLER_BUTTON_TOUCHPAD, pad::Touchpad },
        };
        for (auto& m : map)
            if (SDL_GameControllerGetButton(pad_, m.b)) out.buttons |= m.bit;
        auto up = [](Sint16 v) { return int16_t(std::clamp(-int(v), -32768, 32767)); };
        auto trigger = [](Sint16 v) { return uint8_t(std::max(0, int(v)) * 255 / 32767); };
        out.lx = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTX);
        out.ly = up(SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_LEFTY));
        out.rx = SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_RIGHTX);
        out.ry = up(SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_RIGHTY));
        out.lt = trigger(SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
        out.rt = trigger(SDL_GameControllerGetAxis(pad_, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
        return true;
    }

    // Re-sends while active: SDL rumble needs a duration, and some pads stop early.
    void Rumble(WORD low, WORD high)
    {
        if (!pad_) return;
        const Uint64 now = SDL_GetTicks64();
        if (low != lastLow_ || high != lastHigh_ || ((low || high) && now - lastRumble_ >= 80)) {
            SDL_GameControllerRumble(pad_, low, high, 150);
            lastLow_ = low; lastHigh_ = high; lastRumble_ = now;
        }
    }

    bool HasButton(SDL_GameControllerButton b) const { return pad_ && SDL_GameControllerHasButton(pad_, b); }

    // PlayStation 4 / 5 touchpad. SDL reports up to two fingers on touchpad 0.
    bool HasTouchpad() const { return pad_ && SDL_GameControllerGetNumTouchpads(pad_) > 0; }

    int ReadTouch(touchpad::Finger* out, int maxFingers) const
    {
        if (!HasTouchpad()) return 0;
        const int count = std::min(maxFingers, SDL_GameControllerGetNumTouchpadFingers(pad_, 0));
        for (int i = 0; i < count; ++i) {
            Uint8 state = 0;
            float x = 0, y = 0, pressure = 0;
            out[i] = touchpad::Finger{};
            if (SDL_GameControllerGetTouchpadFinger(pad_, 0, i, &state, &x, &y, &pressure) == 0 && state)
                out[i] = touchpad::Finger{ true, x, y };
        }
        return count < 0 ? 0 : count;
    }

    // -1 unknown, 0 empty, 1 low, 2 medium, 3 full, 4 wired
    int Battery() const
    {
        if (!pad_) return -1;
        switch (SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(pad_))) {
        case SDL_JOYSTICK_POWER_EMPTY: return 0;
        case SDL_JOYSTICK_POWER_LOW: return 1;
        case SDL_JOYSTICK_POWER_MEDIUM: return 2;
        case SDL_JOYSTICK_POWER_FULL: return 3;
        case SDL_JOYSTICK_POWER_WIRED: return 4;
        default: return -1;
        }
    }

    int Type() const { return pad_ ? int(SDL_GameControllerGetType(pad_)) : 0; }

private:
    bool ready_ = false;
    SDL_GameController* pad_ = nullptr;
    bool batteryViaSensor_ = false;
    hidbat::Reader battery_;
    std::wstring name_;
    WORD lastLow_ = 0, lastHigh_ = 0;
    Uint64 lastRumble_ = 0;
};

} // namespace sdl
