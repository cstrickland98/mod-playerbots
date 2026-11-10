/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyHealerTargetValue.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "SpellMgr.h"

Unit* EnemyHealerTargetValue::Calculate()
{
    std::string const spell = qualifier;

    GuidVector attackers = botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get();
    Unit* target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    for (ObjectGuid const guid : attackers)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || unit == target)
            continue;

        if (ServerFacade::instance().GetDistance2d(bot, unit) > botAI->GetRange("spell"))
            continue;

        if (!botAI->IsInterruptableSpellCasting(unit, spell))
            continue;

        // the ids only: the spells themselves belong to the thread that updates the unit
        for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        {
            uint32 const castId = unit->GetCurrentSpellIdRelaxed(type);
            SpellInfo const* castInfo = castId ? sSpellMgr->GetSpellInfo(castId) : nullptr;
            if (castInfo && castInfo->IsPositive())
                return unit;
        }
    }

    return nullptr;
}
