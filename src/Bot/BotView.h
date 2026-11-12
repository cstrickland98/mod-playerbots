/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTVIEW_H
#define PLAYERBOTS_BOTVIEW_H

#include "Define.h"
#include "ObjectGuid.h"
#include <array>
#include <atomic>
#include <type_traits>

class TravelDestination;
class WorldPosition;

// What other bots read of a bot while a map updates in colour passes: a bot whose grid another thread updates may be
// half way through changing its strategies and values, so it publishes this copy at the end of each of its updates
// instead (PlayerbotAI::PublishView). Position, health and power are not here: they come from the unit's published
// fields (GetPublished*). No strings, containers or strategy names: a reader gets plain values only.
// A reader that may read the bot's containers (Acore::MapThreading::CanReadContainers, always true with one thread per
// map) reads the bot itself, as before; the view serves the others.
struct BotView
{
    enum Flag : uint32
    {
        FLAG_PUBLISHED          = 0x0001,   // written by an update of the bot; an empty view answers "no" to everything
        FLAG_TANK               = 0x0002,   // a tank strategy (PlayerbotAI::IsTank, not by spec)
        FLAG_HEAL               = 0x0004,
        FLAG_DPS                = 0x0008,
        FLAG_RANGED             = 0x0010,
        FLAG_GAME_CLIENT_MASTER = 0x0020,   // PlayerbotAI::HasGameClientMaster
        FLAG_SELF_BOT           = 0x0040,   // the bot is its own master (IsSelfBot)
        FLAG_REAL_PLAYER_MASTER = 0x0080,   // IsRealPlayer(master)
        FLAG_FOLLOW             = 0x0100,   // the non-combat "follow" strategy
        FLAG_LONG_MOVE          = 0x0200,   // "last long move" is set; see longMove*
        FLAG_TRAVEL_GROUP_COPY  = 0x0400    // the travel target was copied from a group member
    };

    // The flags that PlayerbotAI::PublishView refreshes with the slow fields only
    static constexpr uint32 SLOW_FLAGS = FLAG_LONG_MOVE | FLAG_TRAVEL_GROUP_COPY;

    uint32 flags = 0;
    uint16 activityMask = 0;        // bit n: the last answer of AllowActivity(ActivityType n)
    uint8 grouperType = 0;          // GrouperType
    uint8 guilderType = 0;          // GuilderType
    int8 rtiIndex = -1;             // raid target icon of "rti" (RtiTargetValue::GetRtiIndex), -1 for none
    int8 rtiCcIndex = -1;           // raid target icon of "rti cc"
    uint8 travelStatus = 0;         // TravelStatus of "travel target"
    uint8 specTab = 0;              // AiFactory::GetPlayerSpecTab, for the role checks by spec
    ObjectGuid rpgTarget;           // "rpg target"
    ObjectGuid currentTarget;       // "current target"
    ObjectGuid rtiCcTarget;         // "rti cc target" as last calculated
    // "travel target": the destination and point are TravelMgr's, alive for the whole run, never the bot's own
    TravelDestination* travelDestination = nullptr;
    WorldPosition* travelPoint = nullptr;
    uint32 longMoveMapId = 0;       // "last long move", when FLAG_LONG_MOVE is set
    float longMoveX = 0.0f;
    float longMoveY = 0.0f;
    float longMoveZ = 0.0f;
    float longMoveO = 0.0f;

    [[nodiscard]] bool HasFlag(Flag flag) const { return (flags & flag) != 0; }
    [[nodiscard]] bool AllowsActivity(uint32 activityType) const
    {
        return activityType < 16 && (activityMask & (1u << activityType)) != 0;
    }
};

static_assert(std::is_trivially_copyable_v<BotView>,
              "readers copy the bot view while its owner may write the other slot");

// The two copies of one bot's view. Only the bot writes them, at the end of its own update: it fills the slot readers
// are not using and then release-stores that slot's index, so a reader's acquire load sees a complete copy. A bot
// updates at most once per world tick, and every map finishes its tick before the next starts, so the slot a reader
// picked is not rewritten while the reader copies it.
class BotViewSlots
{
public:
    // The latest published copy; any thread
    [[nodiscard]] BotView Read() const { return _slots[_index.load(std::memory_order_acquire)]; }
    // The latest published copy, by reference; the bot's own update only (the only writer)
    [[nodiscard]] BotView const& Current() const { return _slots[_index.load(std::memory_order_relaxed)]; }

    // The slot to fill next; the bot's own update only, followed by Publish
    [[nodiscard]] BotView& BeginWrite() { return _slots[_index.load(std::memory_order_relaxed) ^ 1u]; }
    void Publish() { _index.store(_index.load(std::memory_order_relaxed) ^ 1u, std::memory_order_release); }

private:
    std::array<BotView, 2> _slots{};
    std::atomic<uint8> _index{0};
};

#endif
