/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainViewBuilder.h"

#include <algorithm>

#include "Bag.h"
#include "BrainMgr.h"
#include "BrainViewData.h"
#include "BrainViewWire.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Group.h"
#include "Item.h"
#include "MoveSpline.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellAuras.h"
#include "SpellInfo.h"

// Sources: wow-next docs/BRAIN.md 4.2 to 4.6. Core lines are those of rewrite/p5-core (9cbf5730c).
//
// Per-viewer rules (BRAIN.md 4.3) are re-implemented for viewer = the bot, one function per field. Helper audit:
// replaced, because they reach other objects or global maps: GetLootRecipient (ObjectAccessor) and
// GetLootRecipientGroup (sGroupMgr), inside isTappedBy, isAllowedToLoot and IsLootAllowedFor, by GUID compares;
// IsInRaidWith (ObjectAccessor through GetCharmerOrOwnerOrSelf) by InRaidWithBot; GetFactionTemplateEntry
// (thread_local log guard) by a store lookup. Read and found to write nothing: hasLootRecipient,
// HasAuraTypeWithCaster, the Loot queries, HasPendingBind, IsDamageEnoughForLootingAndReward, HasAllowedLooter,
// IsTrainerValidForPlayer, HasQuestForGO, HaveQuestLootForPlayer, CanTakeQuest and the SatisfyQuest* checks with
// msg = false, GetForcedRankIfAny, DisableMgr::IsDisabledFor. Called as they are, read-only as far as read but not
// local, and allocating: CanSeeVendor, CanSeeTrainer and CanSeeSpellClickOn (DB stores and conditions; a condition
// row may search the grid or ask a creature AI; IsFitToRequirements reads the summoner and owner through
// ObjectAccessor, IsFriendlyTo and IsInPartyWith) and ActivateToQuest (quest state, loot templates, the dialog-status
// script hook, which no game object script in the tree implements). Not read to the end: every Condition::Meets
// case and IsGameObjectForQuests. So the view is built in the bot's serial lane (PlayerbotAI::UpdateAI): in the serial
// prologue for a recorded bot, at the end of the colour pass for an unrecorded one, while no grid task of the map
// runs; the same lane the module's gossip and quest-giver handlers, which ask the same conditions, use.

