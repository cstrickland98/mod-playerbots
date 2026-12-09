/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AllCreatureScript.h"
#include "AllSpellScript.h"
#include "MapThreadingAllowlist.h"
#include "PlayerScript.h"
#include "ScriptMgr.h"
#include "ServerScript.h"
#include "UnitScript.h"
#include <iterator>

namespace
{
    using Acore::MapThreading::AllowScope;
    using Acore::MapThreading::ScriptAllowEntry;
    using Acore::MapThreading::ScriptHookKind;

    // The module's scripts whose hooks can fire inside a colour pass (a grid task of a continent updated by several
    // threads). The core refuses more than one thread per map while a loaded script enables such a hook without a
    // certified row here or in the core's table (MapThreadingAllowlist.cpp). Hooks that fire only on the world
    // thread or in serial steps (login, logout, map update and destroy, packet receive, session update, LFG
    // proposals) need no row.
    constexpr ScriptAllowEntry PlayerbotsScriptEntries[] =
    {
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_AFTER_UPDATE, AllowScope::AnyDistance,
            "runs the bot's AI and its master's bot manager in the player's grid task; other bots are changed through "
                "PostToBot or their deferred input, world state through the world-thread processor",
            "review:PlayerbotAI::UpdateAI (a brain bot's update returns after its deferred input and bot view; its "
                "brain view is built in the map's serial step) and PlayerbotMgr::UpdateAI; mt-check MT070 guards "
                "other bots' AI use",
            "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_CREATURE_KILL_CREDIT, AllowScope::Self,
            "copies the group's member GUIDs under the group lock and queues the guild kill-task check for the world "
                "thread",
            "review:GuildTaskMgr::CheckKillTask uses LockedMembers and PlayerbotWorldThreadProcessor::QueueOperation",
            "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_BEFORE_PETITION_SIGN, AllowScope::Self,
            "changes only the hook's own flag; reads whether the player is a bot",
            "review:OnPlayerBeforePetitionSign", "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_BEFORE_CRITERIA_PROGRESS, AllowScope::Self,
            "not overridden: the base hook does nothing",
            "review:PlayerbotsPlayerScript has no OnPlayerBeforeCriteriaProgress", "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_BEFORE_ACHI_COMPLETE, AllowScope::Self,
            "reads whether the player is a random or addclass bot, sets the world thread writes between map updates",
            "review:OnPlayerBeforeAchievementComplete; RandomPlayerbotMgr::IsRandomBot and IsAddclassBot only read",
            "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT,
            AllowScope::AnyDistance,
            "hands a whisper to the receiving bot, which queues it when the running task may not change that bot",
            "review:PlayerbotAI::HandleCommand defers to the bot's update when CanChange(bot) is false",
            "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_GIVE_EXP, AllowScope::Self,
            "scales the bot's own experience; reads the group's member GUIDs under the group lock and whether each "
                "member has a client",
            "review:OnPlayerGiveXP uses LockedMembers and reads WorldSession::IsHeadless only", "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_BEFORE_TELEPORT, AllowScope::Self,
            "does nothing: the body only returns true",
            "review:OnPlayerBeforeTeleport", "b0bbf53d" },
        { "PlayerbotsPlayerScript", ScriptHookKind::Player, PLAYERHOOK_CAN_UPDATE_OWN_VISIBILITY_ON_RELOCATION,
            AllowScope::Self,
            "reads and writes the visibility timestamp of the player's own bot AI; a brain bot always passes",
            "review:OnPlayerCanUpdateOwnVisibilityOnRelocation reads only the AI's atomic brain pointer", "b0bbf53d" },
        { "RandomBotLevelPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_LEVEL_CHANGED, AllowScope::Self,
            "queues the level reset of the bot for the world thread, by GUID",
            "review:RandomBotLevelMgr::OnBotLevelChanged queues BotLevelResetOperation", "b0bbf53d" },

