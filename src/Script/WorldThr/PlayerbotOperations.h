/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTOPERATIONS_H
#define PLAYERBOTS_PLAYERBOTOPERATIONS_H

#include "ArenaTeamMgr.h"
#include "ChannelMgr.h"
#include "Group.h"
#include "GroupMgr.h"
#include "GuildMgr.h"
#include "GuildTaskMgr.h"
#include "MapThreading.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "PlayerbotOperation.h"
#include "PlayerbotRepository.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "Random.h"
#include "RandomBotLevelMgr.h"
#include "RandomPlayerbotFactory.h"
#include "RandomPlayerbotMgr.h"
#include "TravelNode.h"
#include "UseMeetingStoneAction.h"
#include "WorldSession.h"
#include "WorldSessionMgr.h"
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Group invite operation
class GroupInviteOperation : public PlayerbotOperation
{
public:
    GroupInviteOperation(ObjectGuid botGuid, ObjectGuid targetGuid)
        : m_botGuid(botGuid), m_targetGuid(targetGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);

        if (!bot || !target)
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Bot or target not found");
            return false;
        }

        // Check if target is already in a group
        if (target->GetGroup())
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Target {} is already in a group", target->GetName());
            return false;
        }

        Group* group = bot->GetGroup();

        // Create group if bot doesn't have one
        if (!group)
        {
            group = new Group;
            if (!group->Create(bot))
            {
                Acore::MapThreading::DeferDelete(group);
                LOG_ERROR("playerbots", "GroupInviteOperation: Failed to create group for bot {}", bot->GetName());
                return false;
            }
            sGroupMgr->AddGroup(group);
            LOG_DEBUG("playerbots", "GroupInviteOperation: Created new group for bot {}", bot->GetName());
        }

        // Convert to raid if needed (more than 5 members)
        if (!group->isRaidGroup() && group->GetMembersCount() >= 5)
        {
            group->ConvertToRaid();
            LOG_DEBUG("playerbots", "GroupInviteOperation: Converted group to raid");
        }

        // Add member to group
        if (group->AddMember(target))
        {
            LOG_DEBUG("playerbots", "GroupInviteOperation: Successfully added {} to group", target->GetName());
            if (sPlayerbotAIConfig.SummonWhenGroup && target->GetDistance(bot) > sPlayerbotAIConfig.SightDistance)
            {
                PlayerbotAI* targetAI = sPlayerbotsMgr.GetPlayerbotAI(target);
                if (targetAI)
                {
                    SummonAction summonAction(targetAI, "group summon");
                    summonAction.Teleport(bot, target, true);
                }
            }
            return true;
        }
        else
        {
            LOG_ERROR("playerbots", "GroupInviteOperation: Failed to add {} to group", target->GetName());
            return false;
        }
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }  // High priority (player-facing)

    std::string GetName() const override { return "GroupInvite"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        // Check if bot still exists and is online
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);
        return bot && target;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_targetGuid;
};

// Group invite through the inviter's session handler, for an inviter or invitee another map thread may be updating
class GroupInviteOpcodeOperation : public PlayerbotOperation
{
public:
    GroupInviteOpcodeOperation(ObjectGuid inviterGuid, ObjectGuid targetGuid)
        : m_inviterGuid(inviterGuid), m_targetGuid(targetGuid)
    {
    }

    bool Execute() override
    {
        Player* inviter = ObjectAccessor::FindPlayer(m_inviterGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);
        if (!inviter || !target || !inviter->GetSession())
            return false;

        WorldPacket p;
        uint32 rolesMask = 0;
        p << target->GetName();
        p << rolesMask;
        inviter->GetSession()->HandleGroupInviteOpcode(p);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_inviterGuid; }
    uint32 GetPriority() const override { return 50; }
    std::string GetName() const override { return "GroupInviteOpcode"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        return ObjectAccessor::FindPlayer(m_inviterGuid) && ObjectAccessor::FindPlayer(m_targetGuid);
    }

private:
    ObjectGuid m_inviterGuid;
    ObjectGuid m_targetGuid;
};

