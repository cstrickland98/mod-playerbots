/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyPlayerValue.h"
#include "CellImpl.h"
#include "CombatManager.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Playerbots.h"
#include "PvpValues.h"
#include "ServerFacade.h"
#include "Vehicle.h"

namespace
{
// AnyUnfriendlyUnitInObjectRangeCheck after the opposing-faction and PvP tests that AcceptUnit makes anyway. In a city
// nearly every player around the bot is on its own side, and the reaction test (forced reputation ranks) is the
// expensive part of the scan, so most players are now dropped after two field reads.
class OpposingPvpPlayerInRangeCheck
{
public:
    OpposingPvpPlayerInRangeCheck(PlayerbotAI* botAI, Player* bot, float range)
        : botAI(botAI), unfriendlyCheck(bot, bot, range)
    {
    }

    bool operator()(Player* player)
    {
        return player->IsPvP() && botAI->IsOpposing(player) && unfriendlyCheck(player);
    }

private:
    PlayerbotAI* botAI;
    Acore::AnyUnfriendlyUnitInObjectRangeCheck unfriendlyCheck;
};
}  // namespace

void NearestEnemyPlayersValue::FindUnits(std::list<Unit*>& targets)
{
    OpposingPvpPlayerInRangeCheck u_check(botAI, bot, range);
    Acore::PlayerListSearcher<OpposingPvpPlayerInRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);
}

bool NearestEnemyPlayersValue::AcceptUnit(Unit* unit)
{
    Player* enemy = unit->ToPlayer();
    if (!enemy || !botAI->IsOpposing(enemy) || !enemy->IsPvP())
        return false;

    if (enemy->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NON_ATTACKABLE_2))
        return false;

    bool inCannon = botAI->IsInVehicle(false, true);
    if (!inCannon && enemy->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NOT_SELECTABLE))
        return false;

    // If with master, only attack if master is PvP flagged
    Player* master = botAI->GetMaster();
    if (master && !master->IsPvP() && !master->IsFFAPvP())
        return false;

    // Stays ahead of the zone and visibility checks below because, in a PvP-prohibited zone, it also stops the bot's
    // pets attacking this player.
    if (!PossibleTargetsValue::AcceptUnit(unit))
        return false;

    if (sPlayerbotAIConfig.IsPvpProhibited(enemy->GetZoneId(), enemy->GetAreaId()))
        return false;

    if (!(bot->InBattleground() ? bot->CanSeeOrDetect(enemy) : enemy->CanSeeOrDetect(bot)))
        return false;

    return !enemy->HasSpiritOfRedemptionAura();
}

Unit* EnemyPlayerValue::Calculate()
{
    bool controllingCannon = false;
    bool controllingVehicle = false;
    bool passenger = false;
    if (Vehicle* vehicle = bot->GetVehicle())
    {
        VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
        if (!seat || (!seat->CanControl() && !(seat->m_flags & VEHICLE_SEAT_FLAG_CAN_ATTACK)))
            return nullptr;  // a passenger seat that can't attack
        if (!seat->CanControl())
            passenger = true;  // fights from its seat: it can't close in
        else if (botAI->IsInVehicle(false, false, false, false, true))
            controllingCannon = true;
        else
            controllingVehicle = true;
    }

    // 1. Check units we are currently in PvP combat with.
    std::vector<Unit*> targets;
    Unit* pVictim = bot->GetVictim();
    for (auto const& [guid, combatRef] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* pTarget = combatRef->GetOther(bot);
        if (IsUnavailableCombatTarget(bot, pTarget))
            continue;
        if (pTarget == pVictim || !pTarget->IsPlayer() ||
            !(bot->InBattleground() ? bot->CanSeeOrDetect(pTarget) : pTarget->CanSeeOrDetect(bot)) ||
            !bot->IsWithinDist(pTarget, VISIBILITY_DISTANCE_NORMAL))
            continue;

        if ((bot->GetTeamId() == TEAM_HORDE && pTarget->HasAura(23333)) ||
            (bot->GetTeamId() == TEAM_ALLIANCE && pTarget->HasAura(23335)))
            return pTarget;

        targets.push_back(pTarget);
    }

    if (!targets.empty())
    {
        std::sort(targets.begin(), targets.end(),
                  [&](Unit const* pUnit1, Unit const* pUnit2)
                  { return bot->GetDistance(pUnit1) < bot->GetDistance(pUnit2); });

        return *targets.begin();
    }

    // 2. Find enemy player in range.

    GuidVector players = AI_VALUE(GuidVector, "nearest enemy players");
    float const maxAggroDistance = GetMaxAttackDistance();
    for (auto const& gTarget : players)
    {
        Unit* pUnit = botAI->GetUnit(gTarget);
        if (!pUnit || IsUnavailableCombatTarget(bot, pUnit))
            continue;

        Player* pTarget = dynamic_cast<Player*>(pUnit);
        if (!pTarget)
            continue;

        if (pTarget == pVictim)
            continue;

        if (bot->GetTeamId() == TEAM_HORDE)
        {
            if (pTarget->HasAura(23333))
                return pTarget;
        }
        else
        {
            if (pTarget->HasAura(23335))
                return pTarget;
        }

        // Aggro weak enemies from further away.
        // If controlling mobile vehicle only agro close enemies (otherwise will never reach objective)
        uint32 const aggroDistance = passenger                                                        ? 30.0f
                                     : controllingVehicle                                             ? 5.0f
                                     : (controllingCannon || bot->GetHealth() > pTarget->GetHealth()) ? maxAggroDistance
                                                                                                      : 20.0f;
        if (!bot->IsWithinDist(pTarget, aggroDistance))
            continue;

        if (bot->IsWithinLOSInMap(pTarget) &&
            (controllingCannon || (fabs(bot->GetPositionZ() - pTarget->GetPositionZ()) < 30.0f)))
            return pTarget;
    }

    // 3. Check party attackers.

    if (Group* pGroup = bot->GetGroup())
    {
        {
            std::lock_guard<std::recursive_mutex> groupGuard(pGroup->GetLock());
            for (GroupReference* itr = pGroup->GetFirstMember(); itr != nullptr; itr = itr->next())
            {
                if (Unit* pMember = itr->GetSource())
                {
                    if (pMember == bot)
                        continue;

                    if (ServerFacade::instance().GetDistance2d(bot, pMember) > 30.0f)
                        continue;

                    if (Unit* pAttacker = pMember->getAttackerForHelper())
                        if (!IsUnavailableCombatTarget(bot, pAttacker) && pAttacker->IsPlayer() &&
                            bot->IsWithinDist(pAttacker, maxAggroDistance * 2.0f) && bot->IsWithinLOSInMap(pAttacker) &&
                            pAttacker != pVictim &&
                            (bot->InBattleground() ? bot->CanSeeOrDetect(pAttacker) : pAttacker->CanSeeOrDetect(bot)))
                            return pAttacker;
                }
            }
        }
    }

    return nullptr;
}

float EnemyPlayerValue::GetMaxAttackDistance()
{
    if (!bot->GetBattleground())
        return 60.0f;

    Battleground* bg = bot->GetBattleground();
    if (!bg)
        return 40.0f;

    BattlegroundTypeId bgType = bg->GetBgTypeID();
    if (bgType == BATTLEGROUND_RB)
        bgType = bg->GetBgTypeID(true);

    if (bgType == BATTLEGROUND_IC)
    {
        if (botAI->IsInVehicle(false, true))
            return 120.0f;
    }

    return 40.0f;
}
