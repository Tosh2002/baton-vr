#pragma once
// Input link: Baton VR input engine (inside BatonVR.exe) -> SteamVR driver.
//
// The engine owns the physical controller. Every engine tick (~4 ms) it publishes one
// Frame: the controller state already translated to the Xbox layout the driver expects,
// plus flags saying whether VR currently owns that input. The driver writes back a
// heartbeat and rumble requests. Single writer per field; the frame uses a seqlock.
//
// Both sides must be rebuilt together when Version changes.
#include "shared_memory.h"
#include <xinput.h>
#include <cstddef>
#include <mutex>

namespace xklink {

constexpr uint32_t Magic   = 0x31494B58; // "XKI1"
constexpr uint32_t Version = 3;

// Frame.flags
constexpr uint32_t FlagVrActive          = 1u << 0; // pad is meant for the VR controllers
constexpr uint32_t FlagControllerPresent = 1u << 1; // a physical controller is open
constexpr uint32_t FlagTouchpad          = 1u << 2; // the controller has a touchpad (PlayStation)
constexpr uint32_t FlagTouchLeft         = 1u << 3; // a finger is on the left half
constexpr uint32_t FlagTouchRight        = 1u << 4; // a finger is on the right half
constexpr uint32_t FlagClickLeft         = 1u << 5; // touchpad pressed while the left half is touched
constexpr uint32_t FlagClickRight        = 1u << 6; // touchpad pressed while the right half is touched

// Guide (Home) bit in XINPUT_GAMEPAD::wButtons. The engine never sets it: Guide
// single presses arrive as headpatCount increments instead.
constexpr WORD GuideBit = 0x0400;

constexpr uint64_t FreshMs = 250; // a frame older than this is treated as "no input"

struct Frame {
    uint64_t       tick;          // GetTickCount64() when published
    uint32_t       flags;
    uint32_t       headpatCount;  // +1 for every Guide single press while in VR mode
    XINPUT_GAMEPAD pad;           // 12 bytes, Xbox layout, already shoulder-remapped
    int8_t         touch[4];      // left x, left y, right x, right y: -127..127, +y up
};

struct alignas(8) Shared {
    uint32_t       magic, version, size, reserved0;   // 0
    volatile LONG  sequence;                          // 16  odd while the engine writes
    uint32_t       reserved1;                         // 20
    Frame          frame;                             // 24
    volatile LONG64 driverTick;                       // 56  driver heartbeat
    volatile LONG64 rumbleLeft;                       // 64  (expiry ms32 << 32) | speed16
    volatile LONG64 rumbleRight;                      // 72
};

static_assert(sizeof(XINPUT_GAMEPAD) == 12, "XINPUT_GAMEPAD layout");
static_assert(sizeof(Frame) == 32, "Frame layout");
static_assert(offsetof(Shared, frame) == 24 && offsetof(Shared, driverTick) == 56 &&
              sizeof(Shared) == 80, "Shared layout");

inline std::wstring MappingName() { return L"Local\\BatonVR.Input.v3." + shm::UserSid(); }

inline bool Live(const Frame& f, uint64_t now)
{
    return (f.flags & FlagVrActive) && f.tick != 0 && f.tick <= now && now - f.tick < FreshMs;
}

inline LONG64 PackRumble(WORD speed, unsigned ms)
{
    const DWORD expiry = GetTickCount() + (ms > 5000 ? 5000 : ms);
    return LONG64((uint64_t(expiry) << 32) | speed);
}

inline WORD UnpackRumble(LONG64 value)
{
    const uint64_t v = uint64_t(value);
    const DWORD expiry = DWORD(v >> 32);
    return int32_t(expiry - GetTickCount()) > 0 ? WORD(v & 0xFFFF) : WORD(0);
}

// ── Engine side ─────────────────────────────────────────────────────────────
class Publisher {
public:
    bool Open()
    {
        if (p_) return true;
        if (!map_.Create(MappingName(), sizeof(Shared))) return false;
        p_ = static_cast<Shared*>(map_.View());
        if (p_->magic != Magic || p_->version != Version) {
            ZeroMemory(p_, sizeof(Shared));
            p_->version = Version;
            p_->size = sizeof(Shared);
            MemoryBarrier();
            p_->magic = Magic;
        }
        return true;
    }

    void Publish(const Frame& f)
    {
        if (!p_) return;
        InterlockedIncrement(&p_->sequence);
        MemoryBarrier();
        p_->frame = f;
        MemoryBarrier();
        InterlockedIncrement(&p_->sequence);
    }

    WORD RumbleLeft() const  { return p_ ? UnpackRumble(InterlockedCompareExchange64(&p_->rumbleLeft, 0, 0)) : 0; }
    WORD RumbleRight() const { return p_ ? UnpackRumble(InterlockedCompareExchange64(&p_->rumbleRight, 0, 0)) : 0; }
    void ClearRumble()
    {
        if (!p_) return;
        InterlockedExchange64(&p_->rumbleLeft, 0);
        InterlockedExchange64(&p_->rumbleRight, 0);
    }
    bool DriverAlive(uint64_t now) const
    {
        if (!p_) return false;
        const uint64_t t = uint64_t(InterlockedCompareExchange64(&p_->driverTick, 0, 0));
        return t && (t > now ? t - now < 2000 : now - t < 2000); // a tick newer than `now` is fresh
    }
    void Close() { map_.Close(); p_ = nullptr; }

private:
    shm::Mapping map_;
    Shared* p_ = nullptr;
};

// ── Driver side ─────────────────────────────────────────────────────────────
class Subscriber {
public:
    // Cheap to call every frame; retries opening at most once per second.
    bool Read(Frame& out)
    {
        if (!Ensure()) return false;
        for (int i = 0; i < 8; ++i) {
            const LONG seq = InterlockedCompareExchange(&p_->sequence, 0, 0);
            if (seq & 1) { YieldProcessor(); continue; }
            MemoryBarrier();
            Frame copy = p_->frame;
            MemoryBarrier();
            if (seq == InterlockedCompareExchange(&p_->sequence, 0, 0)) { out = copy; return true; }
        }
        return false;
    }

    void Heartbeat()
    {
        if (p_) InterlockedExchange64(&p_->driverTick, LONG64(GetTickCount64()));
    }

    void Rumble(WORD left, WORD right, unsigned ms)
    {
        if (!Ensure()) return;
        if (left)  InterlockedExchange64(&p_->rumbleLeft, PackRumble(left, ms));
        if (right) InterlockedExchange64(&p_->rumbleRight, PackRumble(right, ms));
    }

private:
    bool Ensure()
    {
        std::lock_guard<std::mutex> lock(mutex_); // Read and Rumble run on different driver threads
        if (p_) {
            if (p_->magic == Magic && p_->version == Version) return true;
            map_.Close();
            p_ = nullptr;
        }
        const uint64_t now = GetTickCount64();
        if (now < nextTry_) return false;
        nextTry_ = now + 1000;
        if (!map_.Open(MappingName(), sizeof(Shared))) return false;
        p_ = static_cast<Shared*>(map_.View());
        if (p_->magic != Magic || p_->version != Version) { map_.Close(); p_ = nullptr; return false; }
        return true;
    }

    std::mutex mutex_;
    shm::Mapping map_;
    Shared* volatile p_ = nullptr;
    uint64_t nextTry_ = 0;
};

// One subscriber per process (the SteamVR driver DLL).
inline Subscriber& DriverLink() { static Subscriber s; return s; }
inline void Rumble(WORD left, WORD right, unsigned ms) { DriverLink().Rumble(left, right, ms); }

} // namespace xklink
