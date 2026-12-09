/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAININTEREST_H
#define PLAYERBOTS_BRAININTEREST_H

#include "Define.h"
#include "Opcodes.h"

// The packets an unrecorded brain bot's session wants (rewrite.P5-MODULE.md 9.1): the packet-part opcode set of
// WN:docs/BRAIN.md 4.8 and 4.9 plus the client duties (IsBrainDutyOpcode). Fixed before the bot enters the world.
OpcodeSet const& BrainPacketInterest();

// The packets a brain bot handles for itself like a client does (MD-12): root, unroot and knock-back. The teleport
// ack needs no opcode, it is driven by IsBeingTeleported.
bool IsBrainDutyOpcode(uint16 opcode);

#endif
