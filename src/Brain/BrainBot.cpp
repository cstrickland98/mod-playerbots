/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainBot.h"

// Kept apart from BrainMgr.cpp and free of game headers: the unit tests link this file without the module's AI

char const* BrainSlotStateName(BrainSlotState state)
{
    switch (state)
    {
        case BrainSlotState::Free:
            return "free";
        case BrainSlotState::Registered:
            return "registered";
        case BrainSlotState::Attached:
            return "attached";
        case BrainSlotState::Doomed:
            return "doomed";
        case BrainSlotState::Broken:
            return "broken";
        case BrainSlotState::Releasing:
            return "releasing";
    }

    return "?";
}

void BrainBot::ResetLocked()
{
    session.store(nullptr, std::memory_order_relaxed);
    linkGen.store(0, std::memory_order_relaxed);
    name.clear();
    record = false;
    attachMs = 0;
    releasedMs = 0;
    front.clear();
    outstanding = false;
    applyQueued = false;
    detachQueued = false;
    outstandingSeq = 0;
    viewTick = 0;
    seq = 0;
    lastViewMs = 0;
    wakeAtMs = 0;
    wakeSet.reset();
    seenSinceView.reset();
    eventPending = false;
    ai = nullptr;
    viewBuf.clear();
    views = 0;
    viewsSkipped = 0;
    lateApplies = 0;
    staleApplies = 0;
    drainRefusals = 0;
    tapBytes = 0;
    maxUnreadable = 0;
}

void BrainBot::TakeLocked(BrainSlotState newState)
{
    BrainSlots::InUse.fetch_add(1, std::memory_order_relaxed);
    state.store(newState, std::memory_order_release);
}

void BrainBot::FreeLocked()
{
    session.store(nullptr, std::memory_order_relaxed);
    state.store(BrainSlotState::Free, std::memory_order_release);
    BrainSlots::InUse.fetch_sub(1, std::memory_order_relaxed);
}

bool BrainBot::CheckBacklogLocked(size_t limit)
{
    if (front.size() <= limit)
        return true;

    std::vector<uint8>().swap(front);
    BrainWire::AppendError(front, Guid(), BrainWire::ErrorCode::TapBacklog, "tap backlog over 64 MiB");
    state.store(BrainSlotState::Broken, std::memory_order_release);
    return false;
}

BrainApplyCheck BrainBot::CheckApplyLocked(uint32 applySeq, uint32 currentGeneration) const
{
    if (State() != BrainSlotState::Attached || linkGen.load(std::memory_order_relaxed) != currentGeneration)
        return BrainApplyCheck::Stale;

    if (applySeq > seq)
        return BrainApplyCheck::Ahead;

    if (!outstanding || applySeq != outstandingSeq)
        return BrainApplyCheck::Stale;

    if (applyQueued)
        return BrainApplyCheck::Duplicate;

    return BrainApplyCheck::Accept;
}