// Group accept through the bot's session handler: the handler may create the leader's group and writes every member
// wherever it stands. When the bot joined the inviter's group, onJoined runs at the start of the bot's next update.
class GroupAcceptOperation : public PlayerbotOperation
{
public:
    GroupAcceptOperation(ObjectGuid botGuid, ObjectGuid inviterGuid, std::function<void(PlayerbotAI*)> onJoined)
        : m_botGuid(botGuid), m_inviterGuid(inviterGuid), m_onJoined(std::move(onJoined))
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Group* invite = bot ? bot->GetGroupInvite() : nullptr;
        if (!bot || !bot->GetSession() || !invite || invite->GetLeaderGUID() != m_inviterGuid)
            return false;

        WorldPacket p;
        uint32 rolesMask = 0;
        p << rolesMask;
        // mt-check: allow MT050 world-thread operation: no map is updating
        bot->GetSession()->HandleGroupAcceptOpcode(p);

        Group* group = bot->GetGroup();
        if (!group || !group->IsMember(m_inviterGuid))
            return false;

        PlayerbotAI::PostToBotNextUpdate(bot, std::move(m_onJoined));
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 50; }
    std::string GetName() const override { return "GroupAccept"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid); }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_inviterGuid;
    std::function<void(PlayerbotAI*)> m_onJoined;
};

// Guild charter turn-in through the bot's session handler: creating the guild writes the guild store and adds every
// signer, wherever it stands. A bot that founded its guild then gets an emblem and lets veterans invite.
class GuildTurnInPetitionOperation : public PlayerbotOperation
{
public:
    GuildTurnInPetitionOperation(ObjectGuid botGuid, ObjectGuid petitionGuid)
        : m_botGuid(botGuid), m_petitionGuid(petitionGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot || !bot->GetSession() || bot->GetGuildId())
            return false;

        WorldPacket data(CMSG_TURN_IN_PETITION, 8);
        data << m_petitionGuid;
        // mt-check: allow MT050 world-thread operation: no map is updating
        bot->GetSession()->HandleTurnInPetitionOpcode(data);

        Guild* guild = bot->GetGuildId() ? sGuildMgr->GetGuildById(bot->GetGuildId()) : nullptr;
        if (!guild)
            return false;

        // Guild::HandleSetEmblem charges EMBLEM_PRICE (10 gold): top the bot up to it
        static constexpr uint32 REQUIRED = 10 * GOLD;
        uint32 const have = bot->GetMoney();
        if (have < REQUIRED)
            bot->ModifyMoney(int32(REQUIRED - have));

        uint32 const bg = urand(0, 51);
        uint32 const bc = urand(0, 17);
        uint32 const cl = urand(0, 17);
        uint32 const br = urand(0, 7);
        uint32 const st = urand(0, 180);
        EmblemInfo emblemInfo(st, cl, br, bc, bg);
        guild->HandleSetEmblem(emblemInfo);

        // LANG_GUILD_VETERAN -> can invite
        guild->HandleSetRankInfo(2, {}, GR_RIGHT_GCHATLISTEN | GR_RIGHT_GCHATSPEAK | GR_RIGHT_INVITE);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    std::string GetName() const override { return "GuildTurnInPetition"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid); }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_petitionGuid;
};

// Remove member from group
class GroupRemoveMemberOperation : public PlayerbotOperation
{
public:
    GroupRemoveMemberOperation(ObjectGuid botGuid, ObjectGuid targetGuid)
        : m_botGuid(botGuid), m_targetGuid(targetGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* target = ObjectAccessor::FindPlayer(m_targetGuid);

        if (!bot || !target)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Bot is not in a group");
            return false;
        }

        if (!group->IsMember(target->GetGUID()))
        {
            LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Target is not in bot's group");
            return false;
        }

        group->RemoveMember(target->GetGUID());
        LOG_DEBUG("playerbots", "GroupRemoveMemberOperation: Removed {} from group", target->GetName());
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupRemoveMember"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        return bot != nullptr;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_targetGuid;
};