namespace
{
constexpr double MAX_VIEW_DIST_SQ = 150.0 * 150.0;  // BRAIN.md 4.2: 3D distance at most 150 yd, in double

struct BrainViewParams
{
    uint32 MaxUnits;
    bool TwoSideGroups;      // CONFIG_ALLOW_TWO_SIDE_INTERACTION_GROUP
    bool InstantTaxiGossip;  // CONFIG_INSTANT_TAXI == 2
    bool ObjectSparkles;     // CONFIG_OBJECT_SPARKLES
};

struct BrainViewScratch
{
    BrainViewData Data;
    std::vector<BrainViewCandidate<Unit>> Units;
    std::vector<BrainViewCandidate<GameObject>> GameObjects;
};

bool IsBotGroup(Player const* bot, ObjectGuid::LowType groupCounter)
{
    Group const* group = bot->GetGroup();
    return group && groupCounter && group->GetGUID().GetCounter() == groupCounter;
}

// Creature::isTappedBy (Creature.cpp:1439-1449)
bool IsTappedByBot(Creature const* creature, Player const* bot)
{
    return bot->GetGUID() == creature->GetLootRecipientGUID() || IsBotGroup(bot, creature->GetLootRecipientGroupGUID());
}

// Player::isAllowedToLoot (PlayerStorage.cpp:5750-5797)
bool IsAllowedToLootForBot(Player* bot, Creature const* creature)
{
    if (!creature->isDead() || !creature->IsDamageEnoughForLootingAndReward() || creature->IsLootRewardDisabled())
        return false;

    if (bot->HasPendingBind())
        return false;

    Loot const& loot = creature->loot;
    if (loot.isLooted())
        return false;

    if (!loot.hasItemForAll() && !loot.hasItemFor(bot))
        return false;

    if (loot.loot_type == LOOT_SKINNING)
        return creature->GetLootRecipientGUID() == bot->GetGUID();

    Group const* group = bot->GetGroup();
    if (!group)
        return creature->GetLootRecipientGUID() == bot->GetGUID();

    if (!IsBotGroup(bot, creature->GetLootRecipientGroupGUID()))
        return false;

    switch (group->GetLootMethod())
    {
        case MASTER_LOOT:
        case FREE_FOR_ALL:
            return true;
        case ROUND_ROBIN:
            if (!loot.roundRobinPlayer || loot.roundRobinPlayer == bot->GetGUID())
                return true;

            return loot.hasItemFor(bot);
        case GROUP_LOOT:
        case NEED_BEFORE_GREED:
            if (!loot.roundRobinPlayer || loot.roundRobinPlayer == bot->GetGUID())
                return true;

            if (loot.hasOverThresholdItem())
                return true;

            return loot.hasItemFor(bot);
    }

    return false;
}

// GameObject::IsLootAllowedFor (GameObject.cpp:3012-3043)
bool IsGoLootAllowedForBot(Player const* bot, GameObject const* go)
{
    if (!go->GetLootRecipientGUID() && !go->GetLootRecipientGroupGUID())
        return true;

    if (bot->GetGUID() == go->GetLootRecipientGUID())
        return true;

    if (bot->HasPendingBind())
        return false;

    return IsBotGroup(bot, go->GetLootRecipientGroupGUID()) && go->HasAllowedLooter(bot->GetGUID());
}

// Unit::IsInRaidWith(bot) (Unit.cpp:15943-15962) on GUIDs. Two cases need an object the container does not give: the
// bot charmed by a player (its charmer's group) and two creatures (their factions); both give false.
bool InRaidWithBot(Unit const* unit, Player const* bot)
{
    ObjectGuid const unitSide = unit->GetCharmerOrOwnerGUID() ? unit->GetCharmerOrOwnerGUID() : unit->GetGUID();
    ObjectGuid const botSide = bot->GetCharmerOrOwnerGUID() ? bot->GetCharmerOrOwnerGUID() : bot->GetGUID();
    if (unitSide == botSide)
        return true;

    if (unitSide.IsPlayer() && botSide.IsPlayer())
    {
        Group const* group = bot->GetGroup();
        return botSide == bot->GetGUID() && group && group->IsMember(unitSide);
    }

    ObjectGuid const creatureSide = unitSide.IsPlayer() ? botSide : unitSide;
    if (!(unitSide.IsPlayer() || botSide.IsPlayer()) || !creatureSide.IsAnyTypeCreature())
        return false;

    CreatureTemplate const* creatureTemplate = sObjectMgr->GetCreatureTemplate(creatureSide.GetEntry());
    return creatureTemplate && (creatureTemplate->type_flags & CREATURE_TYPE_FLAG_TREAT_AS_RAID_UNIT);
}

// UNIT_FIELD_FACTIONTEMPLATE (Unit.cpp:18082-18102); the spectator branches never apply (BuildBrainView)
uint32 ViewerFaction(Unit const* unit, Player const* bot, BrainViewParams const& params)
{
    uint32 const faction = unit->GetPublishedUInt32Value(UNIT_FIELD_FACTIONTEMPLATE);
    if (!params.TwoSideGroups || !unit->IsControlledByPlayer() || !InRaidWithBot(unit, bot))
        return faction;

    FactionTemplateEntry const* unitFaction = sFactionTemplateStore.LookupEntry(faction);
    FactionTemplateEntry const* botFaction = sFactionTemplateStore.LookupEntry(bot->GetFaction());
    if (unitFaction && botFaction && !unitFaction->IsFriendlyTo(*botFaction))
        return bot->GetFaction();

    return faction;
}

// UNIT_NPC_FLAGS (Unit.cpp:17969-17990). A CanSee* helper is asked only when its flag is set: without it the helper
// would remove a bit that is not there.
uint32 ViewerNpcFlags(Unit const* unit, Player* bot, BrainViewParams const& params)
{
    uint32 flags = unit->GetPublishedUInt32Value(UNIT_NPC_FLAGS);
    Creature const* creature = unit->ToCreature();
    if (!creature)
        return flags;

    if (params.InstantTaxiGossip && (flags & UNIT_NPC_FLAG_FLIGHTMASTER))
        flags |= UNIT_NPC_FLAG_GOSSIP;

    if ((flags & UNIT_NPC_FLAG_SPELLCLICK) && !bot->CanSeeSpellClickOn(creature))
        flags &= ~uint32(UNIT_NPC_FLAG_SPELLCLICK);

    if ((flags & UNIT_NPC_FLAG_VENDOR) && !bot->CanSeeVendor(creature))
        flags &= ~uint32(UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_VENDOR_MASK);

    if ((flags & UNIT_NPC_FLAG_TRAINER) && !bot->CanSeeTrainer(creature))
        flags &= ~uint32(UNIT_NPC_FLAG_TRAINER);

    return flags;
}

// UNIT_DYNAMIC_FLAGS (Unit.cpp:18037-18062), for self and for other units
uint32 ViewerDynamicFlags(Unit const* unit, uint32 rawFlags, Player* bot)
{
    uint32 flags = rawFlags & ~uint32(UNIT_DYNFLAG_TAPPED | UNIT_DYNFLAG_TAPPED_BY_PLAYER);
    if (Creature const* creature = unit->ToCreature())
    {
        if (creature->hasLootRecipient())
        {
            flags |= UNIT_DYNFLAG_TAPPED;
            if (IsTappedByBot(creature, bot))
                flags |= UNIT_DYNFLAG_TAPPED_BY_PLAYER;
        }

        if (!IsAllowedToLootForBot(bot, creature))
            flags &= ~uint32(UNIT_DYNFLAG_LOOTABLE);
    }

    if ((flags & UNIT_DYNFLAG_TRACK_UNIT) && !unit->HasAuraTypeWithCaster(SPELL_AURA_MOD_STALKED, bot->GetGUID()))
        flags &= ~uint32(UNIT_DYNFLAG_TRACK_UNIT);

    return flags;
}

// GAMEOBJECT_FLAGS (GameObject.cpp:3130-3139)
uint32 ViewerGoFlags(GameObject const* go, uint8 type, Player const* bot)
{
    uint32 flags = go->GetPublishedUInt32Value(GAMEOBJECT_FLAGS);
    GameObjectTemplate const* info = go->GetGOInfo();
    if (type == GAMEOBJECT_TYPE_CHEST && info && info->chest.groupLootRules && !IsGoLootAllowedForBot(bot, go))
        flags |= GO_FLAG_LOCKED | GO_FLAG_NOT_SELECTABLE;

    return flags;
}

// GAMEOBJECT_DYNAMIC low 16 bits (GameObject.cpp:3076-3128): built from nothing, never from the raw field
uint16 ViewerGoDynFlags(GameObject const* go, uint8 type, Player* bot, BrainViewParams const& params)
{
    switch (type)
    {
        case GAMEOBJECT_TYPE_QUESTGIVER:
            return go->ActivateToQuest(bot) ? uint16(GO_DYNFLAG_LO_ACTIVATE) : uint16(0);
        case GAMEOBJECT_TYPE_CHEST:
        case GAMEOBJECT_TYPE_GOOBER:
            if (!go->ActivateToQuest(bot))
                return 0;

            return params.ObjectSparkles ? uint16(GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_SPARKLE)
                                         : uint16(GO_DYNFLAG_LO_ACTIVATE);
        case GAMEOBJECT_TYPE_SPELL_FOCUS:
        case GAMEOBJECT_TYPE_GENERIC:
            return params.ObjectSparkles && go->ActivateToQuest(bot) ? uint16(GO_DYNFLAG_LO_SPARKLE) : uint16(0);
        default:
            return 0;
    }
}

// The owner's visible-aura map, as AuraApplication::BuildUpdatePacket writes each slot (SpellAuras.cpp:210-245)
void AppendAuras(Unit* owner, std::vector<BrainViewAura>& auras)
{
    uint64 const ownerGuid = owner->GetGUID().GetRawValue();
    for (auto const& [slot, application] : *owner->GetVisibleAuras())
    {
        Aura const* aura = application->GetBase();
        SpellInfo const* spellInfo = aura->GetSpellInfo();
        BrainViewAura& entry = auras.emplace_back();
        entry.Owner = ownerGuid;
        entry.Slot = slot;
        entry.Spell = aura->GetId();
        bool const paladinAura = !application->IsSelfcasted() && spellInfo->GetSpellSpecific() == SPELL_SPECIFIC_AURA;
        entry.Flags = BrainAuraFlags(application->GetFlags(), aura->GetMaxDuration(),
                                     spellInfo->HasAttribute(SPELL_ATTR5_DO_NOT_DISPLAY_DURATION), paladinAura);
        entry.CasterLevel = aura->GetCasterLevel();
        entry.Stacks = spellInfo->StackAmount ? aura->GetStackAmount() : aura->GetCharges();
        entry.Caster = aura->GetCasterGUID().GetRawValue();  // the owner when Flags has CASTER (0x08)
        if (BrainAuraHasDuration(entry.Flags))
        {
            entry.MaxDurationMs = aura->GetMaxDuration();
            entry.RemainingMs = aura->GetDuration();
        }
    }
}

// Self (BRAIN.md 4.6): direct reads of the bot, per-viewer fields with viewer = self
void BuildSelf(Player* bot, BrainViewSelf& self)
{
    self.Guid = bot->GetGUID().GetRawValue();
    self.X = bot->GetPositionX();
    self.Y = bot->GetPositionY();
    self.Z = bot->GetPositionZ();
    self.O = bot->GetOrientation();
    self.Moving = !bot->movespline->Finalized();
    self.Health = bot->GetHealth();
    self.MaxHealth = bot->GetMaxHealth();
    self.PowerType = uint8(bot->getPowerType());
    for (uint32 power = 0; power < BRAIN_VIEW_POWER_TYPES; ++power)
    {
        self.Power[power] = bot->GetPower(Powers(power));
        self.MaxPower[power] = bot->GetMaxPower(Powers(power));
    }
    self.Level = bot->GetUInt32Value(UNIT_FIELD_LEVEL);
    self.XP = bot->GetUInt32Value(PLAYER_XP);
    self.NextLevelXP = bot->GetUInt32Value(PLAYER_NEXT_LEVEL_XP);
    self.Money = bot->GetMoney();
    // The client's field (UNIT_FIELD_BYTES_0 byte 0), not getRace(), which returns the player's m_race
    self.Race = bot->GetByteValue(UNIT_FIELD_BYTES_0, 0);
    self.Class = bot->getClass();
    self.Gender = bot->getGender();
    self.FactionTemplate = bot->GetFaction();  // the two-side rule skips the viewer itself
    self.UnitFlags = bot->GetUInt32Value(UNIT_FIELD_FLAGS);
    self.DynamicFlags = ViewerDynamicFlags(bot, bot->GetUInt32Value(UNIT_DYNAMIC_FLAGS), bot);
    self.PlayerFlags = bot->GetUInt32Value(PLAYER_FLAGS);
    self.Target = bot->GetTarget().GetRawValue();
    self.StandState = bot->getStandState();
    self.Dead = BrainUnitDead(self.Health, BRAIN_UNIT_KIND_PLAYER, self.PlayerFlags);
}

void AppendItem(BrainViewData& data, uint8 bag, uint8 slot, Item const* item)
{
    BrainViewItem& entry = data.Items.emplace_back();
    entry.Bag = bag;
    entry.Slot = slot;
    entry.Guid = item->GetGUID().GetRawValue();
    entry.Entry = item->GetEntry();
    entry.Count = item->GetCount();
    entry.Durability = item->GetUInt32Value(ITEM_FIELD_DURABILITY);
    entry.MaxDurability = item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY);
}

