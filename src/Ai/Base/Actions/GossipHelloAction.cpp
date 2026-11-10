/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GossipHelloAction.h"
#include "Event.h"
#include "GossipDef.h"
#include "Playerbots.h"

bool GossipHelloAction::Execute(Event event)
{
    ObjectGuid guid;

    WorldPacket& p = event.getPacket();
    if (p.empty())
    {
        Player* master = GetMaster();
        if (master)
            guid = master->GetTarget();
    }
    else
    {
        p.rpos(0);
        p >> guid;
    }

    std::string const text = event.getParam();
    int32 menuToSelect = -1;
    if (!text.empty())
        menuToSelect = atoi(text.c_str());

    return Execute(guid, menuToSelect, false);
}

void GossipHelloAction::TellGossipText(PlayerbotAI* talkerAI, uint32 textId)
{
    if (!textId)
        return;

    if (GossipText const* text = sObjectMgr->GetGossipText(textId))
    {
        for (uint8 i = 0; i < MAX_GOSSIP_TEXT_OPTIONS; i++)
        {
            std::string const text0 = text->Options[i].Text_0;
            if (!text0.empty())
                talkerAI->TellMasterNoFacing(text0);

            std::string const text1 = text->Options[i].Text_1;
            if (!text1.empty())
                talkerAI->TellMasterNoFacing(text1);
        }
    }
}

void GossipHelloAction::TellGossipMenus(Player* talker, PlayerbotAI* talkerAI)
{
    if (!talker->PlayerTalkClass)
        return;

    Creature* pCreature = talker->GetNPCIfCanInteractWith(talkerAI->GetMaster()->GetTarget(), UNIT_NPC_FLAG_NONE);
    GossipMenu& menu = talker->PlayerTalkClass->GetGossipMenu();
    if (pCreature)
    {
        uint32 textId = talker->GetGossipTextId(menu.GetMenuId(), pCreature);
        TellGossipText(talkerAI, textId);
    }

    GossipMenuItemContainer const& items = menu.GetMenuItems();
    for (auto iter = items.begin(); iter != items.end(); iter++)
    {
        GossipMenuItem const* item = &(iter->second);
        std::ostringstream out;
        out << "[" << iter->first << "] " << item->Message;
        talkerAI->TellMasterNoFacing(out.str());
    }
}

bool GossipHelloAction::Execute(ObjectGuid guid, int32 menuToSelect, bool silent)
{
    if (!guid)
        return false;

    // The gossip handlers run the creature's gossip script, and the lines after them read the menu they built: all of
    // it in the bot's serial lane. Queued, the action counts as done.
    return botAI->RunInSerialLane([guid, menuToSelect, silent](Player* talker, PlayerbotAI* talkerAI)
    {
        Creature* pCreature = talker->GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_NONE);
        if (!pCreature)
        {
            LOG_DEBUG("playerbots",
                      "[PlayerbotMgr]: HandleMasterIncomingPacket - Received  CMSG_GOSSIP_HELLO {} not found or you "
                      "can't interact with him.",
                      guid.ToString().c_str());
            return false;
        }

        GossipMenuItemsMapBounds pMenuItemBounds =
            sObjectMgr->GetGossipMenuItemsMapBounds(pCreature->GetCreatureTemplate()->GossipMenuId);
        if (pMenuItemBounds.first == pMenuItemBounds.second)
            return false;

        if (menuToSelect == -1)
        {
            WorldPacket p1;
            p1 << guid;
            talker->GetSession()->HandleGossipHelloOpcode(p1);
            talker->SetFacingToObject(pCreature);

            if (!silent)
            {
                std::ostringstream out;
                out << "--- " << pCreature->GetName() << " ---";
                talkerAI->TellMasterNoFacing(out.str());
                TellGossipMenus(talker, talkerAI);
            }
        }
        else if (!talker->PlayerTalkClass)
        {
            if (!silent)
                talkerAI->TellError("I need to talk first");
            return false;
        }
        else
        {
            GossipMenu& menu = talker->PlayerTalkClass->GetGossipMenu();
            if (!menu.GetItem(menuToSelect))
            {
                if (!silent)
                    talkerAI->TellError("Unknown gossip option");
                return false;
            }

            WorldPacket p;
            std::string code;
            p << talkerAI->GetMaster()->GetTarget();
            p << menu.GetMenuId() << menuToSelect;
            p << code;
            talker->GetSession()->HandleGossipSelectOptionOpcode(p);

            if (!silent)
                TellGossipMenus(talker, talkerAI);
        }

        talker->TalkedToCreature(pCreature->GetEntry(), pCreature->GetGUID());
        return true;
    });
}