// Convert group to raid
class GroupConvertToRaidOperation : public PlayerbotOperation
{
public:
    GroupConvertToRaidOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Bot is not in a group");
            return false;
        }

        if (group->isRaidGroup())
        {
            LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Group is already a raid");
            return true;  // Success - already in desired state
        }

        group->ConvertToRaid();
        LOG_DEBUG("playerbots", "GroupConvertToRaidOperation: Converted group to raid");
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupConvertToRaid"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        return bot != nullptr;
    }

private:
    ObjectGuid m_botGuid;
};

// Set group leader
class GroupSetLeaderOperation : public PlayerbotOperation
{
public:
    GroupSetLeaderOperation(ObjectGuid botGuid, ObjectGuid newLeaderGuid)
        : m_botGuid(botGuid), m_newLeaderGuid(newLeaderGuid)
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* newLeader = ObjectAccessor::FindPlayer(m_newLeaderGuid);

        if (!bot || !newLeader)
            return false;

        Group* group = bot->GetGroup();
        if (!group)
        {
            LOG_DEBUG("playerbots", "GroupSetLeaderOperation: Bot is not in a group");
            return false;
        }

        if (!group->IsMember(newLeader->GetGUID()))
        {
            LOG_DEBUG("playerbots", "GroupSetLeaderOperation: New leader is not in the group");
            return false;
        }

        group->ChangeLeader(newLeader->GetGUID());
        group->SendUpdate();
        LOG_DEBUG("playerbots", "GroupSetLeaderOperation: Changed leader to {}", newLeader->GetName());
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }

    std::string GetName() const override { return "GroupSetLeader"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* newLeader = ObjectAccessor::FindPlayer(m_newLeaderGuid);
        return bot && newLeader;
    }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_newLeaderGuid;
};

// Form a rated arena group around the team captain and queue it; group create/disband runs only here
class ArenaGroupFormationOperation : public PlayerbotOperation
{
public:
    ArenaGroupFormationOperation(ObjectGuid leaderGuid, std::vector<ObjectGuid> memberGuids, uint32 arenaTeamId,
                                 ObjectGuid battleMasterGuid)
        : m_leaderGuid(leaderGuid), m_memberGuids(std::move(memberGuids)), m_arenaTeamId(arenaTeamId),
          m_battleMasterGuid(battleMasterGuid)
    {
    }

    bool Execute() override
    {
        Player* leader = ObjectAccessor::FindPlayer(m_leaderGuid);
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(m_arenaTeamId);
        if (!leader || !team || team->GetCaptain() != m_leaderGuid)
            return false;

        if (leader->InBattleground() || leader->InBattlegroundQueue() || leader->IsInCombat())
            return false;

        uint32 const teamSize = team->GetType();

        // state may have changed since the map thread picked these members
        std::vector<ObjectGuid> readyMembers;
        for (ObjectGuid const& memberGuid : m_memberGuids)
        {
            Player* member = ObjectAccessor::FindPlayer(memberGuid);
            if (!member || memberGuid == m_leaderGuid || !team->IsMember(memberGuid))
                continue;

            if (member->InBattleground() || member->InBattlegroundQueue() || member->IsInCombat())
                continue;

            PlayerbotAI* memberBotAI = PlayerbotsMgr::instance().GetPlayerbotAI(member);
            if (!memberBotAI)
                continue;

            if (Group* memberGroup = member->GetGroup())
                memberGroup->RemoveMember(memberGuid);

            memberBotAI->Reset();
            readyMembers.push_back(memberGuid);
        }

        if (readyMembers.size() + 1 < teamSize)
        {
            LOG_INFO("playerbots", "Team #{} <{}> has not enough members for match", team->GetId(), team->GetName());
            return false;
        }

        if (Group* leaderGroup = leader->GetGroup())
            leaderGroup->Disband(true);

        Group* group = new Group();
        if (!group->Create(leader))
        {
            Acore::MapThreading::DeferDelete(group);
            LOG_INFO("playerbots", "Team #{} <{}>: Can't create group for arena queue", team->GetId(),
                     team->GetName());
            return false;
        }

        sGroupMgr->AddGroup(group);
        LOG_INFO("playerbots", "Bot {} <{}>: Leader of <{}>", leader->GetGUID().ToString(), leader->GetName(),
                 team->GetName());

        for (ObjectGuid const& memberGuid : readyMembers)
        {
            if (group->GetMembersCount() >= teamSize)
                break;

            Player* member = ObjectAccessor::FindPlayer(memberGuid);
            if (!member || !group->AddMember(member))
                continue;

            member->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
            member->TeleportTo(leader->GetMapId(), leader->GetPositionX(), leader->GetPositionY(),
                               leader->GetPositionZ(), 0);

            LOG_INFO("playerbots", "Bot {} <{}>: Member of <{}>", member->GetGUID().ToString(), member->GetName(),
                     team->GetName());
        }

        if (group->GetMembersCount() < teamSize)
        {
            LOG_INFO("playerbots", "Team #{} <{}> Group is not ready for match (not enough members)", team->GetId(),
                     team->GetName());
            group->Disband();
            return false;
        }

        LOG_INFO("playerbots", "Team #{} <{}> Group is ready for match", team->GetId(), team->GetName());

        WorldPacket* packet = new WorldPacket(CMSG_BATTLEMASTER_JOIN_ARENA, 20);
        *packet << m_battleMasterGuid << ArenaTeam::GetSlotByType(teamSize) << uint8(1) << uint8(1);
        leader->GetSession()->QueuePacket(packet);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_leaderGuid; }

