/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotActivityCounters.h"
#include "AllSpellScript.h"
#include "Player.h"
#include "PlayerScript.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "UnitScript.h"
#include "WorldSession.h"

std::string BotActivityCounters::TakeReport(uint32 bots)
{
    static constexpr char const* Names[COUNTER_MAX] = { "creature kills", "pvp kills", "deaths", "casts started",
        "casts done", "heals landed", "heals on other players", "damage hits", "xp", "quests done", "items looted" };

    double const perBot = bots ? 1.0 / bots : 0.0;
    std::string report;
    for (uint8 i = 0; i < COUNTER_MAX; ++i)
    {
        uint64 const total = _counters[i].value.exchange(0, std::memory_order_relaxed);
        report += Acore::StringFormat("{}{} {} ({:.2f})", report.empty() ? "" : ", ", Names[i], total,
            double(total) * perBot);
    }

    return report;
}

namespace
{
    // A random or addclass bot: its session has no client. The flag is set when the session is created.
    bool IsBot(Unit const* unit)
    {
        Player const* player = unit ? unit->ToPlayer() : nullptr;
        return player && player->GetSession() && player->GetSession()->IsHeadless();
    }

    void Count(BotActivityCounters::Counter counter, uint64 amount = 1)
    {
        BotActivityCounters::instance().Add(counter, amount);
    }

    class BotActivityPlayerScript : public PlayerScript
    {
    public:
        BotActivityPlayerScript() : PlayerScript("BotActivityPlayerScript", {
            PLAYERHOOK_ON_CREATURE_KILL,
            PLAYERHOOK_ON_PVP_KILL,
            PLAYERHOOK_ON_PLAYER_JUST_DIED,
            PLAYERHOOK_ON_SPELL_CAST,
            PLAYERHOOK_ON_GIVE_EXP,
            PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
            PLAYERHOOK_ON_LOOT_ITEM
        }) { }

        void OnPlayerCreatureKill(Player* killer, Creature* /*killed*/) override
        {
            if (IsBot(killer))
                Count(BotActivityCounters::CREATURE_KILLS);
        }

        void OnPlayerPVPKill(Player* killer, Player* /*killed*/) override
        {
            if (IsBot(killer))
                Count(BotActivityCounters::PVP_KILLS);
        }

        void OnPlayerJustDied(Player* player) override
        {
            if (IsBot(player))
                Count(BotActivityCounters::DEATHS);
        }

        void OnPlayerSpellCast(Player* player, Spell* /*spell*/, bool /*skipCheck*/) override
        {
            if (IsBot(player))
                Count(BotActivityCounters::CASTS_DONE);
        }

        void OnPlayerGiveXP(Player* player, uint32& amount, Unit* /*victim*/, uint8 /*xpSource*/) override
        {
            if (IsBot(player))
                Count(BotActivityCounters::XP, amount);
        }

        void OnPlayerCompleteQuest(Player* player, Quest const* /*quest*/) override
        {
            if (IsBot(player))
                Count(BotActivityCounters::QUESTS_DONE);
        }

        void OnPlayerLootItem(Player* player, Item* /*item*/, uint32 count, ObjectGuid /*lootGuid*/) override
        {
            if (IsBot(player))
                Count(BotActivityCounters::ITEMS_LOOTED, count);
        }
    };

    class BotActivitySpellScript : public AllSpellScript
    {
    public:
        BotActivitySpellScript() : AllSpellScript("BotActivitySpellScript", { ALLSPELLHOOK_ON_PREPARE }) { }

        void OnSpellPrepare(Spell* /*spell*/, Unit* caster, SpellInfo const* /*spellInfo*/) override
        {
            if (IsBot(caster))
                Count(BotActivityCounters::CASTS_STARTED);
        }
    };

    class BotActivityUnitScript : public UnitScript
    {
    public:
        BotActivityUnitScript() : UnitScript("BotActivityUnitScript", true, { UNITHOOK_ON_HEAL, UNITHOOK_ON_DAMAGE })
        {
        }

        void OnHeal(Unit* healer, Unit* receiver, uint32& /*gain*/) override
        {
            if (!IsBot(healer))
                return;

            Count(BotActivityCounters::HEALS_LANDED);
            if (receiver != healer && receiver && receiver->IsPlayer())
                Count(BotActivityCounters::HEALS_ON_OTHER_PLAYERS);
        }

        void OnDamage(Unit* attacker, Unit* /*victim*/, uint32& damage) override
        {
            if (damage && IsBot(attacker))
                Count(BotActivityCounters::DAMAGE_HITS);
        }
    };
}

void AddBotActivityCounterScripts()
{
    new BotActivityPlayerScript();
    new BotActivitySpellScript();
    new BotActivityUnitScript();
}
