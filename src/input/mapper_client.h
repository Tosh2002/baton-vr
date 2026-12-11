#pragma once
// Baton VR side of the mapper link (see Shared/mapper_link.h).
#include "../Shared/mapper_link.h"
#include <bcrypt.h>
#include <atomic>
#include <mutex>
#include <thread>

#ifdef _MSC_VER
#pragma comment(lib, "bcrypt.lib")
#endif

namespace mapper {

enum class LinkState {
    NotRunning,   // no mapper (not installed, or not started)
    HandingOver,  // claimed; waiting for the mapper to release the controller
    Linked,       // mapper released the controller and accepts our input
    Running,      // mapper runs on its own; we did not claim it (PC games switched off)
};

class Client {
public:
    ~Client()
    {
        stop_ = true;
        if (beat_.joinable()) beat_.join();
        Release();
    }

    // Call every engine tick. With claim = true: takes the controller over from the
    // mapper and keeps the claim alive. With claim = false: only watches the mapper
    // (and gives a previous claim back), so the mapper keeps its controller.
    LinkState Tick(uint64_t now, bool claim)
    {
        std::lock_guard<std::mutex> g(lock_);
        engineTick_ = GetTickCount64();
        if (!beat_.joinable()) beat_ = std::thread([this] { BeatLoop(); });
        const LinkState s = TickLocked(now, claim);
        beatKind_ = s == LinkState::Running ? 2 : (s == LinkState::Linked || s == LinkState::HandingOver) ? 1 : 0;
        return s;
    }

private:
    // Our heartbeat (ownerTick / followTick) is also written from this thread, so a busy
    // moment of the engine thread (opening a Bluetooth controller, Windows installing a
    // device) never makes Baton Desktop think we are gone. If the engine thread
    // itself stops for 10 s, the heartbeat stops too.
    void BeatLoop()
    {
        while (!stop_) {
            Sleep(100);
            std::lock_guard<std::mutex> g(lock_);
            const uint64_t t = GetTickCount64();
            if (!p_ || t - engineTick_ > 10000) continue;
            if (beatKind_ == 1 && session_ && uint64_t(mlink::Load64(p_->ownerSession)) == session_)
                InterlockedExchange64(&p_->ownerTick, LONG64(t));
            else if (beatKind_ == 2 && mlink::Load64(p_->followTick) != 0)
                InterlockedExchange64(&p_->followTick, LONG64(t));
        }
    }

    LinkState TickLocked(uint64_t now, bool claim)
    {
        if (!p_ && now >= nextOpen_) {
            nextOpen_ = now + 1000;
            if (map_.Open(mlink::MappingName(), sizeof(mlink::Shared))) {
                p_ = static_cast<mlink::Shared*>(map_.View());
                if (p_->magic != mlink::Magic || p_->version != mlink::Version || p_->size != sizeof(mlink::Shared)) {
                    map_.Close(); p_ = nullptr;
                }
            }
        }
        if (!p_) return state_ = LinkState::NotRunning;

        // Ticks are written and checked with the clock read at that moment, never with the
        // loop's `now`: after a slow loop step that would look like a missing heartbeat.
        if (!mlink::MapperAlive(*p_, GetTickCount64()) || !shm::ProcessAlive(p_->mapperPid)) {
            // Mapper exited. Drop the view so a restarted mapper gets a fresh mapping.
            map_.Close(); p_ = nullptr; session_ = 0;
            return state_ = LinkState::NotRunning;
        }

        if (!claim) {
            GiveBack();
            // Follow mode: heartbeat, so the mapper serves us its gamepad output.
            InterlockedExchange(&p_->followPid, LONG(GetCurrentProcessId()));
            InterlockedExchange64(&p_->followTick, LONG64(GetTickCount64()));
            return state_ = LinkState::Running;
        }
        StopFollowing();
        if (!session_) Claim(now);
        InterlockedExchange64(&p_->ownerTick, LONG64(GetTickCount64()));
        if (uint64_t(mlink::Load64(p_->ownerSession)) != session_) {
            // Someone reset the field (mapper restarted the link): claim again.
            Claim(now);
        }
        if (state_ != LinkState::Linked) {
            if (mlink::Load64(p_->ackedSession) == session_) state_ = LinkState::Linked;
            else if (now - claimedAt_ > 1500) state_ = LinkState::Linked; // unresponsive mapper is not reading
            else state_ = LinkState::HandingOver;
        }
        return state_;
    }

public:
    LinkState State() const { return state_; }

    // Forward input. Neutral and VR mode send an all-zero pad.
    void Send(router::Mode mode, const pad::Pad& in, bool active, uint64_t)
    {
        if (!p_ || state_ != LinkState::Linked) return;
        InterlockedExchange(&p_->mode, LONG(mode));
        pad::Pad out = active ? in : pad::Pad{};
        out.reserved = heldTag_;   // which controller we hold (see mlink::ControllerTag)
        InterlockedExchange(&p_->heldBattery, heldBattery_);   // and its battery
        mlink::WritePad(*p_, out, GetTickCount64());
    }

