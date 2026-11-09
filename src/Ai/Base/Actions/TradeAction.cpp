/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TradeAction.h"
#include "ChatHelper.h"
#include "Event.h"
#include "ItemCountValue.h"
#include "ItemVisitors.h"
#include "PlayerbotAI.h"

bool TradeAction::Execute(Event event)
{
    std::string const text = event.getParam();

    // If text starts with any excluded prefix, don't process it further.
    for (auto const& prefix : sPlayerbotAIConfig.TradeActionExcludedPrefixes)
    {
        if (text.find(prefix) == 0)
            return false;
    }

    if (!bot->GetTrader())
    {
        GuidVector guids = chat->parseGameobjects(text);
        Player* player = nullptr;

        for (auto& guid : guids)
            if (guid.IsPlayer())
                player = ObjectAccessor::FindPlayer(guid);

        if (!player && botAI->GetMaster())
            player = botAI->GetMaster();

        if (!player)
            return false;

        if (!player->GetTrader())
        {
            WorldPacket* packet = new WorldPacket(CMSG_INITIATE_TRADE, 8);
            *packet << player->GetGUID();
            bot->GetSession()->QueuePacket(packet);
            return true;
        }
        else if (player->GetTrader() != bot)
            return false;
    }

    uint32 copper = chat->parseMoney(text);
    if (copper > 0)
    {
        WorldPacket* packet = new WorldPacket(CMSG_SET_TRADE_GOLD, 4);
        *packet << copper;
        bot->GetSession()->QueuePacket(packet);
    }

    size_t pos = text.rfind(" ");
    int count = pos != std::string::npos ? atoi(text.substr(pos + 1).c_str()) : 1;

    std::vector<Item*> found = parseItems(text);
    if (found.empty())
        return false;

    uint32 traded = 0;
    uint32 queuedSlots = 0;
    for (Item* item : found)
    {
        if (!bot->GetTrader() || item->IsInTrade())
            continue;

        int8 slot = item->CanBeTraded() ? -1 : TRADE_SLOT_NONTRADED;
        if (TradeItem(item, slot, queuedSlots) && slot != TRADE_SLOT_NONTRADED && ++traded >= uint32(count))
            break;
    }

    return true;
}

// The trade window only changes once the queued packets run, so slots claimed earlier in this
// Execute() are tracked in queuedSlots to keep several items from landing in the same slot.
bool TradeAction::TradeItem(Item const* item, int8 slot, uint32& queuedSlots)
{
    int8 tradeSlot = -1;

    TradeData* pTrade = bot->GetTradeData();
    auto isFree = [pTrade, &queuedSlots](uint8 i)
    {
        return !(queuedSlots & (1u << i)) && pTrade->GetItem(TradeSlots(i)) == nullptr;
    };

    if (slot == TRADE_SLOT_NONTRADED)
        tradeSlot = TRADE_SLOT_NONTRADED;
    else
    {
        if (slot >= 0 && slot < TRADE_SLOT_TRADED_COUNT && isFree(uint8(slot)))
            tradeSlot = slot;

        for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT && tradeSlot == -1; i++)
        {
            if (pTrade->GetItem(TradeSlots(i)) == item)
            {
                WorldPacket* packet = new WorldPacket(CMSG_CLEAR_TRADE_ITEM, 1);
                *packet << uint8(i);
                bot->GetSession()->QueuePacket(packet);
                return true;
            }
        }

        for (uint8 i = 0; i < TRADE_SLOT_TRADED_COUNT && tradeSlot == -1; i++)
        {
            if (isFree(i))
                tradeSlot = i;
        }
    }

    if (tradeSlot == -1)
        return false;

    queuedSlots |= 1u << tradeSlot;

    WorldPacket* packet = new WorldPacket(CMSG_SET_TRADE_ITEM, 3);
    *packet << uint8(tradeSlot);
    *packet << uint8(item->GetBagSlot());
    *packet << uint8(item->GetSlot());
    bot->GetSession()->QueuePacket(packet);
    return true;
}
