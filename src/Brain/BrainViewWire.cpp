/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainViewWire.h"

#include <bit>
#include <cstddef>

namespace
{
constexpr std::size_t SECTION_HEAD_SIZE = 5;   // tag u8, body length u32
constexpr std::size_t HEADER_BODY_SIZE = 14;   // Seq, NowMs, UnitsCut, ObjectsCut, Unreadable
constexpr uint16 HIGH_GUID_PET = 0xF140;
constexpr uint32 PLAYER_FLAG_GHOST = 0x10;
constexpr uint8 AURA_FLAG_POSITIVE = 0x10;
constexpr uint8 AURA_FLAG_DURATION = 0x20;

// Little-endian writer over the output vector (BRAIN-WIRE.md 2), independent of the host byte order.
class WireWriter
{
public:
    explicit WireWriter(std::vector<uint8>& out) : _out(out) {}

    void U8(uint8 value) { _out.push_back(value); }
    void U16(uint16 value)
    {
        _out.push_back(uint8(value));
        _out.push_back(uint8(value >> 8));
    }
    void U32(uint32 value)
    {
        for (uint32 shift = 0; shift < 32; shift += 8)
            _out.push_back(uint8(value >> shift));
    }
    void U64(uint64 value)
    {
        for (uint32 shift = 0; shift < 64; shift += 8)
            _out.push_back(uint8(value >> shift));
    }
    void I32(int32 value) { U32(static_cast<uint32>(value)); }
    void F32(float value) { U32(std::bit_cast<uint32>(value)); }  // the value's own bits, no rounding
    void Bool(bool value) { U8(value ? 1 : 0); }
    void Count(std::size_t count) { U16(static_cast<uint16>(count)); }

    // Starts a section: writes its tag and a length placeholder; returns where the body starts.
    std::size_t BeginSection(uint8 tag)
    {
        U8(tag);
        U32(0);
        return _out.size();
    }
    // Writes the body length of the section whose body starts at `bodyStart`.
    void EndSection(std::size_t bodyStart) { PatchU32(bodyStart - 4, static_cast<uint32>(_out.size() - bodyStart)); }

    void PatchU16(std::size_t at, uint16 value)
    {
        _out[at] = uint8(value);
        _out[at + 1] = uint8(value >> 8);
    }
    void PatchU32(std::size_t at, uint32 value)
    {
        for (uint32 i = 0; i < 4; ++i)
            _out[at + i] = uint8(value >> (8 * i));
    }

private:
    std::vector<uint8>& _out;
};

void PutSelf(WireWriter& w, BrainViewSelf const& s)
{
    w.U64(s.Guid);
    w.F32(s.X);
    w.F32(s.Y);
    w.F32(s.Z);
    w.F32(s.O);
    w.Bool(s.Moving);
    w.U32(s.Health);
    w.U32(s.MaxHealth);
    w.U8(s.PowerType);
    for (uint32 power : s.Power)
        w.U32(power);
    for (uint32 maxPower : s.MaxPower)
        w.U32(maxPower);
    w.U32(s.Level);
    w.U32(s.XP);
    w.U32(s.NextLevelXP);
    w.U32(s.Money);
    w.U8(s.Race);
    w.U8(s.Class);
    w.U8(s.Gender);
    w.U32(s.FactionTemplate);
    w.U32(s.UnitFlags);
    w.U32(s.DynamicFlags);
    w.U32(s.PlayerFlags);
    w.U64(s.Target);
    w.U8(s.StandState);
    w.Bool(s.Dead);
}

void PutInventory(WireWriter& w, BrainViewData const& data)
{
    w.Count(data.Items.size());
    for (BrainViewItem const& item : data.Items)
    {
        w.U8(item.Bag);
        w.U8(item.Slot);
        w.U64(item.Guid);
        w.U32(item.Entry);
        w.U32(item.Count);
        w.U32(item.Durability);
        w.U32(item.MaxDurability);
    }
    w.Count(data.Bags.size());
    for (BrainViewBag const& bag : data.Bags)
    {
        w.U8(bag.Slot);
        w.U8(bag.NumSlots);
    }
}

void PutUnits(WireWriter& w, std::vector<BrainViewUnit> const& units)
{
    w.Count(units.size());
    for (BrainViewUnit const& u : units)
    {
        w.U64(u.Guid);
        w.U32(u.Entry);
        w.U8(u.Kind);
        w.F32(u.X);
        w.F32(u.Y);
        w.F32(u.Z);
        w.F32(u.O);
        w.U32(u.Health);
        w.U32(u.MaxHealth);
        w.U32(u.Level);
        w.U32(u.FactionTemplate);
        w.U32(u.UnitFlags);
        w.U32(u.NpcFlags);
        w.U32(u.DynamicFlags);
        w.U32(u.PlayerFlags);
        w.U64(u.Target);
        w.Bool(u.Dead);
    }
}

void PutAuras(WireWriter& w, std::vector<BrainViewAura> const& auras)
{
    w.Count(auras.size());
    for (BrainViewAura const& a : auras)
    {
        w.U64(a.Owner);
        w.U8(a.Slot);
        w.U32(a.Spell);
        w.U8(a.Flags);
        w.U8(a.CasterLevel);
        w.U8(a.Stacks);
        w.U64(a.Caster);
        w.I32(a.MaxDurationMs);
        w.I32(a.RemainingMs);
    }
}

void PutGameObjects(WireWriter& w, std::vector<BrainViewGameObject> const& gameObjects)
{
    w.Count(gameObjects.size());
    for (BrainViewGameObject const& g : gameObjects)
    {
        w.U64(g.Guid);
        w.U32(g.Entry);
        w.F32(g.X);
        w.F32(g.Y);
        w.F32(g.Z);
        w.F32(g.O);
        w.U8(g.State);
        w.U8(g.Type);
        w.U32(g.Flags);
        w.U16(g.DynFlags);
    }
}
}  // namespace