    // Game rumble from the virtual pad, 0..65535 each.
    void Motors(WORD& low, WORD& high) const
    {
        low = high = 0;
        if (!p_ || state_ != LinkState::Linked) return;
        const LONG m = mlink::Load32(p_->motors);
        low = WORD(((m >> 8) & 0xFF) * 257);
        high = WORD((m & 0xFF) * 257);
    }

    bool Text(std::wstring& profile, std::wstring& source) const
    {
        return p_ && mlink::ReadText(*p_, profile, source);
    }

    LONG Flags() const { return p_ ? mlink::Load32(p_->mapperFlags) : 0; }
    // The mapper's player 1 is in its keyboard & mouse layer (published while not owned).
    bool MapperInDesktop() const { return (Flags() & mlink::MapperLayerDesktop) != 0; }
    // The controller we have open now ("" none): sent with every pad.
    // level: SDL power level (-1 unknown); percent: hidbat::Pack (percent 0xFF unknown).
    void SetHeld(const std::wstring& container, int level, uint32_t percent)
    {
        heldBattery_ = container.empty() ? mlink::PackBattery(-1, 0xFF) : mlink::PackBattery(level, percent);
        if (container == held_) return;
        held_ = container;
        heldTag_ = mlink::ControllerTag(container.c_str());
    }

    // A "change mode" button mapped in the mapper's profile was pressed while we own
    // player 1: returns the mode it asks for (1 PC gamepad, 2 keyboard & mouse), else 0.
    int TakeModeRequest()
    {
        if (!p_ || state_ != LinkState::Linked) return 0;
        const LONG r = mlink::Load32(p_->modeRequest);
        if (r == modeSeen_) return 0;
        modeSeen_ = r;
        const int mode = int(r & 3);
        return mode == 1 || mode == 2 ? mode : 0;
    }

    // Follow mode: the mapper's gamepad-layer output (false when stale / none).
    bool ReadOut(pad::Pad& out, uint64_t) const
    {
        return p_ && state_ == LinkState::Running && mlink::ReadOut(*p_, out, GetTickCount64());
    }

    // Follow mode: VR haptics for the real controller (the mapper drives it).
    void FollowMotors(WORD low, WORD high)
    {
        if (p_ && state_ == LinkState::Running) InterlockedExchange(&p_->followMotors, LONG((low >> 8) << 8 | (high >> 8)));
    }
    bool Present() const { return p_ != nullptr; }

    void RequestReconnect() { if (p_) InterlockedIncrement(&p_->reconnectRequests); }

    void Release()
    {
        std::lock_guard<std::mutex> g(lock_);
        beatKind_ = 0;
        GiveBack();
        StopFollowing();
        map_.Close();
        p_ = nullptr;
        state_ = LinkState::NotRunning;
    }

private:
    // Ends our claim (if any); the mapper then reopens its own controller.
    void GiveBack()
    {
        if (p_ && session_ && uint64_t(mlink::Load64(p_->ownerSession)) == session_) {
            // `mode` stays as it is: the mapper continues in that mode (keyboard & mouse
            // stays keyboard & mouse; PC gamepad and VR become gamepad).
            mlink::WritePad(*p_, pad::Pad{}, GetTickCount64());
            InterlockedExchange64(&p_->ownerSession, 0);
        }
        session_ = 0;
    }

    void StopFollowing()
    {
        if (p_ && mlink::Load64(p_->followTick) != 0) {
            InterlockedExchange(&p_->followMotors, 0);
            InterlockedExchange64(&p_->followTick, 0);
        }
    }

    void Claim(uint64_t now)
    {
        uint64_t s = 0;
        while (!s) BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&s), sizeof(s), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        session_ = s & 0x7FFFFFFFFFFFFFFFull;
        if (!session_) session_ = 1;
        // Start in the mode the mapper's player 1 is in, so connecting never switches it.
        InterlockedExchange(&p_->mode, LONG(MapperInDesktop() ? router::Mode::Desktop : router::Mode::Gamepad));
        InterlockedExchange(&p_->heldBattery, mlink::PackBattery(-1, 0xFF));   // nothing held yet
        InterlockedExchange(&p_->ownerPid, LONG(GetCurrentProcessId()));
        InterlockedExchange64(&p_->ownerTick, LONG64(GetTickCount64()));
        InterlockedExchange64(&p_->ownerSession, LONG64(session_));
        modeSeen_ = mlink::Load32(p_->modeRequest); // requests from before this claim do not count
        claimedAt_ = now;
        state_ = LinkState::HandingOver;
    }

    shm::Mapping map_;
    mlink::Shared* p_ = nullptr;
    uint64_t session_ = 0, claimedAt_ = 0, nextOpen_ = 0;
    LONG modeSeen_ = 0;
    LinkState state_ = LinkState::NotRunning;
    std::wstring held_;
    uint16_t heldTag_ = 0;
    LONG heldBattery_ = mlink::PackBattery(-1, 0xFF);
    std::mutex lock_;
    std::thread beat_;
    std::atomic<bool> stop_{ false };
    std::atomic<uint64_t> engineTick_{ 0 };
    std::atomic<int> beatKind_{ 0 };   // 1 owner, 2 follower
};

} // namespace mapper
