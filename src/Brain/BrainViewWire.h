/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINVIEWWIRE_H
#define PLAYERBOTS_BRAINVIEWWIRE_H

#include <algorithm>
#include <vector>

#include "BrainViewData.h"
#include "Define.h"

// Pure encoder of the A and S view sections (wow-next docs/BRAIN-WIRE.md 2, 3), and the pure rules of the view
// builder, so both are tested without a server. Includes no game header.

// Appends sections 0x01 to 0x08 of `data` to `out` in canonical form: ascending tags, every section present,
// lists in the order held (the caller sorts them).
void EncodeBrainView(BrainViewData const& data, std::vector<uint8>& out);

// Unit Kind from the GUID's high 16 bits and the object type (BRAIN.md 4.4): player 3, pet (high 0xF140) 2, else 1.
uint8 BrainUnitKind(uint64 guid, bool isPlayer);

// Dead (BRAIN.md 4.4): health 0, or a player with PLAYER_FLAGS_GHOST (0x10).
bool BrainUnitDead(uint32 health, uint8 kind, uint32 playerFlags);

// Aura Flags as AuraApplication::BuildUpdatePacket writes them (SpellAuras.cpp:224-232): DURATION (0x20) added when
// the max duration is positive and the spell lacks SPELL_ATTR5_DO_NOT_DISPLAY_DURATION; POSITIVE (0x10) cleared for
// a paladin aura (SPELL_SPECIFIC_AURA) not cast by the owner.
uint8 BrainAuraFlags(uint8 applicationFlags, int32 maxDuration, bool doNotDisplayDuration, bool paladinAura);

// True when the aura Flags carry the duration bit, so the durations are sent (else both are -1).
bool BrainAuraHasDuration(uint8 flags);

// An object that passed the kind, distance and readability filters (BRAIN.md 4.2), before the cap.
template <class T>
struct BrainViewCandidate
{
    double DistSq = 0.0;
    uint64 Guid = 0;
    T* Object = nullptr;
};

// The cap of BRAIN.md 4.2: keeps the `cap` nearest candidates by squared distance, ties by GUID ascending, then sorts
// the kept ones by GUID. Returns how many were cut. GUIDs are unique, so the kept set and its order are unique.
template <class T>
uint32 BrainKeepNearest(std::vector<BrainViewCandidate<T>>& candidates, uint32 cap)
{
    uint32 cut = 0;
    if (candidates.size() > cap)
    {
        cut = static_cast<uint32>(candidates.size() - cap);
        auto const nearer = [](BrainViewCandidate<T> const& a, BrainViewCandidate<T> const& b)
        { return a.DistSq < b.DistSq || (a.DistSq == b.DistSq && a.Guid < b.Guid); };
        std::nth_element(candidates.begin(), candidates.begin() + cap, candidates.end(), nearer);
        candidates.resize(cap);
    }

    std::sort(candidates.begin(), candidates.end(),
              [](BrainViewCandidate<T> const& a, BrainViewCandidate<T> const& b) { return a.Guid < b.Guid; });
    return cut;
}

// A count for a u16 header field, held at 0xFFFF.
inline uint16 BrainSaturateU16(uint32 value) { return value > 0xFFFF ? uint16(0xFFFF) : uint16(value); }

#endif