// Inventory: the equipped bags' contents (bags 19 to 22 sort before 255), then slots 0 to 38 of the character
void BuildInventory(Player* bot, BrainViewData& data)
{
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Item* bagItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bagSlot);
        Bag* bag = bagItem ? bagItem->ToBag() : nullptr;
        if (!bag)
            continue;

        uint8 const size = uint8(bag->GetBagSize());
        data.Bags.push_back({bagSlot, size});
        for (uint8 slot = 0; slot < size; ++slot)
            if (Item* item = bot->GetItemByPos(bagSlot, slot))
                AppendItem(data, bagSlot, slot, item);
    }

    for (uint8 slot = EQUIPMENT_SLOT_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            AppendItem(data, INVENTORY_SLOT_BAG_0, slot, item);
}

// Buyback: an empty slot stays all zero, price included
void BuildBuyback(Player* bot, BrainViewData& data)
{
    for (uint32 index = 0; index < BRAIN_VIEW_BUYBACK_SLOTS; ++index)
    {
        Item* item = bot->GetItemFromBuyBackSlot(BUYBACK_SLOT_START + index);
        if (!item)
            continue;

        BrainViewBuyback& entry = data.Buyback[index];
        entry.Guid = item->GetGUID().GetRawValue();
        entry.Entry = item->GetEntry();
        entry.Count = item->GetCount();
        entry.Price = bot->GetUInt32Value(PLAYER_FIELD_BUYBACK_PRICE_1 + index);
    }
}

