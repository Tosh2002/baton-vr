#pragma once
// PlayStation touchpad as two Knuckles trackpads (portable).
//
// The touchpad is split down the middle. A finger on the left half drives the left
// controller's trackpad, a finger on the right half the right controller's trackpad.
// Each half is stretched to the full -1..1 range in both directions. Pressing the pad
// clicks the trackpad of every half that is being touched.
#include <cstdint>

namespace touchpad {

// One finger as SDL reports it: x and y in 0..1, origin at the top-left corner.
struct Finger {
    bool  down = false;
    float x = 0.f, y = 0.f;
};

// Result per half: index 0 = left, 1 = right. x and y in -1..1, +y up.
struct Halves {
    bool  touch[2] = { false, false };
    bool  click[2] = { false, false };
    float x[2] = { 0.f, 0.f };
    float y[2] = { 0.f, 0.f };
};

inline float Clamp1(float v) { return v < -1.f ? -1.f : (v > 1.f ? 1.f : v); }

// The first finger found on a half drives it; a second finger on the same half is ignored.
inline Halves Split(const Finger* fingers, int count, bool pressed)
{
    Halves h;
    for (int i = 0; i < count; ++i) {
        const Finger& f = fingers[i];
        if (!f.down) continue;
        const int side = f.x < 0.5f ? 0 : 1;
        if (h.touch[side]) continue;
        const float local = side == 0 ? f.x * 2.f : (f.x - 0.5f) * 2.f; // 0..1 across the half
        h.touch[side] = true;
        h.x[side] = Clamp1(local * 2.f - 1.f);
        h.y[side] = Clamp1(1.f - f.y * 2.f);
    }
    for (int s = 0; s < 2; ++s) h.click[s] = pressed && h.touch[s];
    return h;
}

// A press can arrive just after the finger was reported lifted: a short tap replayed by
// the shortcut recogniser, or a report where the pressed finger briefly drops out. Such a
// press clicks the half that was touched last, if that was less than kClickGraceMs ago.
constexpr uint64_t kClickGraceMs = 500;

struct LastTouch {
    int      side = -1;
    uint64_t tick = 0;

    void Apply(Halves& h, bool pressed, uint64_t now)
    {
        if (h.touch[0] != h.touch[1]) { side = h.touch[0] ? 0 : 1; tick = now; }
        else if (h.touch[0])          { tick = now; }            // both: keep the side
        if (pressed && !h.touch[0] && !h.touch[1] && side >= 0 && now - tick < kClickGraceMs)
            h.click[side] = true;
    }
};

// The touchpad can report a resting finger as lifted for a frame or two. A half keeps
// its touch (at the last position) through a gap shorter than kDropoutMs, so a trackpad
// touch does not flicker off and on.
constexpr uint64_t kDropoutMs = 40;

struct Debounce {
    bool     held[2] = { false, false };     // finger on this half (possibly bridged)
    bool     bridging[2] = { false, false }; // currently inside a gap
    float    x[2] = { 0.f, 0.f }, y[2] = { 0.f, 0.f };
    uint64_t seen[2] = { 0, 0 };
    uint32_t dropouts = 0;                   // gaps bridged, for the log

    void Apply(Halves& h, uint64_t now)
    {
        for (int s = 0; s < 2; ++s) {
            if (h.touch[s]) {
                if (bridging[s]) ++dropouts;              // the finger came back: it was a dropout
                held[s] = true; bridging[s] = false;
                seen[s] = now; x[s] = h.x[s]; y[s] = h.y[s];
            } else if (held[s] && now - seen[s] < kDropoutMs) {
                h.touch[s] = true; h.x[s] = x[s]; h.y[s] = y[s];
                bridging[s] = true;
            } else {
                held[s] = false; bridging[s] = false;
            }
        }
    }
};

// -1..1 <-> int8 for the input link.
inline int8_t Pack(float v)   { const float c = Clamp1(v) * 127.f; return int8_t(c < 0 ? c - 0.5f : c + 0.5f); }
inline float  Unpack(int8_t v) { return Clamp1(float(v) / 127.f); }

} // namespace touchpad
