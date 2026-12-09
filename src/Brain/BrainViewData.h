/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINVIEWDATA_H
#define PLAYERBOTS_BRAINVIEWDATA_H

#include <array>
#include <vector>

#include "Define.h"

// The A and S sections of a brain view (wow-next docs/BRAIN-WIRE.md 3.1, tags 0x01 to 0x08), field for field.
// GUIDs are raw 64-bit values. Lists are kept in the wire's order by whoever fills them.

constexpr uint8 BRAIN_VIEW_TAG_HEADER = 0x01;
constexpr uint8 BRAIN_VIEW_TAG_SELF = 0x02;
constexpr uint8 BRAIN_VIEW_TAG_INVENTORY = 0x03;
constexpr uint8 BRAIN_VIEW_TAG_BUYBACK = 0x04;
constexpr uint8 BRAIN_VIEW_TAG_QUESTS = 0x05;
constexpr uint8 BRAIN_VIEW_TAG_UNITS = 0x06;
constexpr uint8 BRAIN_VIEW_TAG_AURAS = 0x07;
constexpr uint8 BRAIN_VIEW_TAG_GAMEOBJECTS = 0x08;

constexpr uint32 BRAIN_VIEW_BUYBACK_SLOTS = 12;
constexpr uint32 BRAIN_VIEW_QUEST_SLOTS = 25;
constexpr uint32 BRAIN_VIEW_POWER_TYPES = 7;

constexpr uint8 BRAIN_UNIT_KIND_CREATURE = 1;
constexpr uint8 BRAIN_UNIT_KIND_PET = 2;
constexpr uint8 BRAIN_UNIT_KIND_PLAYER = 3;

struct BrainViewHeader
{
    uint32 Seq = 0;
    uint32 NowMs = 0;
    uint16 UnitsCut = 0;
    uint16 ObjectsCut = 0;
    uint16 Unreadable = 0;
};

struct BrainViewSelf
{
    uint64 Guid = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
    bool Moving = false;
    uint32 Health = 0;
    uint32 MaxHealth = 0;
    uint8 PowerType = 0;
    std::array<uint32, BRAIN_VIEW_POWER_TYPES> Power{};
    std::array<uint32, BRAIN_VIEW_POWER_TYPES> MaxPower{};
    uint32 Level = 0;
    uint32 XP = 0;
    uint32 NextLevelXP = 0;
    uint32 Money = 0;
    uint8 Race = 0;
    uint8 Class = 0;
    uint8 Gender = 0;
    uint32 FactionTemplate = 0;
    uint32 UnitFlags = 0;
    uint32 DynamicFlags = 0;
    uint32 PlayerFlags = 0;
    uint64 Target = 0;
    uint8 StandState = 0;
    bool Dead = false;
};

struct BrainViewItem
{
    uint8 Bag = 0;  // 255: the character's own slots; 19 to 22: the bag in that slot
    uint8 Slot = 0;
    uint64 Guid = 0;
    uint32 Entry = 0;
    uint32 Count = 0;
    uint32 Durability = 0;
    uint32 MaxDurability = 0;
};

struct BrainViewBag
{
    uint8 Slot = 0;
    uint8 NumSlots = 0;
};

struct BrainViewBuyback
{
    uint64 Guid = 0;
    uint32 Entry = 0;
    uint32 Count = 0;
    uint32 Price = 0;
};

struct BrainViewQuest
{
    uint32 QuestId = 0;
    uint32 State = 0;
    std::array<uint16, 4> Counts{};
    uint32 TimerRaw = 0;
};

struct BrainViewUnit
{
    uint64 Guid = 0;
    uint32 Entry = 0;
    uint8 Kind = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
    uint32 Health = 0;
    uint32 MaxHealth = 0;
    uint32 Level = 0;
    uint32 FactionTemplate = 0;
    uint32 UnitFlags = 0;
    uint32 NpcFlags = 0;
    uint32 DynamicFlags = 0;
    uint32 PlayerFlags = 0;
    uint64 Target = 0;
    bool Dead = false;
};

struct BrainViewAura
{
    uint64 Owner = 0;
    uint8 Slot = 0;
    uint32 Spell = 0;
    uint8 Flags = 0;
    uint8 CasterLevel = 0;
    uint8 Stacks = 0;
    uint64 Caster = 0;
    int32 MaxDurationMs = -1;  // -1 when Flags lacks the duration bit (0x20)
    int32 RemainingMs = -1;
};

struct BrainViewGameObject
{
    uint64 Guid = 0;
    uint32 Entry = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float O = 0.0f;
    uint8 State = 0;
    uint8 Type = 0;
    uint32 Flags = 0;
    uint16 DynFlags = 0;
};

struct BrainViewData
{
    BrainViewHeader Header;
    BrainViewSelf Self;
    std::vector<BrainViewItem> Items;  // sorted by (Bag, Slot)
    std::vector<BrainViewBag> Bags;    // sorted by Slot
    std::array<BrainViewBuyback, BRAIN_VIEW_BUYBACK_SLOTS> Buyback{};
    std::array<BrainViewQuest, BRAIN_VIEW_QUEST_SLOTS> Quests{};
    std::vector<BrainViewUnit> Units;              // sorted by Guid
    std::vector<BrainViewAura> Auras;              // sorted by (Owner, Slot)
    std::vector<BrainViewGameObject> GameObjects;  // sorted by Guid

    // Back to an empty view; the vectors keep their capacity.
    void Clear()
    {
        Header = {};
        Self = {};
        Items.clear();
        Bags.clear();
        Buyback.fill({});
        Quests.fill({});
        Units.clear();
        Auras.clear();
        GameObjects.clear();
    }
};

#endif
