/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ShareQuestAction.h"
#include "Event.h"
#include "ObjectAccessor.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"

bool ShareQuestAction::Execute(Event event)
{
    std::string const link = event.getParam();
    if (!GetMaster())
        return false;

    PlayerbotChatHandler handler(GetMaster());
    uint32 entry = handler.extractQuestId(link);
    if (!entry)
        return false;

    Quest const* quest = sObjectMgr->GetQuestTemplate(entry);
    if (!quest)
        return false;

    // remove all quest entries for 'entry' from quest log
    for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 logQuest = bot->GetQuestSlotQuestId(slot);
        if (logQuest == entry)
        {
            WorldPacket* packet = new WorldPacket(CMSG_PUSHQUESTTOPARTY, 4);
            *packet << entry;
            bot->GetSession()->QueuePacket(packet);
            botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "quest_shared", "Quest shared", {}));
            return true;
        }
    }

    return false;
}

bool AutoShareQuestAction::Execute(Event /*event*/)
{
    bool shared = false;

    for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 logQuest = bot->GetQuestSlotQuestId(slot);
        Quest const* quest = sObjectMgr->GetQuestTemplate(logQuest);

        if (!quest)
            continue;

        bool partyNeedsQuest = false;

        {
            // members are handed a quest packet: walk a copy of the member list, not the locked group
            for (ObjectGuid const& memberGuid : bot->GetGroup()->LockedMembers())
            {
                Player* player = ObjectAccessor::FindConnectedPlayer(memberGuid);

                if (!player || player == bot || !player->IsInWorld() || !botAI->IsSafe(player)) // skip self
                    continue;

                if (bot->GetDistance(player) > 10)
                    continue;

                // its quest log is read below
                if (!PlayerbotAI::CanReadContainers(player))
                    continue;

                if (!player->SatisfyQuestStatus(quest, false))
                    continue;

                if (player->GetQuestStatus(logQuest) == QUEST_STATUS_COMPLETE)
                    continue;

                if (!player->CanTakeQuest(quest, false))
                    continue;

                if (!player->SatisfyQuestLog(false))
                    continue;

                if (player->GetDivider())
                    continue;

                // A bot is handed the quest by its own update: its quest log values and the packet are its own
                bool const isBot = PlayerbotAI::PostToBot(player, [logQuest](PlayerbotAI* memberAI)
                {
                    uint8 const freeSlots =
                        memberAI->GetAiObjectContext()->GetValue<uint8>("free quest log slots")->Get();
                    if (freeSlots < 15 || !urand(0, 5))
                    {
                        WorldPacket packet(CMSG_PUSHQUESTTOPARTY, 20);
                        packet << logQuest;
                        memberAI->HandleMasterIncomingPacket(packet);
                    }
                });

                if (!isBot)
                    partyNeedsQuest = true;
            }
        }

        if (!partyNeedsQuest)
            continue;

        WorldPacket* packet = new WorldPacket(CMSG_PUSHQUESTTOPARTY, 4);
        *packet << logQuest;
        bot->GetSession()->QueuePacket(packet);
        botAI->TellMaster(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "quest_shared", "Quest shared", {}));
        shared = true;
    }

    return shared;
}

bool AutoShareQuestAction::isUseful()
{
    return bot->GetGroup() && !IsRealPlayer(botAI->GetMaster());
}
