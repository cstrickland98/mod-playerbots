/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINVIEWBUILDER_H
#define PLAYERBOTS_BRAINVIEWBUILDER_H

#include <vector>

#include "Define.h"

class Player;
struct BrainSettings;

// Builds the body of a brain bot's View frame: sections 0x01 to 0x08 (wow-next docs/BRAIN.md 4.2 to 4.6,
// BRAIN-WIRE.md 3), replacing the contents of `out`. Runs in the bot's serial lane (PlayerbotAI::RunInSerialLane);
// reads the bot and, through its visibility container, the objects its client holds, and writes nothing but `out`.
// False, with `out` untouched, for a bot in GM or spectator mode: the core's rules for those viewers are not
// re-implemented, so no view is sent.
bool BuildBrainView(Player* bot, BrainSettings const& settings, uint32 seq, uint32 nowMs, std::vector<uint8>& out);

#endif
