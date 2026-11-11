/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTACTIVITYCOUNTERS_H
#define PLAYERBOTS_BOTACTIVITYCOUNTERS_H

#include "Define.h"
#include <array>
#include <atomic>
#include <string>

// What bots did since the last report, logged with the random bot stats, so runs of different builds or thread counts
// can be compared on gameplay. Hooks on any map thread add to relaxed atomics; nothing else is shared.
class BotActivityCounters
{
public:
    enum Counter : uint8
    {
        CREATURE_KILLS,
        PVP_KILLS,
        DEATHS,
        CASTS_STARTED,
        CASTS_DONE,
        HEALS_LANDED,
        HEALS_ON_OTHER_PLAYERS,
        DAMAGE_HITS,
        XP,
        QUESTS_DONE,
        ITEMS_LOOTED,
        COUNTER_MAX
    };

    static BotActivityCounters& instance()
    {
        static BotActivityCounters instance;
        return instance;
    }

    void Add(Counter counter, uint64 amount = 1)
    {
        _counters[counter].value.fetch_add(amount, std::memory_order_relaxed);
    }

    // "<name> <total> (<per bot>), ..." since the last call, then starts counting again
    std::string TakeReport(uint32 bots);

private:
    // One cache line each, so threads counting different things do not share a line
    struct alignas(64) Slot
    {
        std::atomic<uint64> value{0};
    };

    std::array<Slot, COUNTER_MAX> _counters;
};

void AddBotActivityCounterScripts();

#endif