    uint32 GetPriority() const override { return 60; }  // Very high priority (arena/BG operations)

    std::string GetName() const override { return "ArenaGroupFormation"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_leaderGuid) != nullptr; }

private:
    ObjectGuid m_leaderGuid;
    std::vector<ObjectGuid> m_memberGuids;
    uint32 m_arenaTeamId;
    ObjectGuid m_battleMasterGuid;
};

// Bot logout group cleanup operation
class BotLogoutGroupCleanupOperation : public PlayerbotOperation
{
public:
    BotLogoutGroupCleanupOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(bot);
        if (!botAI)
            return false;

        Group* group = bot->GetGroup();
        if (group && !bot->InBattleground() && !bot->InBattlegroundQueue() && IsRealPlayer(botAI->GetMaster()))
            PlayerbotRepository::instance().Save(botAI);

        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 70; }
    std::string GetName() const override { return "BotLogoutGroupCleanup"; }
    bool AllowedForBrainBot() const override { return true; }  // MD-13: part of a brain bot's login and logout

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        return bot != nullptr;
    }

private:
    ObjectGuid m_botGuid;
};

// Logout requested from the bot's own update: removing a player from its map, and from a master's holder
// that bots on other maps share, is only safe outside map updates
class BotLogoutOperation : public PlayerbotOperation
{
public:
    BotLogoutOperation(ObjectGuid botGuid, ObjectGuid masterGuid) : m_botGuid(botGuid), m_masterGuid(masterGuid) {}

    bool Execute() override
    {
        if (!ObjectAccessor::FindConnectedPlayer(m_botGuid))
            return false;

        PlayerbotHolder* holder = nullptr;
        if (Player* master = ObjectAccessor::FindConnectedPlayer(m_masterGuid))
            holder = PlayerbotsMgr::instance().GetPlayerbotMgr(master);

        if (!holder)
            holder = &RandomPlayerbotMgr::instance();

        holder->LogoutPlayerBot(m_botGuid);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 70; }
    std::string GetName() const override { return "BotLogout"; }
    bool AllowedForBrainBot() const override { return true; }  // MD-13: part of a brain bot's login and logout
    bool MustHappen() const override { return true; }
    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_masterGuid;
};

// Logs out or cancels the logout of a master's bots, which may be anywhere, when the master's thread asks
class MasterBotsLogoutOperation : public PlayerbotOperation
{
public:
    MasterBotsLogoutOperation(ObjectGuid masterGuid, bool cancel) : m_masterGuid(masterGuid), m_cancel(cancel) {}

