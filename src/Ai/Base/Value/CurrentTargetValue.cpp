/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CurrentTargetValue.h"
#include "Playerbots.h"

Unit* CurrentTargetValue::Get()
{
    Unit* unit = UnitManualSetValue::Get();
    // The bot's target is on the bot's map: a player who left it is no target
    if (!unit || unit->FindMap() != bot->FindMap())
        return nullptr;

    // if (unit && !bot->IsWithinLOSInMap(unit))
    //     return nullptr;

    return unit;
}
