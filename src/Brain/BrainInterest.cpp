/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainInterest.h"

namespace
{
    // Client duties of a brain bot, handled by PlayerbotAI::HandleBotOutgoingPacket (MD-12)
    constexpr uint16 BRAIN_DUTY_OPCODES[] = {
        SMSG_FORCE_MOVE_ROOT,
        SMSG_FORCE_MOVE_UNROOT,
        SMSG_MOVE_KNOCK_BACK,
    };

    // WN:docs/BRAIN.md 4.8, one per opcode of the event table
    constexpr uint16 BRAIN_EVENT_OPCODES[] = {
        SMSG_MESSAGECHAT,
        SMSG_GM_MESSAGECHAT,
        SMSG_CAST_FAILED,
        SMSG_SPELL_START,
        SMSG_SPELL_GO,
        SMSG_SPELL_FAILURE,
        SMSG_ATTACKSTART,
        SMSG_ATTACKSTOP,
        SMSG_ATTACKERSTATEUPDATE,
        SMSG_SPELLNONMELEEDAMAGELOG,
        SMSG_SPELLHEALLOG,
        SMSG_LOOT_RESPONSE,
        SMSG_LOOT_MONEY_NOTIFY,
        SMSG_LOOT_REMOVED,
        SMSG_LOOT_CLEAR_MONEY,
        SMSG_LOOT_RELEASE_RESPONSE,
        SMSG_LIST_INVENTORY,
        SMSG_BUY_ITEM,
        SMSG_BUY_FAILED,
        SMSG_SELL_ITEM,
        SMSG_INVENTORY_CHANGE_FAILURE,
        SMSG_ITEM_PUSH_RESULT,
        SMSG_GOSSIP_MESSAGE,
        SMSG_GOSSIP_COMPLETE,
        SMSG_QUESTGIVER_QUEST_DETAILS,
        SMSG_QUESTGIVER_REQUEST_ITEMS,
        SMSG_QUESTGIVER_OFFER_REWARD,
        SMSG_QUESTGIVER_QUEST_COMPLETE,
        SMSG_QUESTGIVER_QUEST_LIST,
        SMSG_GROUP_INVITE,
        SMSG_RESURRECT_REQUEST,
        SMSG_LEVELUP_INFO,
        SMSG_LOG_XPGAIN,
        SMSG_SPELL_COOLDOWN,
        SMSG_COOLDOWN_EVENT,
        SMSG_CLEAR_COOLDOWN,
        SMSG_NEW_WORLD,
        SMSG_LOGIN_VERIFY_WORLD,
    };

    // WN:docs/BRAIN.md 4.9, the packet parts that are not events: location, spells, casts, threat, group
    constexpr uint16 BRAIN_STATE_OPCODES[] = {
        SMSG_INIT_WORLD_STATES,
        SMSG_INITIAL_SPELLS,
        SMSG_LEARNED_SPELL,
        SMSG_SUPERCEDED_SPELL,
        SMSG_REMOVED_SPELL,
        SMSG_SPELL_FAILED_OTHER,
        SMSG_SPELL_DELAYED,
        MSG_CHANNEL_START,
        MSG_CHANNEL_UPDATE,
        SMSG_THREAT_UPDATE,
        SMSG_HIGHEST_THREAT_UPDATE,
        SMSG_THREAT_REMOVE,
        SMSG_THREAT_CLEAR,
        SMSG_GROUP_LIST,
        SMSG_GROUP_DESTROYED,
        SMSG_GROUP_UNINVITE,
    };
}

OpcodeSet const& BrainPacketInterest()
{
    // Function-local const, filled once: not a mutable static (MT020)
    static OpcodeSet const interest = []
    {
        OpcodeSet opcodes;
        for (uint16 opcode : BRAIN_EVENT_OPCODES)
            opcodes.set(opcode);
        for (uint16 opcode : BRAIN_STATE_OPCODES)
            opcodes.set(opcode);
        for (uint16 opcode : BRAIN_DUTY_OPCODES)
            opcodes.set(opcode);
        return opcodes;
    }();

    return interest;
}

bool IsBrainDutyOpcode(uint16 opcode)
{
    for (uint16 duty : BRAIN_DUTY_OPCODES)
        if (duty == opcode)
            return true;

    return false;
}
