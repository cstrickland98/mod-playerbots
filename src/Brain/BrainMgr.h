/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINMGR_H
#define PLAYERBOTS_BRAINMGR_H

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "BrainBot.h"
#include "BrainLink.h"
#include "BrainWire.h"
#include "ObjectGuid.h"

class Player;
class PlayerbotAI;
class WorldPacket;
class WorldSession;

// Copied from the config once at startup and never re-read: the link and the bots' contract must not change under
// a run (rewrite.P5-MODULE.md 9.5)
struct BrainSettings
{
    std::string Endpoint;  // "<ip>:<port>", loopback only; empty: the feature is off
    uint32 MinIntervalMs = 200;
    uint32 MaxUnits = 64;
    bool Lockstep = false;
    uint32 LockstepTimeoutMs = 100;
    // World config the view builder needs (rewrite.P5-MODULE.md 7.2), read once at startup
    bool AllowTwoSideInteractionGroup = false;
    uint32 InstantTaxi = 0;  // the raw CONFIG_INSTANT_TAXI value
    bool ObjectSparkles = false;
};

// The in-process brain adapter's module half (rewrite.P5-MODULE.md M4): the slot table and its state machine, the
// packet tap, the view step, the apply queue, the world-thread drain with lockstep, and link loss.
//
// Threads (section 3): the tap runs on any thread that sends a brain session a packet, OnBotUpdate on the map
// thread updating the bot, the link callbacks on the link thread, everything else on the world thread with no map
// updating. Locks: one mutex per slot and _applyMutex, all leaves, never two held at once.
class BrainMgr : private BrainLinkHost
{
public:
    static constexpr size_t MAX_SLOTS = 32;
    static constexpr uint32 READD_DELAY_MS = 1000;  // a released character may be added again after this

    static BrainMgr& Instance();

    // One relaxed load: true while any slot is not Free. Never constructs the singleton.
    static bool AnySlots() { return BrainSlots::InUse.load(std::memory_order_relaxed) != 0; }

    // Any thread; false when no slot is used
    static bool IsBrainBotGuid(ObjectGuid guid);

    // World thread: OnStartup. Copies the settings; with a valid loopback endpoint starts the link thread.
    void Start(BrainSettings const& settings);
    // World thread: OnShutdown, before the bots log out. Refuses commands and views from now on.
    void BeginShutdown();
    // World thread: OnShutdown, after the bots logged out: flush the Detached frames, close, join
    void StopLink(std::chrono::milliseconds timeout);

    BrainSettings const& Settings() const { return _settings; }
    // True once Start has started the link thread; never constructs the singleton
    static bool IsStarted() { return _started.load(std::memory_order_acquire); }
    bool IsShuttingDown() const { return _shuttingDown.load(std::memory_order_acquire); }
    bool IsLinkReady() const { return _link.IsReady(); }
    BrainLinkState LinkState() const { return _link.State(); }
    uint32 LinkGeneration() const { return _link.Generation(); }

    // World thread. Why guid cannot be added now, or nullptr: shutting down, link not Ready, already a brain bot,
    // released less than READD_DELAY_MS ago, or no free slot.
    char const* CanRegister(ObjectGuid guid);
    // World thread: takes a Free slot and queues Attached; nullptr when CanRegister refuses
    BrainBot* Register(ObjectGuid guid, std::string const& account, std::string const& name, std::string const& role,
                       bool record);
    // World thread: right after the session is created, before its login is queued, so the tap sees the login burst
    void BindSession(BrainBot& slot, WorldSession* session);

    enum class AttachResult : uint8
    {
        Attached,  // was Registered: brain mode from now on
        Doomed,    // doomed while logging in: brain mode until the queued logout
        Released   // nothing to attach to
    };
    // World thread, OnBotLogin: records the AI and moves Registered to Attached
    AttachResult Attach(BrainBot& slot, PlayerbotAI* ai);

    // World thread. Unbinds the session, clears ai's brain (PlayerbotAI::DetachBrain) and queues Detached {reason};
    // with the link not Ready (or the slot of an older link) frees the slot at once. Does nothing on a Free or
    // Releasing slot, so a second exit path is harmless.
    void Release(BrainBot& slot, char const* reason);

    // World thread, .playerbots brain remove: dooms the bot and queues its logout (or abandons its login)
    bool Doom(ObjectGuid guid);

    // Recheck under the slot mutex; the slot pointer stays valid, its state may change after the return
    BrainBot* FindBySession(WorldSession const* session);
    BrainBot* FindByGuid(ObjectGuid guid);

    // World thread: one line per used slot, then the link line
    void StatusLines(std::vector<std::string>& lines);

    // Any thread, from OnPacketSent: forwards the packet of a brain session to the link
    void Tap(WorldSession* session, WorldPacket const& packet);

    // Map thread updating the bot, from PlayerbotAI::UpdateAI: whether a view is due, so the view step is queued
    bool IsViewDue(BrainBot& slot);
    // The bot's serial lane (PlayerbotAI::RunInSerialLane): builds and queues a view when one is still due
    void OnBotUpdate(BrainBot& slot, Player* bot);

    // World thread, PlayerbotsWorldScript::OnUpdate: doomed bots' exits, the lockstep wait, the Apply entries
    void Drain();

private:
    BrainMgr();

    // BrainLinkHost, on the link thread
    std::span<BrainBot> UsedSlots() override;
    BrainApplyCheck OnApply(BrainWire::Apply&& apply) override;
    void OnDetach(BrainWire::Apply&& detach) override;
    void OnLinkLost() override;

    BrainBot* FindByGuidRaw(uint64 guid);
    // Under the slot mutex: Attached, no view outstanding, not shutting down, and the wake time or an event is due
    bool IsViewDueLocked(BrainBot const& slot, uint32 nowMs) const;
    void DoomLostAndBroken();
    void WaitLockstep();
    void ApplyOne(BrainWire::Apply const& apply);
    void ExitBot(ObjectGuid guid);
    void LogCounters(BrainBot const& slot, char const* reason) const;

    BrainSettings _settings;
    static inline std::atomic<bool> _started{false};
    std::atomic<bool> _shuttingDown{false};
    std::atomic<uint32> _tick{0};  // advanced only by the drain
    std::atomic<uint32> _highWater{0};
    std::array<BrainBot, MAX_SLOTS> _slots;

    std::mutex _applyMutex;
    std::condition_variable _applyCv;
    // mt-check: allow MT010 every access holds _applyMutex
    std::vector<BrainWire::Apply> _applyQueue;
    bool _applyLinkLost = false;  // under _applyMutex

    // World thread only: the drain's scratch
    ACORE_WORLD_THREAD_ONLY std::vector<BrainWire::Apply> _draining;
    ACORE_WORLD_THREAD_ONLY std::vector<ObjectGuid> _exits;
    ACORE_WORLD_THREAD_ONLY std::vector<std::pair<uint64, uint32>> _lockstepWait;  // (bot, Seq)

    BrainLink _link;
};

#endif