        // Bot activity counters (BotActivityCounters.cpp): each hook reads whether the players it is given have a
        // client, a flag set when their session is created, and adds to a relaxed atomic counter
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_CREATURE_KILL, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_PVP_KILL, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_PLAYER_JUST_DIED, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_SPELL_CAST, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_GIVE_EXP, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityPlayerScript", ScriptHookKind::Player, PLAYERHOOK_ON_LOOT_ITEM, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivitySpellScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityUnitScript", ScriptHookKind::Unit, UNITHOOK_ON_HEAL, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },
        { "BotActivityUnitScript", ScriptHookKind::Unit, UNITHOOK_ON_DAMAGE, AllowScope::Self,
            "counts the event in an atomic; reads only the session's headless flag",
            "review:BotActivityCounters.cpp", "f045501d" },

        { "PlayerbotsServerScript", ScriptHookKind::Server, SERVERHOOK_ON_PACKET_SENT, AllowScope::AnyDistance,
            "hands a packet sent to a bot or a master to the bots, which queue it under a lock when the running task "
                "may not change them; copies a brain session's packet into that bot's out buffer under its slot mutex",
            "review:PlayerbotAI::HandleBotOutgoingPacket defers when CanChange(bot) is false; "
                "PacketHandlingHelper::AddPacket locks its queue; BrainMgr::Tap takes one leaf slot mutex and touches "
                "no game object", "b0bbf53d" },

        // Raid helpers: each acts only on its encounter's spells or creatures and returns early on maps that are not
        // instances, and instance maps never update in colour passes
        { "IccPutricideListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "b0bbf53d" },
        { "IccRotfaceListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "b0bbf53d" },
        { "IccLichKingListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellPrepare returns unless the map is instanceable", "b0bbf53d" },
        { "MagtheridonSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:HandleQuake and HandleBlastNova return unless the map is instanceable", "b0bbf53d" },
        { "LeotherasWhirlwindSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "b0bbf53d" },
        { "LadyVashjToxicSporesSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "b0bbf53d" },
        { "VoidReaverArcaneOrbSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST, AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "b0bbf53d" },
        { "AnetheronInfernoSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE, AllowScope::Self,
            "outside instance maps it only compares the spell id and reads the spell's target",
            "review:OnSpellPrepare returns unless the target's map is instanceable", "b0bbf53d" },
        { "ArchimondeAirBurstSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE,
            AllowScope::Self,
            "outside instance maps it only compares the spell id",
            "review:OnSpellPrepare returns unless the map is instanceable", "b0bbf53d" },
        { "SupremusVolcanicEruptionSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST,
            AllowScope::Self, "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "0252b109" },
        { "ReliquaryOfSoulsRuneShieldSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST,
            AllowScope::Self, "outside instance maps it only compares the spell id",
            "review:OnSpellCast returns unless the map is instanceable", "0252b109" },
        { "IllidariCouncilCircleOfHealingSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE,
            AllowScope::Self, "outside instance maps it only compares the spell id and the caster's entry",
            "review:OnSpellPrepare returns unless the map is instanceable", "0252b109" },
        { "IllidanStormrageDemonTransformSpellListenerScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_CAST,
            AllowScope::Self, "outside instance maps it only compares the spell id and the caster's entry",
            "review:OnSpellCast returns unless the map is instanceable", "0252b109" },
        { "TwinTeleportBotScript", ScriptHookKind::AllSpell, ALLSPELLHOOK_ON_PREPARE, AllowScope::Self,
            "outside Ahn'Qiraj Temple, an instance map, it only compares the spell id and the caster's map id",
            "review:OnSpellPrepare returns unless GetMapId() is AQ40_MAP_ID", "0252b109" },
        { "IccBossStateResetScript", ScriptHookKind::AllCreature, ALLCREATUREHOOK_ON_ALL_CREATURE_UPDATE,
            AllowScope::Self,
            "outside Icecrown Citadel, an instance map, it only compares the creature's map id",
            "review:OnAllCreatureUpdate returns unless GetMapId() is ICC_MAP_ID", "b0bbf53d" },
        { "RsHalionRootScript", ScriptHookKind::AllCreature, ALLCREATUREHOOK_ON_ALL_CREATURE_UPDATE, AllowScope::Self,
            "outside the Ruby Sanctum, an instance map, it only compares the creature's map id",
            "review:OnAllCreatureUpdate returns unless GetMapId() is RS_MAP_RUBY_SANCTUM", "b0bbf53d" },
        { "ArchimondeDoomfireTrailCreatureScript", ScriptHookKind::AllCreature, ALLCREATUREHOOK_ON_ALL_CREATURE_UPDATE,
            AllowScope::Self,
            "outside instance maps it only compares the creature's entry",
            "review:OnAllCreatureUpdate returns unless the map is instanceable", "b0bbf53d" },
        { "MagtheridonDebrisDynamicObjectScript", ScriptHookKind::DynamicObject, Acore::MapThreading::ALL_SCRIPT_HOOKS,
            AllowScope::Self,
            "outside instance maps it only compares the dynamic object's spell id",
            "review:OnUpdate returns unless the map is instanceable", "b0bbf53d" },
    };
}

// Registered while the module's scripts load, before ScriptMgr::LoadDatabase checks the loaded scripts
void AddPlayerbotsMapThreadingAllowlist()
{
    sScriptMgr->AddMapThreadingScriptAllowTable(PlayerbotsScriptEntries, std::size(PlayerbotsScriptEntries));
}