void BuildQuests(Player* bot, BrainViewData& data)
{
    for (uint16 slot = 0; slot < BRAIN_VIEW_QUEST_SLOTS; ++slot)
    {
        BrainViewQuest& quest = data.Quests[slot];
        quest.QuestId = bot->GetQuestSlotQuestId(slot);
        quest.State = bot->GetQuestSlotState(slot);
        for (uint8 counter = 0; counter < quest.Counts.size(); ++counter)
            quest.Counts[counter] = bot->GetQuestSlotCounter(slot, counter);
        quest.TimerRaw = bot->GetQuestSlotTime(slot);
    }
}

// The filters of BRAIN.md 4.2 in order: kind, distance (published positions), readable (counted), then the cap
void CollectObjects(Player* bot, BrainViewScratch& scratch, BrainViewParams const& params)
{
    scratch.Units.clear();
    scratch.GameObjects.clear();
    double const selfX = bot->GetPositionX();
    double const selfY = bot->GetPositionY();
    double const selfZ = bot->GetPositionZ();
    uint32 unreadable = 0;

    bot->DoForAllVisibleWorldObjects(
        [&](WorldObject* object)
        {
            Unit* unit = object->IsUnit() ? object->ToUnit() : nullptr;
            GameObject* go = object->IsGameObject() ? object->ToGameObject() : nullptr;
            if (object == bot || (!unit && !go))
                return;

            // Motion transports are at every client without being in the container (Player.cpp:11414-11424)
            if (go && uint8(go->GetPublishedUInt32Value(GAMEOBJECT_BYTES_1) >> 8) == GAMEOBJECT_TYPE_MO_TRANSPORT)
                return;

            double const dx = double(object->GetPublishedPositionX()) - selfX;
            double const dy = double(object->GetPublishedPositionY()) - selfY;
            double const dz = double(object->GetPublishedPositionZ()) - selfZ;
            double const distSq = dx * dx + dy * dy + dz * dz;
            if (distSq > MAX_VIEW_DIST_SQ)
                return;

            if (!PlayerbotAI::CanReadContainers(object))
            {
                ++unreadable;
                return;
            }

            uint64 const guid = object->GetGUID().GetRawValue();
            if (unit)
                scratch.Units.push_back({distSq, guid, unit});
            else
                scratch.GameObjects.push_back({distSq, guid, go});
        });

    BrainViewHeader& header = scratch.Data.Header;
    header.Unreadable = BrainSaturateU16(unreadable);
    header.UnitsCut = BrainSaturateU16(BrainKeepNearest(scratch.Units, params.MaxUnits));
    header.ObjectsCut = BrainSaturateU16(BrainKeepNearest(scratch.GameObjects, params.MaxUnits));
}

