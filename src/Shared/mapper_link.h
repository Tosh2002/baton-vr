#pragma once
// Mapper link v6: Baton VR  <->  Baton Desktop.
//
// IDENTICAL COPY in both source trees. Change Version when the layout changes.
//
// Roles
//   * Baton Desktop (server) creates the mapping, publishes a heartbeat, its
//     active profile name, its virtual Xbox pad state and game rumble.
//   * Baton VR (owner) reads the physical controller whenever it runs. It claims
//     the link with a random session id and a heartbeat. While claimed, the mapper
//     closes its own controller reader, ignores its own mode-switch bindings and uses
//     only the input Baton VR forwards (in Gamepad or Desktop mode).
//
// Handover
//   1. Owner writes ownerPid, ownerTick, then ownerSession (non-zero).
//   2. Mapper sees a live owner with a new session: releases its reader, clears all
//      output, then writes ackedSession = ownerSession.
//   3. Owner opens the controller once ackedSession == its session (or after a short
//      timeout when the mapper is not responding).
//   4. Owner exit/crash: ownerSession goes to 0, or ownerTick stops, or ownerPid dies.
//      The owner closes the controller BEFORE it clears ownerSession. The mapper
//      waits HandBackMs, then reopens its own reader, restores its standalone mode
//      and shortcuts, and sets ackedSession = 0.
//
// Follow mode (v4; Baton VR's link switch OFF)
//   * Baton VR does not claim. It writes followTick/followPid as a heartbeat and
//     reads the mapper's gamepad-layer output from `out` (its VR input).
//   * The mapper keeps its controller and its own shortcuts, publishes the pad it would
//     send to the virtual Xbox controller in `out` (neutral in the keyboard & mouse
//     layer), and UNPLUGS its virtual Xbox controller while followed, so games and
//     Steam never see the same input twice. It plugs it in again when following stops.
//   * VR haptics for the real controller travel in followMotors.
//
// Player 1: the mapper can drive up to four controllers ("players"). Only player 1 takes
// part in the link: sourceId is player 1's controller (also while owned), and Baton
// VR, when it claims, opens exactly that controller and never another one.
//
// Mode requests: while owned, a "change mode" action mapped in the mapper's profile is
// sent to Baton VR through modeRequest, which then switches modes itself.
//
// Rules: single writer per field; 64-bit fields use Interlocked access; the pad and
// the text fields use their own seqlocks. GetTickCount64 is system-wide, so ticks are
// comparable between processes.
#include "shared_memory.h"
#include "pad_types.h"
#include <cstring>
#include <cstddef>
#include <cwchar>

