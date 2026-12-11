#pragma once
// Mode routing for the physical controller (portable, unit tested).
//
//   VR       -> the SteamVR driver gets the input; the mapper's virtual pad is neutral
//   Gamepad  -> the mapper gets raw input for its virtual Xbox pad; VR is neutral
//   Desktop  -> the mapper gets raw input for its keyboard & mouse layer; VR is neutral
//
// Switching mode: every switch goes to the next mode, VR -> PC gamepad -> keyboard &
// mouse -> VR, with either of:
//   Capture single press  the Capture button (Switch), Mic (PS5), Share (Xbox Series);
//                         the button and press type can be changed (Config::next)
//   B + D-pad left held   held together for kChordHoldMs, only on controllers without
//                         that button (older Xbox controllers; Config::chord). In VR,
//                         B and D-pad left are held back for
//                         kChordMs, and while both are down neither reaches the driver,
//                         so the chord never acts as a press of either. Pressed alone
//                         they pass through after kChordMs. Let go early: nothing.
// Guide single press: headpat in VR, a Guide tap for PC games. In PC gamepad mode the
// PlayStation touchpad click is the Guide button too.
//
// Shortcuts only work while PC-game integration is enabled AND the mapper is linked.
// Without that the router is a pass-through to VR in which Guide single press toggles
// headpat instantly.
#include "press_types.h"
#include "../Shared/pad_types.h"
#include <algorithm>

namespace router {

enum class Mode : int { VR = 0, Gamepad = 1, Desktop = 2 };

struct Shortcut {
    uint32_t       button = 0;                      // one pad::Button bit
    press::Press press  = press::Press::None;
    bool Valid() const { return pad::IsSingleButton(button) && press != press::Press::None; }
    bool operator==(const Shortcut& o) const { return button == o.button && press == o.press; }
};

struct Config {
    bool     linked = false;                       // integration enabled and mapper ready
    Shortcut next { pad::Capture, press::Press::Single }; // next mode; button 0 = off
    bool     chord = true;   // B + D-pad left held: for controllers without Capture / Share / Mic
    bool     latchShoulders = true;   // VR: a bumper press holds, the next press releases
    bool     swapShoulders  = true;   // VR: left bumper/trigger drive the right ones and back
};

struct Output {
    pad::Pad vr;               // for the driver (Guide bit never set)
    bool     vrActive = false;
    bool     headpat  = false; // Guide single press in VR mode
    bool     touchClick = false; // VR: touchpad pressed (and not claimed by a shortcut)
    pad::Pad mapper;           // raw positional input for the mapper
    bool     mapperActive = false;
    bool     switched = false; // mode changed this update
    Mode     mode = Mode::VR;
    bool     gated = true;     // waiting for every control to be released
    // The shortcut that changed the mode (switched), for the log; empty when requested.
    Shortcut cause{};
};

class Router {
public:
    static constexpr uint32_t kChord = pad::East | pad::DpadLeft; // B + D-pad left
    static constexpr uint64_t kChordMs = 60;      // VR: how long B / D-pad left wait for each other
    static constexpr uint64_t kChordHoldMs = 650; // how long both must be held (a long press)

    static Mode Next(Mode m) { return m == Mode::VR ? Mode::Gamepad : m == Mode::Gamepad ? Mode::Desktop : Mode::VR; }

    void Configure(const Config& c)
    {
        cfg_ = c;
        if (!cfg_.next.Valid() || cfg_.next.button == pad::Guide) cfg_.next = Shortcut{};
        ApplyClaims();
        if (!cfg_.linked && mode_ != Mode::VR) Switch(Mode::VR);
    }

    const Config& Settings() const { return cfg_; }
    Mode CurrentMode() const { return mode_; }

    // Mode change requested from the UI.
    bool Request(Mode m)
    {
        if (m != Mode::VR && !cfg_.linked) return false;
        if (m == mode_) return true;
        Switch(m);
        return true;
    }

    void Disconnected() { gated_ = true; ResetTransient(false); }

    // A new link with the mapper: continue in the mode the mapper is in (Gamepad or
    // Desktop) instead of switching. No vibration; input resumes once released.
    void Adopt(Mode m)
    {
        if (!cfg_.linked || m == Mode::VR) return;
        if (m == mode_) return;
        mode_ = m;
        gated_ = true;
        ResetTransient(true);
    }