// Units (published fields and the per-viewer rules) and the auras of self and every kept unit
void BuildUnitsAndAuras(Player* bot, BrainViewScratch& scratch, BrainViewParams const& params)
{
    BrainViewData& data = scratch.Data;
    for (BrainViewCandidate<Unit> const& candidate : scratch.Units)
    {
        Unit* unit = candidate.Object;
        bool const isPlayer = unit->IsPlayer();
        BrainViewUnit& entry = data.Units.emplace_back();
        entry.Guid = candidate.Guid;
        entry.Entry = unit->GetPublishedUInt32Value(OBJECT_FIELD_ENTRY);
        entry.Kind = BrainUnitKind(candidate.Guid, isPlayer);
        entry.X = unit->GetPublishedPositionX();
        entry.Y = unit->GetPublishedPositionY();
        entry.Z = unit->GetPublishedPositionZ();
        entry.O = unit->GetPublishedOrientation();
        entry.Health = unit->GetPublishedHealth();
        entry.MaxHealth = unit->GetPublishedMaxHealth();
        entry.Level = unit->GetPublishedUInt32Value(UNIT_FIELD_LEVEL);
        entry.FactionTemplate = ViewerFaction(unit, bot, params);
        entry.UnitFlags = unit->GetPublishedUInt32Value(UNIT_FIELD_FLAGS);  // rewritten only for a GM viewer
        entry.NpcFlags = ViewerNpcFlags(unit, bot, params);
        entry.DynamicFlags = ViewerDynamicFlags(unit, unit->GetPublishedUInt32Value(UNIT_DYNAMIC_FLAGS), bot);
        entry.PlayerFlags = isPlayer ? unit->GetPublishedUInt32Value(PLAYER_FLAGS) : 0;  // past a creature's fields
        entry.Target = unit->GetPublishedTarget().GetRawValue();
        entry.Dead = BrainUnitDead(entry.Health, entry.Kind, entry.PlayerFlags);
        AppendAuras(unit, data.Auras);
    }

    AppendAuras(bot, data.Auras);
    std::sort(data.Auras.begin(), data.Auras.end(), [](BrainViewAura const& a, BrainViewAura const& b)
              { return a.Owner < b.Owner || (a.Owner == b.Owner && a.Slot < b.Slot); });
}