namespace mlink {

constexpr uint32_t Magic   = 0x4B4C4D43; // "CMLK"
constexpr uint32_t Version = 6;   // 6 (2.19 / 14.22): heldBattery appended (5: battery in pad.reserved)

constexpr uint64_t AliveMs    = 1000; // heartbeat timeout for either side
constexpr uint64_t PadFreshMs = 200;  // forwarded input older than this is neutral
constexpr uint64_t HandBackMs = 600;  // mapper waits this long after the owner let go

enum class Mode : uint32_t { VR = 0, Gamepad = 1, Desktop = 2 };

using Pad = pad::Pad; // buttons use pad::Button bits

// mapperFlags
constexpr LONG MapperVirtualConnected = 1 << 0; // virtual Xbox pad is plugged in
constexpr LONG MapperOutputUnavailable = 1 << 1; // ViGEmBus missing or failed
constexpr LONG MapperHasController = 1 << 2;     // the mapper is reading a controller right now
constexpr LONG MapperFollowed = 1 << 3;          // the mapper serves Baton VR in follow mode
constexpr LONG MapperLayerDesktop = 1 << 4;      // player 1 is in keyboard & mouse (while owned: the owner mode it was given):
                                                 // a new owner starts in that mode, so connecting never switches it

// pad.reserved (written by Baton VR with every pad): a 16-bit tag of the controller it
// has open right now, 0 = none. The mapper waits for it to change before opening a
// controller Baton VR is letting go of (player swaps).
inline uint16_t ControllerTag(const wchar_t* container)
{
    if (!container || !*container) return 0;
    uint32_t h = 2166136261u;
    for (const wchar_t* c = container; *c; ++c) {
        wchar_t u = (*c >= L'a' && *c <= L'z') ? wchar_t(*c - 32) : *c;
        h = (h ^ uint32_t(u)) * 16777619u;
    }
    const uint16_t t = uint16_t(h ^ (h >> 16));
    return t ? t : 1;
}

// heldBattery (written by Baton VR with every pad): the battery of the controller it
// holds. Bits 0-9: hidbat::Pack (percent 0-100 or 0xFF unknown, bit 8 charging, bit 9 on
// a cable); bits 12-14: SDL power level + 1 (0 unknown; 1 empty .. 4 full, 5 wired).
inline LONG PackBattery(int level, uint32_t packedPercent)
{
    return LONG((packedPercent & 0x3FF) | (uint32_t(level >= 0 && level <= 4 ? level + 1 : 0) << 12));
}
inline int BatteryLevelOf(LONG v) { return int((uint32_t(v) >> 12) & 7) - 1; }
inline uint32_t BatteryPercentOf(LONG v) { return uint32_t(v) & 0x3FF; }

struct alignas(8) Shared {
    // ---- written once by the mapper -------------------------------------------
    uint32_t magic, version, size, mapperPid;     // 0
    // ---- written by the mapper -------------------------------------------------
    volatile LONG64 mapperTick;                   // 16  heartbeat
    volatile LONG64 ackedSession;                 // 24  session the mapper released input for
    volatile LONG   motors;                       // 32  (large << 8) | small, 0..255 each
    volatile LONG   virtualIndex;                 // 36  XInput user index of the virtual pad, -1 none
    volatile LONG   mapperFlags;                  // 40
    volatile LONG   textSeq;                      // 44  seqlock for the two strings below
    wchar_t         profileName[64];              // 48  active profile, for display
    wchar_t         sourceId[80];                 // 176 container id of the mapper's own source
    // ---- written by Baton VR ---------------------------------------------
    volatile LONG64 ownerSession;                 // 336 0 = not owned
    volatile LONG64 ownerTick;                    // 344 heartbeat
    volatile LONG   ownerPid;                     // 352
    volatile LONG   mode;                         // 356 Mode
    volatile LONG   reconnectRequests;            // 360 increment to re-plug the virtual pad
    volatile LONG   padSeq;                       // 364 seqlock for pad
    Pad             pad;                          // 368
    volatile LONG64 padTick;                      // 384
    // ---- follow mode, written by Baton VR ----------------------------------
    volatile LONG64 followTick;                   // 392 heartbeat while following, 0 = not following
    volatile LONG   followPid;                    // 400
    volatile LONG   followMotors;                 // 404 VR haptics for the real controller, (low << 8) | high
    // ---- follow mode, written by the mapper -------------------------------------
    volatile LONG   outSeq;                       // 408 seqlock for out
    volatile LONG   modeRequest;                  // 412 (counter << 2) | mode: a mapped "change mode" button
                                                  //     pressed while owned (1 Gamepad, 2 Desktop)
    Pad             out;                          // 416 gamepad-layer output (what the virtual pad would get)
    volatile LONG64 outTick;                      // 432
    // ---- v6, written by Baton VR --------------------------------------------
    volatile LONG   heldBattery;                  // 440 battery of the controller it holds (PackBattery)
    volatile LONG   spare;                        // 444 0
};

static_assert(offsetof(Shared, profileName) == 48 && offsetof(Shared, sourceId) == 176 &&
              offsetof(Shared, ownerSession) == 336 && offsetof(Shared, pad) == 368 &&
              offsetof(Shared, followTick) == 392 && offsetof(Shared, out) == 416 &&
              offsetof(Shared, heldBattery) == 440 && sizeof(Shared) == 448, "Shared layout");

inline std::wstring MappingName() { return L"Local\\BatonDesktop.Link.v6." + shm::UserSid(); }

// Registry discovery (HKCU, 64-bit view). The mapper writes these on every start.
constexpr wchar_t RegistryKey[]   = L"Software\\BatonDesktop";
constexpr wchar_t RegistryExe[]   = L"ExecutablePath"; // REG_SZ full path
constexpr wchar_t RegistryLink[]  = L"LinkVersion";    // REG_DWORD == Version

inline uint64_t Load64(volatile LONG64& v) { return uint64_t(InterlockedCompareExchange64(&v, 0, 0)); }
inline LONG Load32(volatile LONG& v) { return InterlockedCompareExchange(&v, 0, 0); }

// A tick written by the other app can be slightly NEWER than our `now` (we read the
// clock at the start of our loop, the other app wrote its tick after that). That is
// fresh, not stale: treating it as stale made the link drop and re-form for no reason
// (the other app looked dead for one loop) whenever our loop took a moment longer.
inline bool Fresh(uint64_t tick, uint64_t now, uint64_t limit) { return tick && (tick > now ? tick - now < limit : now - tick < limit); }

inline bool MapperAlive(Shared& s, uint64_t now)
{
    return s.magic == Magic && s.version == Version && s.size == sizeof(Shared) &&
           Fresh(Load64(s.mapperTick), now, AliveMs);
}

inline bool OwnerAlive(Shared& s, uint64_t now)
{
    return Load64(s.ownerSession) != 0 && Fresh(Load64(s.ownerTick), now, AliveMs);
}

inline bool FollowerAlive(Shared& s, uint64_t now) { return Fresh(Load64(s.followTick), now, AliveMs); }

// Seqlocked string helpers -------------------------------------------------------
inline void WriteText(Shared& s, const wchar_t* profile, const wchar_t* source)
{
    InterlockedIncrement(&s.textSeq);
    MemoryBarrier();
    wcsncpy_s(s.profileName, profile ? profile : L"", _TRUNCATE);
    wcsncpy_s(s.sourceId, source ? source : L"", _TRUNCATE);
    MemoryBarrier();
    InterlockedIncrement(&s.textSeq);
}

inline bool ReadText(Shared& s, std::wstring& profile, std::wstring& source)
{
    for (int i = 0; i < 8; ++i) {
        const LONG seq = Load32(s.textSeq);
        if (seq & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        wchar_t p[64], q[80];
        memcpy(p, s.profileName, sizeof(p));
        memcpy(q, s.sourceId, sizeof(q));
        MemoryBarrier();
        if (seq != Load32(s.textSeq)) continue;
        p[63] = 0; q[79] = 0;
        profile = p; source = q;
        return true;
    }
    return false;
}

// Seqlocked pad helpers -------------------------------------------------------------
inline void WritePad(Shared& s, const Pad& pad, uint64_t now)
{
    InterlockedIncrement(&s.padSeq);
    MemoryBarrier();
    s.pad = pad;
    MemoryBarrier();
    InterlockedIncrement(&s.padSeq);
    InterlockedExchange64(&s.padTick, LONG64(now));
}

inline bool ReadPad(Shared& s, Pad& out, uint64_t now)
{
    if (!Fresh(Load64(s.padTick), now, PadFreshMs)) return false;
    for (int i = 0; i < 8; ++i) {
        const LONG seq = Load32(s.padSeq);
        if (seq & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        Pad copy = s.pad;
        MemoryBarrier();
        if (seq == Load32(s.padSeq)) { out = copy; return true; }
    }
    return false;
}

// Follow mode: the mapper's gamepad-layer output.
inline void WriteOut(Shared& s, const Pad& pad, uint64_t now)
{
    InterlockedIncrement(&s.outSeq);
    MemoryBarrier();
    s.out = pad;
    MemoryBarrier();
    InterlockedIncrement(&s.outSeq);
    InterlockedExchange64(&s.outTick, LONG64(now));
}

inline bool ReadOut(Shared& s, Pad& out, uint64_t now)
{
    if (!Fresh(Load64(s.outTick), now, PadFreshMs)) return false;
    for (int i = 0; i < 8; ++i) {
        const LONG seq = Load32(s.outSeq);
        if (seq & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        Pad copy = s.out;
        MemoryBarrier();
        if (seq == Load32(s.outSeq)) { out = copy; return true; }
    }
    return false;
}

} // namespace mlink