    bool Execute() override
    {
        Player* master = ObjectAccessor::FindConnectedPlayer(m_masterGuid);
        PlayerbotMgr* mgr = master ? PlayerbotsMgr::instance().GetPlayerbotMgr(master) : nullptr;
        if (!mgr)
            return false;

        if (m_cancel)
            mgr->CancelLogout();
        else
            mgr->LogoutAllBots();

        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_masterGuid; }
    uint32 GetPriority() const override { return 70; }
    std::string GetName() const override { return "MasterBotsLogout"; }
    bool MustHappen() const override { return true; }
    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_masterGuid) != nullptr; }

private:
    ObjectGuid m_masterGuid;
    bool m_cancel;
};

// Logs in an offline arena team member for its captain (map threads queue it)
class AddPlayerBotOperation : public PlayerbotOperation
{
public:
    explicit AddPlayerBotOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        sRandomPlayerbotMgr.LoginArenaTeamMember(m_botGuid);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    uint32 GetPriority() const override { return 50; }  // High priority

    std::string GetName() const override { return "AddPlayerBot"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override
    {
        return !ObjectAccessor::FindConnectedPlayer(m_botGuid);
    }

private:
    ObjectGuid m_botGuid;
};

class OnBotLoginOperation : public PlayerbotOperation
{
public:
    OnBotLoginOperation(ObjectGuid botGuid, uint32 masterAccountId)
        : m_botGuid(botGuid), m_masterAccountId(masterAccountId)
    {
    }

    bool Execute() override
    {
        // find and verify bot still exists
        Player* bot = ObjectAccessor::FindConnectedPlayer(m_botGuid);
        if (!bot)
            return false;

        PlayerbotHolder* holder = &RandomPlayerbotMgr::instance();
        if (m_masterAccountId)
        {
            WorldSession* masterSession = sWorldSessionMgr->FindSession(m_masterAccountId);
            Player* masterPlayer = masterSession ? masterSession->GetPlayer() : nullptr;
            if (masterPlayer)
                holder = PlayerbotsMgr::instance().GetPlayerbotMgr(masterPlayer);
        }

        if (!holder)
            return false;

        holder->OnBotLogin(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 100; }
    std::string GetName() const override { return "OnBotLogin"; }
    bool AllowedForBrainBot() const override { return true; }  // MD-13: part of a brain bot's login and logout

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindConnectedPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    uint32 m_masterAccountId = 0;
};

class ArenaTeamAssignOperation : public PlayerbotOperation
{
public:
    explicit ArenaTeamAssignOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        RandomPlayerbotFactory::AssignBotToArenaTeamInternal(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "ArenaTeamAssign"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
};

// Drop a bot that has left its captain's arena bracket: the team can't queue with it
class ArenaTeamDropMemberOperation : public PlayerbotOperation
{
public:
    ArenaTeamDropMemberOperation(uint32 arenaTeamId, ObjectGuid botGuid)
        : m_arenaTeamId(arenaTeamId), m_botGuid(botGuid)
    {
    }

    bool Execute() override
    {
        ArenaTeam* team = sArenaTeamMgr->GetArenaTeamById(m_arenaTeamId);
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        Player* captain = team ? ObjectAccessor::FindPlayer(team->GetCaptain()) : nullptr;
        if (!bot || !captain || captain == bot || !team->IsMember(m_botGuid))
            return false;

        // levels can change before this runs
        if (RandomPlayerbotFactory::SameArenaBracket(bot->GetLevel(), captain->GetLevel()))
            return false;

        team->DelMember(m_botGuid, true);
        RandomPlayerbotFactory::AssignBotToArenaTeam(bot);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }

    std::string GetName() const override { return "ArenaTeamDropMember"; }