void BuildGameObjects(Player* bot, BrainViewScratch& scratch, BrainViewParams const& params)
{
    for (BrainViewCandidate<GameObject> const& candidate : scratch.GameObjects)
    {
        GameObject* go = candidate.Object;
        uint32 const bytes1 = go->GetPublishedUInt32Value(GAMEOBJECT_BYTES_1);
        uint8 const type = uint8(bytes1 >> 8);
        BrainViewGameObject& entry = scratch.Data.GameObjects.emplace_back();
        entry.Guid = candidate.Guid;
        entry.Entry = go->GetPublishedUInt32Value(OBJECT_FIELD_ENTRY);
        entry.X = go->GetPublishedPositionX();
        entry.Y = go->GetPublishedPositionY();
        entry.Z = go->GetPublishedPositionZ();
        entry.O = go->GetPublishedOrientation();
        entry.State = uint8(go->GetPublishedGoState());
        entry.Type = type;
        entry.Flags = ViewerGoFlags(go, type, bot);
        entry.DynFlags = ViewerGoDynFlags(go, type, bot, params);
    }
}
}  // namespace

bool BuildBrainView(Player* bot, BrainSettings const& settings, uint32 seq, uint32 nowMs, std::vector<uint8>& out)
{
    // Brain bots are SEC_PLAYER sessions (PlayerbotMgr.cpp:157), so these modes are not expected; a bot in one gets
    // no view rather than one built by the wrong rules
    if (bot->IsGameMaster() || bot->IsSpectator() || bot->IsGMSpectator())
        return false;

    PerformanceData* perfData = nullptr;
    if (sPerfMonitor.IsEnabled())
    {
        static thread_local PerformanceData* buildViewData = sPerfMonitor.acquire(PERF_MON_VALUE, "Brain::BuildView");
        perfData = buildViewData;
    }
    PerfMonitorScope perfScope(perfData);

    BrainViewParams const params{settings.MaxUnits, settings.AllowTwoSideInteractionGroup, settings.InstantTaxi == 2,
                                 settings.ObjectSparkles};

    static thread_local BrainViewScratch scratch;
    BrainViewData& data = scratch.Data;
    data.Clear();
    data.Header.Seq = seq;
    data.Header.NowMs = nowMs;

    BuildSelf(bot, data.Self);
    BuildInventory(bot, data);
    BuildBuyback(bot, data);
    BuildQuests(bot, data);
    CollectObjects(bot, scratch, params);
    BuildUnitsAndAuras(bot, scratch, params);
    BuildGameObjects(bot, scratch, params);

    out.clear();
    EncodeBrainView(data, out);
    return true;
}
