/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ACCEPTINVITATIONACTION_H
#define PLAYERBOTS_ACCEPTINVITATIONACTION_H

#include "Action.h"
#include "UseMeetingStoneAction.h"

class PlayerbotAI;

class AcceptInvitationAction : public SummonAction
{
public:
    AcceptInvitationAction(PlayerbotAI* botAI) : SummonAction(botAI, "accept invitation") {}

    bool Execute(Event event) override;
    // The rest of the accept, in the bot's update after it joined the inviter's group on the world thread
    void OnJoined(ObjectGuid inviterGuid);
};

#endif