    Output Update(const pad::Pad& in, bool connected, uint64_t now)
    {
        Output o;
        o.mode = mode_;
        if (pendingSwitch_) { o.switched = true; pendingSwitch_ = false; }
        if (!connected) { Disconnected(); o.gated = true; return o; }

        if (gated_) {
            if (!pad::Neutral(in)) { o.gated = true; return o; }
            gated_ = false;
            ResetTransient(false);
        }

        // 1. Press-type recognition per button.
        uint32_t buttons = 0;
        bool nextFired = false, guideSingle = false;
        Shortcut firedShortcut{};
        for (int bit = 0; bit < 22; ++bit) {
            const uint32_t mask = 1u << bit;
            auto r = buttons_[bit].Update((in.buttons & mask) != 0, now);
            if (r.output) buttons |= mask;
            if (r.fired == press::Press::None) continue;
            const Shortcut fired{ mask, r.fired };
            if (cfg_.linked && fired == cfg_.next) { nextFired = true; firedShortcut = fired; }
            else if (mask == pad::Guide && r.fired == press::Press::Single) guideSingle = true;
        }

        // 2. B + D-pad left held together: next mode. In VR both are held back.
        if (cfg_.linked && cfg_.chord) {
            const uint32_t down = in.buttons & kChord;
            if (down == kChord) {
                if (!chordDown_) { chordDown_ = true; chordSince_ = now; }
                if (!chordUsed_ && now - chordSince_ >= kChordHoldMs) {
                    nextFired = true; chordUsed_ = true;
                    firedShortcut = Shortcut{ kChord, press::Press::Long };
                }
            } else {
                chordDown_ = false;
                if (!down) chordUsed_ = false;
            }
            if (mode_ == Mode::VR) buttons = HoldBackChord(buttons, now);
        }

        // 3. Shortcuts.
        if (nextFired) Switch(Next(mode_));
        if (pendingSwitch_) {
            pendingSwitch_ = false;
            o.switched = true;
            o.cause = firedShortcut;
            o.mode = mode_;
            o.gated = true;
            ResetGestures(in.buttons); // the shortcut is still held
            return o;
        }

        // 4. Guide single press: headpat in VR, a Guide tap for PC games.
        if (guideSingle) {
            if (mode_ == Mode::VR) o.headpat = true;
            else guideTapUntil_ = now + 70;
        }
        buttons &= ~uint32_t(pad::Guide);

        pad::Pad raw = in;
        raw.buttons = buttons;
        if (mode_ == Mode::VR) {
            o.touchClick = (buttons & pad::Touchpad) != 0;
            o.vr = ForVr(raw);
            o.vrActive = true;
        } else {
            if (now < guideTapUntil_) raw.buttons |= pad::Guide;
            // PlayStation: the touchpad click is the Xbox Guide button for PC games.
            if (mode_ == Mode::Gamepad && (raw.buttons & pad::Touchpad))
                raw.buttons = (raw.buttons & ~uint32_t(pad::Touchpad)) | pad::Guide;
            o.mapper = raw;
            o.mapperActive = true;
        }
        o.gated = false;
        return o;
    }

private:
    // VR: B and D-pad left reach the driver kChordMs after they are pressed, so the
    // chord can claim both. A tap shorter than that is still delivered, kChordMs late.
    uint32_t HoldBackChord(uint32_t buttons, uint64_t now)
    {
        for (int i = 0; i < 2; ++i) {
            const uint32_t mask = i == 0 ? uint32_t(pad::East) : uint32_t(pad::DpadLeft);
            Hold& h = hold_[i];
            const bool down = (buttons & mask) != 0;
            if (chordDown_ || chordUsed_) { h = {}; h.swallow = down; buttons &= ~mask; continue; }
            if (h.swallow) { if (!down) h.swallow = false; buttons &= ~mask; continue; }
            if (down && !h.down) { h.down = true; h.since = now; h.tapUntil = 0; }
            if (!down && h.down) { h.down = false; if (now - h.since < kChordMs) h.tapUntil = h.since + 2 * kChordMs; }
            const bool waiting = h.down && now - h.since < kChordMs;
            const bool tap = !h.down && now < h.tapUntil && now >= h.since + kChordMs;
            const bool out = (h.down && !waiting) || tap;
            buttons = out ? (buttons | mask) : (buttons & ~mask);
        }
        return buttons;
    }

    pad::Pad ForVr(pad::Pad p)
    {
        const uint32_t L = pad::LeftShoulder, R = pad::RightShoulder;
        const uint32_t pressed = p.buttons & ~previousVr_;
        previousVr_ = p.buttons;
        bool left = (p.buttons & L) != 0, right = (p.buttons & R) != 0;
        if (cfg_.latchShoulders) {
            if (pressed & L) latchL_ = !latchL_;
            if (pressed & R) latchR_ = !latchR_;
            left = latchL_;
            right = latchR_;
        }
        p.buttons &= ~(L | R);
        if (cfg_.swapShoulders) {
            if (left) p.buttons |= R;
            if (right) p.buttons |= L;
            std::swap(p.lt, p.rt);
        } else {
            if (left) p.buttons |= L;
            if (right) p.buttons |= R;
        }
        p.buttons &= 0xFFFFu & ~uint32_t(pad::Guide); // XInput bits only
        return p;
    }

    void Switch(Mode m)
    {
        if (m == mode_) return;
        mode_ = m;
        gated_ = true;
        pendingSwitch_ = true;
        ResetTransient(true);
    }

    void ResetTransient(bool held)
    {
        latchL_ = latchR_ = false;
        previousVr_ = 0;
        guideTapUntil_ = 0;
        hold_[0] = hold_[1] = Hold{};
        if (!held) chordUsed_ = chordDown_ = false;
        for (auto& b : buttons_) b.Reset(held);
    }

    void ResetGestures(uint32_t held)
    {
        for (int bit = 0; bit < 22; ++bit) buttons_[bit].Reset((held & (1u << bit)) != 0);
    }

    void ApplyClaims()
    {
        for (int bit = 0; bit < 22; ++bit) {
            const uint32_t mask = 1u << bit;
            bool s = mask == pad::Guide, d = false, l = false; // Guide single = headpat
            const Shortcut& sc = cfg_.next;
            if (cfg_.linked && sc.button == mask) {
                if (sc.press == press::Press::Single) s = true;
                if (sc.press == press::Press::Double) d = true;
                if (sc.press == press::Press::Long) l = true;
            }
            buttons_[bit].Claim(s, d, l);
        }
    }

    Config cfg_{};
    press::Button buttons_[22];
    Mode mode_ = Mode::VR;
    struct Hold { bool down = false, swallow = false; uint64_t since = 0, tapUntil = 0; } hold_[2];
    bool chordUsed_ = false, chordDown_ = false;
    uint64_t chordSince_ = 0;
    bool gated_ = true, pendingSwitch_ = false;
    bool latchL_ = false, latchR_ = false;
    uint32_t previousVr_ = 0;
    uint64_t guideTapUntil_ = 0;
};

} // namespace router