    bool MustHappen() const override { return true; }

    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    uint32 m_arenaTeamId;
    ObjectGuid m_botGuid;
};

// A group loot vote; the vote that completes a roll stores the item on a winner that may be on another map
class LootRollVoteOperation : public PlayerbotOperation
{
public:
    LootRollVoteOperation(ObjectGuid botGuid, ObjectGuid groupGuid, ObjectGuid rollGuid, uint8 vote)
        : m_botGuid(botGuid), m_groupGuid(groupGuid), m_rollGuid(rollGuid), m_vote(vote)
    {
    }

    bool Execute() override
    {
        Group* group = sGroupMgr->GetGroupByGUID(m_groupGuid.GetCounter());
        if (!group)
            return false;

        std::lock_guard<Group::LockType> groupGuard(group->GetLock());

        // the action can queue the same vote again before this runs, and a second count would be added to the totals
        bool pending = false;
        for (Roll const* roll : group->GetRolls())
        {
            if (roll->itemGUID != m_rollGuid || !roll->isValid())
                continue;

            auto const vote = roll->playerVote.find(m_botGuid);
            pending = vote != roll->playerVote.end() && vote->second == NOT_EMITED_YET;
            break;
        }

        if (!pending)
            return false;

        group->CountRollVote(m_botGuid, m_rollGuid, m_vote);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    uint32 GetPriority() const override { return 50; }
    std::string GetName() const override { return "LootRollVote"; }
    bool MustHappen() const override { return true; }
    bool IsValid() const override { return sGroupMgr->GetGroupByGUID(m_groupGuid.GetCounter()) != nullptr; }

private:
    ObjectGuid m_botGuid;
    ObjectGuid m_groupGuid;
    ObjectGuid m_rollGuid;
    uint8 m_vote;
};

// Random bot upkeep (revive, randomize, refresh, teleport, leave group) asked for from the bot's own update
class ProcessRandomBotOperation : public PlayerbotOperation
{
public:
    explicit ProcessRandomBotOperation(ObjectGuid botGuid) : m_botGuid(botGuid) {}
    ~ProcessRandomBotOperation() override
    {
        if (m_registered)
        {
            std::lock_guard<std::mutex> lock(PendingMutex());
            Pending().erase(m_botGuid);
        }
    }

    // Queues the bot's update unless one is still waiting, so a backlog does not fill with copies
    static bool Queue(ObjectGuid botGuid)
    {
        {
            std::lock_guard<std::mutex> lock(PendingMutex());
            if (!Pending().insert(botGuid).second)
                return true;
        }

        auto operation = std::make_unique<ProcessRandomBotOperation>(botGuid);
        operation->m_registered = true;
        return PlayerbotWorldThreadProcessor::instance().QueueOperation(std::move(operation));
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot || !sRandomPlayerbotMgr.IsRandomBot(bot))
            return false;

        return sRandomPlayerbotMgr.ProcessBot(bot);
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    std::string GetName() const override { return "ProcessRandomBot"; }
    bool MustHappen() const override { return true; }
    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    // Never freed: the processor's destructor frees queued operations during static destruction
    static std::mutex& PendingMutex()
    {
        static std::mutex* mutex = new std::mutex();
        return *mutex;
    }

    static std::unordered_set<ObjectGuid>& Pending()
    {
        static std::unordered_set<ObjectGuid>* pending = new std::unordered_set<ObjectGuid>();
        return *pending;
    }

    ObjectGuid m_botGuid;
    bool m_registered = false;
};

// Level reset or skip after a natural level up, which GiveLevel reports on the map thread
class BotLevelResetOperation : public PlayerbotOperation
{
public:
    BotLevelResetOperation(ObjectGuid botGuid, uint8 newLevel) : m_botGuid(botGuid), m_newLevel(newLevel) {}

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        // a later level change queued its own decision
        if (!bot || bot->GetLevel() != m_newLevel)
            return false;

