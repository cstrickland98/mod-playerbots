/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINBOT_H
#define PLAYERBOTS_BRAINBOT_H

#include <atomic>
#include <bitset>
#include <mutex>
#include <string>
#include <vector>

#include "BrainWire.h"
#include "Define.h"
#include "ProtectionTags.h"

class PlayerbotAI;
class WorldSession;

// rewrite.P5-MODULE.md 4.1
enum class BrainSlotState : uint8
{
    Free,        // reusable
    Registered,  // brain add done, session logging in; the tap forwards, no view
    Attached,    // brain mode: views and drain
    Doomed,      // its exit is queued; no view, no forwarding
    Broken,      // its unsent frames passed the backlog limit; the next drain dooms it
    Releasing    // unbound, Detached queued; the link thread frees it once Detached is written
};

char const* BrainSlotStateName(BrainSlotState state);

// Same layout as OpcodeSet (std::bitset<NUM_MSG_TYPES>), which this header cannot include
using BrainOpcodeSet = std::bitset<BrainWire::OPCODE_COUNT>;

namespace BrainSlots
{
constexpr size_t BACKLOG_LIMIT = 64u << 20;  // unsent bytes of one bot (rewrite.P5-MODULE.md 5.1)

// Slots not Free; changed only with the slot's mutex held. BrainMgr::AnySlots() reads it.
inline std::atomic<uint32> InUse{0};
}  // namespace BrainSlots

// The answer of the link thread's Apply check (rewrite.P5-MODULE.md 6.4)
enum class BrainApplyCheck : uint8
{
    Accept,
    Stale,     // no slot, not attached, no outstanding view, an older Seq: dropped and counted
    Ahead,     // Seq beyond the last view: a protocol error
    Duplicate  // a second Apply for the outstanding view: a protocol error
};

// One brain bot: a slot of BrainMgr's fixed table, never freed, so a pointer to it never dangles. Lock rule
// (rewrite.P5-MODULE.md section 3): mutex is a leaf lock, and no thread holds it together with another brain lock.
struct BrainBot
{
    // Lock-free scan keys and state: atomics for the scans, every change made with mutex held
    std::atomic<BrainSlotState> state{BrainSlotState::Free};
    std::atomic<uint64> guid{0};
    std::atomic<WorldSession*> session{nullptr};
    std::atomic<uint32> linkGen{0};  // the link generation at registration

    std::mutex mutex;

    // Under mutex
    std::string name;
    bool record = false;
    uint32 attachMs = 0;       // getMSTime() at registration; NowMs counts from it
    uint32 releasedMs = 0;     // getMSTime() at release, for the re-add delay
    std::vector<uint8> front;  // frames not yet taken by the link thread
    bool outstanding = false;  // a View is waiting for its Apply to be drained
    bool applyQueued = false;  // that Apply is on the apply queue
    bool detachQueued = false;
    uint32 outstandingSeq = 0;
    uint32 viewTick = 0;
    uint32 seq = 0;  // the last view's Seq
    uint32 lastViewMs = 0;
    uint32 wakeAtMs = 0;  // BrainWire::NO_TIMER: no timer
    BrainOpcodeSet wakeSet;
    BrainOpcodeSet seenSinceView;
    bool eventPending = false;  // an awaited opcode arrived since the last view

    // Link thread only: the frames being written
    std::vector<uint8> back;

    // World thread only
    ACORE_WORLD_THREAD_ONLY PlayerbotAI* ai = nullptr;

    // The bot's view step only (OnBotUpdate, in its map's serial step): the encoded view sections
    std::vector<uint8> viewBuf;

    // Counters for .playerbots brain status and the release log line
    std::atomic<uint32> views{0};
    std::atomic<uint32> viewsSkipped{0};  // due while the link was down
    std::atomic<uint32> lateApplies{0};   // drained after the tick of their view
    std::atomic<uint32> staleApplies{0};
    std::atomic<uint32> drainRefusals{0};
    std::atomic<uint64> tapBytes{0};
    std::atomic<uint32> maxUnreadable{0};

    uint64 Guid() const { return guid.load(std::memory_order_relaxed); }
    BrainSlotState State() const { return state.load(std::memory_order_acquire); }

    // Every *Locked function expects mutex held.

    // Clears everything a registration sets, keeping the buffers' capacity; back is the link thread's and untouched
    void ResetLocked();

    // Free to used and back, keeping BrainSlots::InUse in step
    void TakeLocked(BrainSlotState newState);
    void FreeLocked();

    // After an append to front: past limit, drops front, queues Error code 1 for this bot, sets Broken and returns
    // false. The run fails on that Error anyway, so the dropped frames are not missed.
    bool CheckBacklogLocked(size_t limit = BrainSlots::BACKLOG_LIMIT);

    BrainApplyCheck CheckApplyLocked(uint32 applySeq, uint32 currentGeneration) const;
};

#endif
