/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AcceptInvitationAction.h"
#include "Event.h"
#include "ObjectAccessor.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperations.h"
#include "PlayerbotSecurity.h"
#include "PlayerbotTextMgr.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "WorldPacket.h"

bool AcceptInvitationAction::Execute(Event /*event*/)
{
    Group* grp = bot->GetGroupInvite();
    if (!grp)
        return false;
    Player* inviter = ObjectAccessor::FindPlayer(grp->GetLeaderGUID());
    if (!inviter)
        return false;

    if (!botAI->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, false, inviter))
    {
        // The handler uninvites (may delete or disband the group) and notifies the leader
        bot->GetSession()->QueuePacket(new WorldPacket(CMSG_GROUP_DECLINE, 0));
        return false;
    }

    if (bot->isAFK() && !IsSelfBot(bot))
        bot->ToggleAFK();

    // The handler may create the leader's group and writes every member wherever it stands, so it runs on the world
    // thread; the bot settles into the group in its next update
    ObjectGuid const inviterGuid = inviter->GetGUID();
    return PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<GroupAcceptOperation>(
        bot->GetGUID(), inviterGuid,
        [inviterGuid](PlayerbotAI* joinedAI)
        {
            Action* action = joinedAI->GetAiObjectContext()->GetAction("accept invitation");
            if (AcceptInvitationAction* accept = dynamic_cast<AcceptInvitationAction*>(action))
                accept->OnJoined(inviterGuid);
        }));
}

void AcceptInvitationAction::OnJoined(ObjectGuid inviterGuid)
{
    Player* inviter = ObjectAccessor::FindPlayer(inviterGuid);
    if (!inviter || !bot->GetGroup() || !bot->GetGroup()->IsMember(inviterGuid))
        return;

    if (sRandomPlayerbotMgr.IsRandomBot(bot))
        botAI->SetMaster(inviter);
    // else
    // PlayerbotRepository::instance().Save(botAI);

    botAI->ResetStrategies();
    botAI->ChangeStrategy("+follow,-lfg,-bg", BOT_STATE_NON_COMBAT);
    botAI->Reset();

    botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault("hello", "Hello", {}));

    if (sPlayerbotAIConfig.SummonWhenGroup && bot->GetDistance(inviter) > sPlayerbotAIConfig.SightDistance)
    {
        Teleport(inviter, bot, true);
    }
}