        RandomBotLevelMgr::instance().ApplyLevelChangeReset(bot, m_newLevel);
        return true;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    std::string GetName() const override { return "BotLevelReset"; }
    bool MustHappen() const override { return true; }
    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    uint8 m_newLevel;
};

// A command server request; the connection thread waits on the promise, so it is answered even when dropped
class RemoteCommandOperation : public PlayerbotOperation
{
public:
    RemoteCommandOperation(std::string request, std::shared_ptr<std::promise<std::string>> response)
        : m_request(std::move(request)), m_response(std::move(response))
    {
    }

    ~RemoteCommandOperation() override
    {
        if (!m_answered)
            m_response->set_value("error: command was not processed");
    }

    bool Execute() override
    {
        std::string result = sRandomPlayerbotMgr.HandleRemoteCommandInternal(m_request);
        m_response->set_value(std::move(result));
        m_answered = true;
        return true;
    }

    uint32 GetPriority() const override { return 50; }
    std::string GetName() const override { return "RemoteCommand"; }
    bool MustHappen() const override { return true; }

private:
    std::string m_request;
    std::shared_ptr<std::promise<std::string>> m_response;
    bool m_answered = false;
};

// Rebuilds the travel node graph, which bots read during map updates
class TravelNodeReloadOperation : public PlayerbotOperation
{
public:
    bool Execute() override
    {
        TravelNodeMap::instance().removeNodes();
        TravelNodeMap::instance().loadNodeStore();
        return true;
    }

    std::string GetName() const override { return "TravelNodeReload"; }
    bool MustHappen() const override { return true; }
};

// Guild kill task check for the killer's group, reported by kill credit on the map thread
class GuildKillTaskOperation : public PlayerbotOperation
{
public:
    GuildKillTaskOperation(std::vector<ObjectGuid> memberGuids, uint32 creatureEntry)
        : m_memberGuids(std::move(memberGuids)), m_creatureEntry(creatureEntry)
    {
    }

    bool Execute() override
    {
        for (ObjectGuid const& memberGuid : m_memberGuids)
            if (Player* member = ObjectAccessor::FindPlayer(memberGuid))
                GuildTaskMgr::instance().CheckKillTaskInternal(member, m_creatureEntry);

        return true;
    }

    ObjectGuid GetBotGuid() const override
    {
        return m_memberGuids.empty() ? ObjectGuid::Empty : m_memberGuids.front();
    }
    std::string GetName() const override { return "GuildKillTask"; }
    bool MustHappen() const override { return true; }

private:
    std::vector<ObjectGuid> m_memberGuids;
    uint32 m_creatureEntry;
};

// Bot message to a chat channel; channel member lists change on the world thread and in zone updates under a lock
class ChannelSayOperation : public PlayerbotOperation
{
public:
    ChannelSayOperation(ObjectGuid botGuid, ChatChannelId chanId, std::string zoneName, std::string msg)
        : m_botGuid(botGuid), m_chanId(chanId), m_zoneName(std::move(zoneName)), m_msg(std::move(msg))
    {
    }

    bool Execute() override
    {
        Player* bot = ObjectAccessor::FindPlayer(m_botGuid);
        if (!bot)
            return false;

        ChannelMgr* cMgr = ChannelMgr::forTeam(bot->GetTeamId());
        if (!cMgr)
            return false;

        bool const anyZone =
            m_chanId == ChatChannelId::LOOKING_FOR_GROUP || m_chanId == ChatChannelId::WORLD_DEFENSE;
        for (auto const& [key, channel] : cMgr->GetChannels())
        {
            if (!channel || channel->GetChannelId() != m_chanId || channel->GetName().empty())
                continue;

            if (!anyZone && channel->GetName().find(m_zoneName) == std::string::npos)
                continue;

            channel->Say(m_botGuid, m_msg.c_str(), LANG_UNIVERSAL);
            return true;
        }

        return false;
    }

    ObjectGuid GetBotGuid() const override { return m_botGuid; }
    std::string GetName() const override { return "ChannelSay"; }
    bool IsValid() const override { return ObjectAccessor::FindPlayer(m_botGuid) != nullptr; }

private:
    ObjectGuid m_botGuid;
    ChatChannelId m_chanId;
    std::string m_zoneName;
    std::string m_msg;
};

#endif
