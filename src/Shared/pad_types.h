#pragma once
// Portable controller state shared by the input engine, its tests and the mapper link.
// IDENTICAL COPY in the Baton Desktop source tree.
#include <cstdint>
#include <cstdlib>

namespace pad {

// Positional buttons using Xbox names: South is the bottom face button on every
// controller (B on a Nintendo layout, Cross on PlayStation). The low 16 bits are the
// same as XINPUT_GAMEPAD::wButtons, so a Pad converts to XInput without remapping.
enum Button : uint32_t {
    DpadUp = 1u << 0, DpadDown = 1u << 1, DpadLeft = 1u << 2, DpadRight = 1u << 3,
    Start = 1u << 4, Back = 1u << 5, LeftStick = 1u << 6, RightStick = 1u << 7,
    LeftShoulder = 1u << 8, RightShoulder = 1u << 9, Guide = 1u << 10,
    South = 1u << 12, East = 1u << 13, West = 1u << 14, North = 1u << 15,
    Capture = 1u << 16, Paddle1 = 1u << 17, Paddle2 = 1u << 18, Paddle3 = 1u << 19,
    Paddle4 = 1u << 20, Touchpad = 1u << 21,
};
constexpr uint32_t AllButtons = 0x003FF7FFu;

struct Pad {                 // 16 bytes. Axes: +Y is up. Triggers 0..255.
    uint32_t buttons = 0;
    uint8_t  lt = 0, rt = 0;
    int16_t  lx = 0, ly = 0, rx = 0, ry = 0;
    uint16_t reserved = 0;
};
static_assert(sizeof(Pad) == 16, "Pad layout");

// "Released" test used before input is handed to a new owner after a mode switch.
// Generous thresholds so worn sticks do not block the hand-over.
inline bool Neutral(const Pad& p)
{
    return p.buttons == 0 && p.lt < 40 && p.rt < 40 &&
           std::abs(int(p.lx)) < 12000 && std::abs(int(p.ly)) < 12000 &&
           std::abs(int(p.rx)) < 12000 && std::abs(int(p.ry)) < 12000;
}

inline bool IsSingleButton(uint32_t b) { return b && !(b & (b - 1)) && (b & AllButtons); }

} // namespace pad