void EncodeBrainView(BrainViewData const& data, std::vector<uint8>& out)
{
    WireWriter w(out);

    // The header goes first on the wire but is written last: its counts are the builder's last results.
    std::size_t const headerBody = w.BeginSection(BRAIN_VIEW_TAG_HEADER);
    out.resize(headerBody + HEADER_BODY_SIZE);
    w.EndSection(headerBody);

    std::size_t body = w.BeginSection(BRAIN_VIEW_TAG_SELF);
    PutSelf(w, data.Self);
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_INVENTORY);
    PutInventory(w, data);
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_BUYBACK);
    for (BrainViewBuyback const& entry : data.Buyback)
    {
        w.U64(entry.Guid);
        w.U32(entry.Entry);
        w.U32(entry.Count);
        w.U32(entry.Price);
    }
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_QUESTS);
    for (BrainViewQuest const& quest : data.Quests)
    {
        w.U32(quest.QuestId);
        w.U32(quest.State);
        for (uint16 count : quest.Counts)
            w.U16(count);
        w.U32(quest.TimerRaw);
    }
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_UNITS);
    PutUnits(w, data.Units);
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_AURAS);
    PutAuras(w, data.Auras);
    w.EndSection(body);

    body = w.BeginSection(BRAIN_VIEW_TAG_GAMEOBJECTS);
    PutGameObjects(w, data.GameObjects);
    w.EndSection(body);

    BrainViewHeader const& h = data.Header;
    w.PatchU32(headerBody, h.Seq);
    w.PatchU32(headerBody + 4, h.NowMs);
    w.PatchU16(headerBody + 8, h.UnitsCut);
    w.PatchU16(headerBody + 10, h.ObjectsCut);
    w.PatchU16(headerBody + 12, h.Unreadable);
}

uint8 BrainUnitKind(uint64 guid, bool isPlayer)
{
    if (isPlayer)
        return BRAIN_UNIT_KIND_PLAYER;

    return uint16(guid >> 48) == HIGH_GUID_PET ? BRAIN_UNIT_KIND_PET : BRAIN_UNIT_KIND_CREATURE;
}

bool BrainUnitDead(uint32 health, uint8 kind, uint32 playerFlags)
{
    return health == 0 || (kind == BRAIN_UNIT_KIND_PLAYER && (playerFlags & PLAYER_FLAG_GHOST));
}

uint8 BrainAuraFlags(uint8 applicationFlags, int32 maxDuration, bool doNotDisplayDuration, bool paladinAura)
{
    uint8 flags = applicationFlags;
    if (maxDuration > 0 && !doNotDisplayDuration)
        flags |= AURA_FLAG_DURATION;

    if (paladinAura)
        flags = uint8(flags & ~AURA_FLAG_POSITIVE);

    return flags;
}

bool BrainAuraHasDuration(uint8 flags) { return (flags & AURA_FLAG_DURATION) != 0; }
