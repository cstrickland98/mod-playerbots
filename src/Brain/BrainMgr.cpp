/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainMgr.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <type_traits>

#include "ByteBuffer.h"
#include "IpAddress.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "PlayerbotOperations.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "StringFormat.h"
#include "Timer.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#ifndef PLAYERBOTS_REVISION
#define PLAYERBOTS_REVISION "unknown"
#endif

// The view builder (rewrite.P5-MODULE.md 7.2, BrainViewBuilder): writes the A and S sections 0x01 to 0x08 of bot's
// view into out, on the map thread updating bot
void BuildBrainView(Player* bot, BrainSettings const& settings, uint32 seq, uint32 nowMs, std::vector<uint8>& out);

static_assert(BrainWire::OPCODE_COUNT == NUM_MSG_TYPES, "BrainWire::OPCODE_COUNT must equal NUM_MSG_TYPES");
static_assert(std::is_same_v<BrainOpcodeSet, OpcodeSet>, "BrainOpcodeSet must be OpcodeSet");

namespace
{
// The CMSG opcodes of the brain commands (wow-next docs/BRAIN.md 5.2, kinds 1 to 36); every other packet entry
// is refused with reason 1
constexpr std::array<uint16, 34> BRAIN_CMSG_ALLOWLIST = {CMSG_SET_SELECTION,
                                                         CMSG_ATTACKSWING,
                                                         CMSG_ATTACKSTOP,
                                                         CMSG_CAST_SPELL,
                                                         CMSG_CANCEL_CAST,
                                                         CMSG_CANCEL_AURA,
                                                         CMSG_USE_ITEM,
                                                         CMSG_LOOT,
                                                         CMSG_LOOT_MONEY,
                                                         CMSG_AUTOSTORE_LOOT_ITEM,
                                                         CMSG_LOOT_RELEASE,
                                                         CMSG_GAMEOBJ_USE,
                                                         CMSG_GOSSIP_HELLO,
                                                         CMSG_GOSSIP_SELECT_OPTION,
                                                         CMSG_QUESTGIVER_HELLO,
                                                         CMSG_QUESTGIVER_ACCEPT_QUEST,
                                                         CMSG_QUESTGIVER_COMPLETE_QUEST,
                                                         CMSG_QUESTGIVER_CHOOSE_REWARD,
                                                         CMSG_QUESTLOG_REMOVE_QUEST,
                                                         CMSG_LIST_INVENTORY,
                                                         CMSG_BUY_ITEM,
                                                         CMSG_SELL_ITEM,
                                                         CMSG_BUYBACK_ITEM,
                                                         CMSG_REPAIR_ITEM,
                                                         CMSG_AUTOEQUIP_ITEM,
                                                         CMSG_GROUP_INVITE,
                                                         CMSG_GROUP_ACCEPT,
                                                         CMSG_GROUP_DECLINE,
                                                         CMSG_GROUP_DISBAND,
                                                         CMSG_MESSAGECHAT,
                                                         CMSG_JOIN_CHANNEL,
                                                         CMSG_REPOP_REQUEST,
                                                         CMSG_RECLAIM_CORPSE,
                                                         CMSG_RESURRECT_RESPONSE};

bool IsBrainCommandOpcode(uint16 opcode)
{
    return std::find(BRAIN_CMSG_ALLOWLIST.begin(), BRAIN_CMSG_ALLOWLIST.end(), opcode) != BRAIN_CMSG_ALLOWLIST.end();
}

// Header section 0x01: tag u8, length u32, Seq u32, NowMs u32, UnitsCut u16, ObjectsCut u16, Unreadable u16
constexpr size_t VIEW_UNREADABLE_AT = 17;

uint16 ViewUnreadable(std::vector<uint8> const& view)
{
    if (view.size() < VIEW_UNREADABLE_AT + 2 || view[0] != 0x01)
        return 0;

    return static_cast<uint16>(view[VIEW_UNREADABLE_AT] | (view[VIEW_UNREADABLE_AT + 1] << 8));
}

bool ParseEndpoint(std::string const& text, boost::asio::ip::tcp::endpoint& out, std::string& error)
{
    size_t const colon = text.rfind(':');
    if (colon == std::string::npos)
    {
        error = "not <ip>:<port>";
        return false;
    }

    std::string host = text.substr(0, colon);
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);

    boost::system::error_code ec;
    boost::asio::ip::address const address = Acore::Net::make_address(host, ec);
    if (ec)
    {
        error = "bad address: " + ec.message();
        return false;
    }

    // The link makes bots act, so it stays on this host until an owner asks for more
    if (!address.is_loopback())
    {
        error = "not a loopback address";
        return false;
    }

    uint32 port = 0;
    std::string const portText = text.substr(colon + 1);
    auto const [end, parseError] = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (parseError != std::errc() || end != portText.data() + portText.size() || port == 0 || port > 65535)
    {
        error = "bad port";
        return false;
    }

    out = boost::asio::ip::tcp::endpoint(address, static_cast<uint16>(port));
    return true;
}

bool CanAct(Player* bot, WorldSession* session)
{
    return bot && session && bot->IsInWorld() && !bot->IsBeingTeleported() && !session->IsLoggingOut();
}
}  // namespace

char const* BrainSlotStateName(BrainSlotState state)
{
    switch (state)
    {
        case BrainSlotState::Free:
            return "free";
        case BrainSlotState::Registered:
            return "registered";
        case BrainSlotState::Attached:
            return "attached";
        case BrainSlotState::Doomed:
            return "doomed";
        case BrainSlotState::Broken:
            return "broken";
        case BrainSlotState::Releasing:
            return "releasing";
    }

    return "?";
}

void BrainBot::ResetLocked()
{
    session.store(nullptr, std::memory_order_relaxed);
    linkGen.store(0, std::memory_order_relaxed);
    name.clear();
    record = false;
    attachMs = 0;
    releasedMs = 0;
    front.clear();
    outstanding = false;
    applyQueued = false;
    detachQueued = false;
    outstandingSeq = 0;
    viewTick = 0;
    seq = 0;
    lastViewMs = 0;
    wakeAtMs = 0;
    wakeSet.reset();
    seenSinceView.reset();
    eventPending = false;
    ai = nullptr;
    viewBuf.clear();
    views = 0;
    viewsSkipped = 0;
    lateApplies = 0;
    staleApplies = 0;
    drainRefusals = 0;
    tapBytes = 0;
    maxUnreadable = 0;
}

void BrainBot::TakeLocked(BrainSlotState newState)
{
    BrainSlots::InUse.fetch_add(1, std::memory_order_relaxed);
    state.store(newState, std::memory_order_release);
}

void BrainBot::FreeLocked()
{
    session.store(nullptr, std::memory_order_relaxed);
    state.store(BrainSlotState::Free, std::memory_order_release);
    BrainSlots::InUse.fetch_sub(1, std::memory_order_relaxed);
}

bool BrainBot::CheckBacklogLocked(size_t limit)
{
    if (front.size() <= limit)
        return true;

    std::vector<uint8>().swap(front);
    BrainWire::AppendError(front, Guid(), BrainWire::ErrorCode::TapBacklog, "tap backlog over 64 MiB");
    state.store(BrainSlotState::Broken, std::memory_order_release);
    return false;
}

BrainApplyCheck BrainBot::CheckApplyLocked(uint32 applySeq, uint32 currentGeneration) const
{
    if (State() != BrainSlotState::Attached || linkGen.load(std::memory_order_relaxed) != currentGeneration)
        return BrainApplyCheck::Stale;

    if (applySeq > seq)
        return BrainApplyCheck::Ahead;

    if (!outstanding || applySeq != outstandingSeq)
        return BrainApplyCheck::Stale;

    if (applyQueued)
        return BrainApplyCheck::Duplicate;

    return BrainApplyCheck::Accept;
}

BrainMgr& BrainMgr::Instance()
{
    static BrainMgr instance;
    return instance;
}

BrainMgr::BrainMgr() : _link(*this) {}

std::span<BrainBot> BrainMgr::UsedSlots()
{
    return std::span<BrainBot>(_slots.data(), _highWater.load(std::memory_order_acquire));
}

bool BrainMgr::IsBrainBotGuid(ObjectGuid guid)
{
    if (!AnySlots() || guid.IsEmpty())
        return false;

    uint64 const raw = guid.GetRawValue();
    for (BrainBot const& slot : Instance().UsedSlots())
        if (slot.Guid() == raw && slot.State() != BrainSlotState::Free)
            return true;

    return false;
}

void BrainMgr::Start(BrainSettings const& settings)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    _settings = settings;
    if (IsStarted() || settings.Endpoint.empty())
        return;

    boost::asio::ip::tcp::endpoint endpoint;
    std::string error;
    if (!ParseEndpoint(settings.Endpoint, endpoint, error))
    {
        LOG_ERROR("playerbots", "Playerbots.Brain.Endpoint '{}': {}; the brain link stays off", settings.Endpoint,
                  error);
        return;
    }

    // The Go half checks these against its trace header (wow-next docs/BRAIN-WIRE.md 7.2)
    std::string peer = Acore::StringFormat(
        "mod-playerbots {} min_interval_ms={} max_units={} lockstep={} lockstep_timeout_ms={}", PLAYERBOTS_REVISION,
        settings.MinIntervalMs, settings.MaxUnits, settings.Lockstep ? 1 : 0, settings.LockstepTimeoutMs);
    LOG_INFO("playerbots", "Brain link: connecting to {} as \"{}\"", settings.Endpoint, peer);
    _link.Start(endpoint, std::move(peer));
    _started.store(true, std::memory_order_release);
}

void BrainMgr::BeginShutdown() { _shuttingDown.store(true, std::memory_order_release); }

void BrainMgr::StopLink(std::chrono::milliseconds timeout)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    if (IsStarted())
        _link.Stop(timeout);
}

char const* BrainMgr::CanRegister(ObjectGuid guid)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    if (IsShuttingDown())
        return "the server is shutting down";

    if (!IsStarted())
        return "the brain link is off (Playerbots.Brain.Endpoint)";

    if (!_link.IsReady())
        return "the brain link is not up";

    uint64 const raw = guid.GetRawValue();
    uint32 const now = getMSTime();
    bool anyFree = false;
    for (BrainBot& slot : _slots)
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        bool const free = slot.State() == BrainSlotState::Free;
        if (slot.Guid() == raw)
        {
            if (!free)
                return "already a brain bot";

            if (slot.releasedMs != 0 && getMSTimeDiff(slot.releasedMs, now) < READD_DELAY_MS)
                return "released less than a second ago";
        }

        anyFree = anyFree || free;
    }

    return anyFree ? nullptr : "all brain slots are in use";
}

BrainBot* BrainMgr::Register(ObjectGuid guid, std::string const& account, std::string const& name,
                             std::string const& role, bool record)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    if (CanRegister(guid))
        return nullptr;

    uint64 const raw = guid.GetRawValue();
    // A slot this character used before, so one GUID never has two slots; else the first free one
    size_t index = MAX_SLOTS;
    for (size_t i = 0; i < MAX_SLOTS; ++i)
    {
        BrainBot const& slot = _slots[i];
        if (slot.State() != BrainSlotState::Free)
            continue;

        if (slot.Guid() == raw)
        {
            index = i;
            break;
        }

        if (index == MAX_SLOTS)
            index = i;
    }

    if (index == MAX_SLOTS)
        return nullptr;

    BrainBot& slot = _slots[index];
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        slot.ResetLocked();
        slot.guid.store(raw, std::memory_order_relaxed);
        slot.linkGen.store(_link.Generation(), std::memory_order_relaxed);
        slot.name = name;
        slot.record = record;
        slot.attachMs = getMSTime();
        // The bot's first frame, before the tap can queue any packet of its session
        BrainWire::AppendAttached(slot.front, raw, account, name, role, record);
        slot.TakeLocked(BrainSlotState::Registered);
    }

    if (_highWater.load(std::memory_order_relaxed) < index + 1)
        _highWater.store(static_cast<uint32>(index + 1), std::memory_order_release);

    LOG_INFO("playerbots", "Brain bot {} registered as '{}' (slot {}, {})", name, role, index,
             record ? "recorded" : "not recorded");
    return &slot;
}

void BrainMgr::BindSession(BrainBot& slot, WorldSession* session)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    std::lock_guard<std::mutex> lock(slot.mutex);
    if (slot.State() == BrainSlotState::Registered)
        slot.session.store(session, std::memory_order_release);
}

BrainMgr::AttachResult BrainMgr::Attach(BrainBot& slot, PlayerbotAI* ai)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    std::lock_guard<std::mutex> lock(slot.mutex);
    switch (slot.State())
    {
        case BrainSlotState::Registered:
            slot.ai = ai;
            slot.state.store(BrainSlotState::Attached, std::memory_order_release);
            return AttachResult::Attached;
        case BrainSlotState::Doomed:
        case BrainSlotState::Broken:
            slot.ai = ai;
            return AttachResult::Doomed;
        default:
            return AttachResult::Released;
    }
}

void BrainMgr::Release(BrainBot& slot, char const* reason)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    PlayerbotAI* ai = nullptr;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        BrainSlotState const state = slot.State();
        if (state == BrainSlotState::Free || state == BrainSlotState::Releasing)
            return;

        slot.session.store(nullptr, std::memory_order_release);
        ai = slot.ai;
        slot.ai = nullptr;
        slot.releasedMs = getMSTime();
        slot.outstanding = false;
        slot.applyQueued = false;
        if (_link.IsReady() && slot.linkGen.load(std::memory_order_relaxed) == _link.Generation())
        {
            BrainWire::AppendDetached(slot.front, slot.Guid(), reason);
            slot.state.store(BrainSlotState::Releasing, std::memory_order_release);
        }
        else
        {
            // Nobody to tell: the peer that saw its Attached is gone
            slot.front.clear();
            slot.FreeLocked();
        }
    }

    if (ai)
        ai->DetachBrain();

    LogCounters(slot, reason);
}

bool BrainMgr::Doom(ObjectGuid guid)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    BrainBot* slot = FindByGuid(guid);
    if (!slot)
        return false;

    bool exit = false;
    bool doomed = false;
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        BrainSlotState const state = slot->State();
        if (slot->Guid() == guid.GetRawValue())
        {
            if (state == BrainSlotState::Registered || state == BrainSlotState::Attached ||
                state == BrainSlotState::Broken)
            {
                slot->state.store(BrainSlotState::Doomed, std::memory_order_release);
                exit = true;
            }

            doomed = exit || state == BrainSlotState::Doomed;
        }
    }

    if (exit)
        ExitBot(guid);

    return doomed;
}

BrainBot* BrainMgr::FindByGuidRaw(uint64 guid)
{
    if (guid == 0)
        return nullptr;

    for (BrainBot& slot : UsedSlots())
    {
        if (slot.Guid() != guid || slot.State() == BrainSlotState::Free)
            continue;

        std::lock_guard<std::mutex> lock(slot.mutex);
        if (slot.Guid() == guid && slot.State() != BrainSlotState::Free)
            return &slot;
    }

    return nullptr;
}

BrainBot* BrainMgr::FindByGuid(ObjectGuid guid)
{
    if (!AnySlots())
        return nullptr;

    return FindByGuidRaw(guid.GetRawValue());
}

BrainBot* BrainMgr::FindBySession(WorldSession const* session)
{
    if (!AnySlots() || !session)
        return nullptr;

    for (BrainBot& slot : UsedSlots())
    {
        if (slot.session.load(std::memory_order_relaxed) != session)
            continue;

        std::lock_guard<std::mutex> lock(slot.mutex);
        if (slot.session.load(std::memory_order_relaxed) == session && slot.State() != BrainSlotState::Free)
            return &slot;
    }

    return nullptr;
}

void BrainMgr::StatusLines(std::vector<std::string>& lines)
{
    ASSERT_PLAYERBOTS_WORLD_THREAD();

    for (BrainBot& slot : UsedSlots())
    {
        std::string name;
        BrainSlotState state;
        bool record = false;
        bool outstanding = false;
        uint32 seq = 0;
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            state = slot.State();
            if (state == BrainSlotState::Free)
                continue;

            name = slot.name;
            record = slot.record;
            outstanding = slot.outstanding;
            seq = slot.seq;
        }

        lines.push_back(Acore::StringFormat(
            "{} {} record={} seq={} outstanding={} views={} skipped={} late={} stale={} refusals={} tap_bytes={} "
            "max_unreadable={}",
            name, BrainSlotStateName(state), record ? 1 : 0, seq, outstanding ? 1 : 0, slot.views.load(),
            slot.viewsSkipped.load(), slot.lateApplies.load(), slot.staleApplies.load(), slot.drainRefusals.load(),
            slot.tapBytes.load(), slot.maxUnreadable.load()));
    }

    lines.push_back(
        Acore::StringFormat("link {} generation {}", BrainLinkStateName(_link.State()), _link.Generation()));
}

void BrainMgr::Tap(WorldSession* session, WorldPacket const& packet)
{
    uint32 const now = getMSTime();
    for (BrainBot& slot : UsedSlots())
    {
        if (slot.session.load(std::memory_order_relaxed) != session)
            continue;

        uint16 const opcode = packet.GetOpcode();
        bool broke = false;
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            BrainSlotState const state = slot.State();
            if (slot.session.load(std::memory_order_relaxed) != session ||
                (state != BrainSlotState::Registered && state != BrainSlotState::Attached))
                return;

            if (opcode < BrainWire::OPCODE_COUNT)
            {
                slot.seenSinceView.set(opcode);
                if (!slot.outstanding && slot.wakeSet.test(opcode))
                    slot.eventPending = true;
            }

            // An unrecorded bot's session gets only the packet-part and client-duty opcodes (its interest set)
            BrainWire::AppendPacket(slot.front, slot.Guid(), BrainWire::PacketDir::ServerToClient,
                                    getMSTimeDiff(slot.attachMs, now), opcode,
                                    packet.size() ? packet.contents() : nullptr, packet.size());
            broke = !slot.CheckBacklogLocked();
        }

        slot.tapBytes.fetch_add(packet.size(), std::memory_order_relaxed);
        if (broke)
            LOG_ERROR("playerbots", "Brain bot {}: unsent frames passed 64 MiB; it will be logged out",
                      ObjectGuid(slot.Guid()).ToString());

        return;
    }
}

void BrainMgr::OnBotUpdate(BrainBot& slot, Player* bot)
{
    uint32 seq = 0;
    uint32 nowMs = 0;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (slot.State() != BrainSlotState::Attached || slot.outstanding || IsShuttingDown())
            return;

        nowMs = getMSTimeDiff(slot.attachMs, getMSTime());
        bool const due = nowMs >= slot.wakeAtMs ||
                         (slot.eventPending && uint64(nowMs) >= uint64(slot.lastViewMs) + _settings.MinIntervalMs);
        if (!due)
            return;

        if (!_link.IsReady() || slot.linkGen.load(std::memory_order_relaxed) != _link.Generation())
        {
            slot.viewsSkipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        seq = slot.seq + 1;
    }

    // Built outside the lock, so a tap never waits for a build; viewBuf is this bot's update's alone
    slot.viewBuf.clear();
    BuildBrainView(bot, _settings, seq, nowMs, slot.viewBuf);
    uint16 const unreadable = ViewUnreadable(slot.viewBuf);

    bool broke = false;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        // Only the world thread releases or dooms, and it is not running a map update now; the check is free
        if (slot.State() != BrainSlotState::Attached || slot.outstanding)
            return;

        BrainWire::AppendView(slot.front, slot.Guid(), slot.viewBuf.data(), slot.viewBuf.size());
        slot.seq = seq;
        slot.outstanding = true;
        slot.outstandingSeq = seq;
        slot.viewTick = _tick.load(std::memory_order_relaxed);
        slot.lastViewMs = nowMs;
        slot.seenSinceView.reset();
        slot.eventPending = false;
        broke = !slot.CheckBacklogLocked();
    }

    slot.views.fetch_add(1, std::memory_order_relaxed);
    uint32 previous = slot.maxUnreadable.load(std::memory_order_relaxed);
    while (unreadable > previous &&
           !slot.maxUnreadable.compare_exchange_weak(previous, unreadable, std::memory_order_relaxed))
    {
    }

    if (broke)
        LOG_ERROR("playerbots", "Brain bot {}: unsent frames passed 64 MiB; it will be logged out", bot->GetName());
}

void BrainMgr::Drain()
{
    if (!AnySlots())
        return;

    ASSERT_PLAYERBOTS_WORLD_THREAD();

    DoomLostAndBroken();

    if (_settings.Lockstep && !IsShuttingDown())
        WaitLockstep();

    {
        std::lock_guard<std::mutex> lock(_applyMutex);
        _draining.swap(_applyQueue);
    }

    for (BrainWire::Apply const& apply : _draining)
    {
        if (!apply.detach)
        {
            ApplyOne(apply);
            continue;
        }

        BrainBot* slot = FindByGuidRaw(apply.bot);
        if (!slot)
            continue;

        bool exit = false;
        {
            std::lock_guard<std::mutex> lock(slot->mutex);
            BrainSlotState const state = slot->State();
            if (slot->Guid() == apply.bot && slot->linkGen.load(std::memory_order_relaxed) == apply.linkGeneration &&
                (state == BrainSlotState::Registered || state == BrainSlotState::Attached ||
                 state == BrainSlotState::Broken))
            {
                slot->state.store(BrainSlotState::Doomed, std::memory_order_release);
                exit = true;
            }
        }

        if (exit)
        {
            LOG_INFO("playerbots", "Brain bot {} detached by the brain: {}", ObjectGuid(apply.bot).ToString(),
                     apply.reason);
            ExitBot(ObjectGuid(apply.bot));
        }
    }

    _draining.clear();
    _tick.fetch_add(1, std::memory_order_relaxed);
}

void BrainMgr::DoomLostAndBroken()
{
    {
        std::lock_guard<std::mutex> lock(_applyMutex);
        _applyLinkLost = false;
    }

    // Once Ready, a link leaves that state only by being lost, so any slot of another generation, or any slot while
    // the link is not Ready, belongs to a lost run (MD-10)
    bool const ready = _link.IsReady();
    uint32 const generation = _link.Generation();
    uint32 lost = 0;
    _exits.clear();
    for (BrainBot& slot : UsedSlots())
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        BrainSlotState const state = slot.State();
        if (state != BrainSlotState::Registered && state != BrainSlotState::Attached && state != BrainSlotState::Broken)
            continue;

        if (!ready || slot.linkGen.load(std::memory_order_relaxed) != generation)
        {
            slot.front.clear();
            ++lost;
        }
        else if (state != BrainSlotState::Broken)
            continue;

        slot.state.store(BrainSlotState::Doomed, std::memory_order_release);
        _exits.push_back(ObjectGuid(slot.Guid()));
    }

    if (lost)
        LOG_WARN("playerbots", "Brain link lost: logging out {} brain bots of the lost run", lost);

    for (ObjectGuid const& guid : _exits)
        ExitBot(guid);
}

void BrainMgr::WaitLockstep()
{
    // Views built in this tick, collected one slot mutex at a time; the wait then holds only _applyMutex
    uint32 const tick = _tick.load(std::memory_order_relaxed);
    _lockstepWait.clear();
    for (BrainBot& slot : UsedSlots())
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (slot.State() == BrainSlotState::Attached && slot.outstanding && !slot.applyQueued && slot.viewTick == tick)
            _lockstepWait.emplace_back(slot.Guid(), slot.outstandingSeq);
    }

    if (_lockstepWait.empty())
        return;

    auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(_settings.LockstepTimeoutMs);
    std::unique_lock<std::mutex> lock(_applyMutex);
    _applyCv.wait_until(lock, deadline,
                        [this]()
                        {
                            if (_applyLinkLost || !_link.IsReady())
                                return true;

                            for (auto const& [bot, seq] : _lockstepWait)
                            {
                                auto const found = std::find_if(
                                    _applyQueue.begin(), _applyQueue.end(), [bot = bot, seq = seq](auto const& apply)
                                    { return !apply.detach && apply.bot == bot && apply.seq == seq; });
                                if (found == _applyQueue.end())
                                    return false;
                            }

                            return true;
                        });
}

void BrainMgr::ApplyOne(BrainWire::Apply const& apply)
{
    BrainBot* slot = FindByGuidRaw(apply.bot);
    if (!slot)
        return;

    bool record = false;
    uint32 viewTick = 0;
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        // The bot may have been doomed or released after the link thread checked this Apply
        if (slot->Guid() != apply.bot || slot->State() != BrainSlotState::Attached || !slot->outstanding ||
            slot->outstandingSeq != apply.seq || slot->linkGen.load(std::memory_order_relaxed) != apply.linkGeneration)
        {
            slot->staleApplies.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        record = slot->record;
        viewTick = slot->viewTick;
    }

    ObjectGuid const guid(apply.bot);
    Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
    WorldSession* session = bot ? bot->GetSession() : nullptr;

    // Appends one frame while the bot is attached; logs a backlog overflow outside the lock
    auto append = [slot](auto&& write)
    {
        bool broke = false;
        {
            std::lock_guard<std::mutex> lock(slot->mutex);
            if (slot->State() != BrainSlotState::Attached)
                return;

            write(slot->front, getMSTimeDiff(slot->attachMs, getMSTime()));
            broke = !slot->CheckBacklogLocked();
        }

        if (broke)
            LOG_ERROR("playerbots", "Brain bot {}: unsent frames passed 64 MiB; it will be logged out",
                      ObjectGuid(slot->Guid()).ToString());
    };

    // Every entry is answered: a mark by MarkApplied, a recorded bot's packet by its echo, any entry by DrainRefused,
    // or the Go half fails the run at the next view
    for (size_t i = 0; i < apply.entries.size(); ++i)
    {
        BrainWire::ApplyEntry const& entry = apply.entries[i];
        uint16 const index = static_cast<uint16>(i);
        std::optional<BrainWire::Refusal> refusal;
        switch (entry.type)
        {
            case BrainWire::EntryType::Mark:
                // Echoed after every packet the earlier entries' handlers sent: their taps ran on this thread
                append(
                    [&](std::vector<uint8>& out, uint32 atMs)
                    { BrainWire::AppendMarkApplied(out, apply.bot, apply.seq, entry.markerKind, entry.label, atMs); });
                break;
            case BrainWire::EntryType::Logout:
                if (!bot)
                    refusal = BrainWire::Refusal::NotInWorld;
                else
                    PlayerbotWorldThreadProcessor::instance().QueueOperation(
                        std::make_unique<BotLogoutOperation>(guid, ObjectGuid::Empty));
                break;
            default:
                if (!CanAct(bot, session))
                {
                    refusal = BrainWire::Refusal::NotInWorld;
                    break;
                }

                switch (entry.type)
                {
                    case BrainWire::EntryType::Packet:
                    {
                        ClientOpcodeHandler const* handler = IsBrainCommandOpcode(entry.opcode)
                                                                 ? opcodeTable[static_cast<OpcodeClient>(entry.opcode)]
                                                                 : nullptr;
                        if (!handler)
                        {
                            refusal = BrainWire::Refusal::OpcodeNotAllowed;
                            break;
                        }

                        if (entry.PayloadTooLong())
                        {
                            refusal = BrainWire::Refusal::PayloadTooLong;
                            break;
                        }

                        // The request precedes its responses in the trace
                        if (record)
                            append(
                                [&](std::vector<uint8>& out, uint32 atMs)
                                {
                                    BrainWire::AppendPacket(out, apply.bot, BrainWire::PacketDir::ClientToServer, atMs,
                                                            entry.opcode, apply.Payload(entry), entry.payloadSize);
                                });

                        WorldPacket packet(entry.opcode, entry.payloadSize);
                        if (entry.payloadSize)
                            packet.append(apply.Payload(entry), entry.payloadSize);

                        // World thread, no map updating: a handler may touch anything. The four exceptions
                        // WorldSession::Update catches all derive from ByteBufferException.
                        try
                        {
                            handler->Call(session, packet);
                        }
                        catch (ByteBufferException const&)
                        {
                            refusal = BrainWire::Refusal::ByteBufferException;
                        }
                        break;
                    }
                    case BrainWire::EntryType::MoveTo:
                        bot->GetMotionMaster()->MovePoint(0, entry.x, entry.y, entry.z, FORCED_MOVEMENT_NONE, 0.0f,
                                                          0.0f, false);
                        break;
                    case BrainWire::EntryType::Stop:
                        bot->GetMotionMaster()->Clear();
                        bot->StopMoving();
                        break;
                    case BrainWire::EntryType::FaceObject:
                    {
                        WorldObject* target = ObjectAccessor::GetWorldObject(*bot, ObjectGuid(entry.guid));
                        if (!target || !target->IsInWorld() || target->GetMap() != bot->GetMap())
                            refusal = BrainWire::Refusal::FaceTargetNotFound;
                        else
                            bot->SetFacingToObject(target);
                        break;
                    }
                    case BrainWire::EntryType::FaceAngle:
                        bot->SetFacingTo(entry.angle);
                        break;
                    default:
                        break;
                }
                break;
        }

        if (refusal)
        {
            append([&](std::vector<uint8>& out, uint32 /*atMs*/)
                   { BrainWire::AppendDrainRefused(out, apply.bot, apply.seq, index, *refusal); });
            slot->drainRefusals.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // The decision ends here, so the next view follows this Apply's effects and echoes
    std::lock_guard<std::mutex> lock(slot->mutex);
    slot->outstanding = false;
    slot->applyQueued = false;
    slot->wakeAtMs = apply.wakeAtMs;
    slot->wakeSet.reset();
    for (uint16 opcode : apply.wakeOpcodes)
        slot->wakeSet.set(opcode);

    slot->eventPending = (slot->seenSinceView & slot->wakeSet).any();
    if (viewTick != _tick.load(std::memory_order_relaxed))
        slot->lateApplies.fetch_add(1, std::memory_order_relaxed);
}

void BrainMgr::ExitBot(ObjectGuid guid)
{
    // A logged-in bot logs out; a pending login is abandoned. Either way the logout or the failed-login path
    // releases the slot (rewrite.P5-MODULE.md 6.3).
    if (ObjectAccessor::FindConnectedPlayer(guid))
        PlayerbotWorldThreadProcessor::instance().QueueOperation(
            std::make_unique<BotLogoutOperation>(guid, ObjectGuid::Empty));
    else
        PlayerbotHolder::AbandonPendingLogin(guid);
}

void BrainMgr::LogCounters(BrainBot const& slot, char const* reason) const
{
    LOG_INFO("playerbots",
             "Brain bot {} released ({}): views {}, skipped {}, late {}, stale {}, refusals {}, tap bytes {}, max "
             "unreadable {}",
             ObjectGuid(slot.Guid()).ToString(), reason, slot.views.load(), slot.viewsSkipped.load(),
             slot.lateApplies.load(), slot.staleApplies.load(), slot.drainRefusals.load(), slot.tapBytes.load(),
             slot.maxUnreadable.load());
}

BrainApplyCheck BrainMgr::OnApply(BrainWire::Apply&& apply)
{
    BrainBot* slot = nullptr;
    for (BrainBot& candidate : UsedSlots())
    {
        if (candidate.Guid() == apply.bot && candidate.State() != BrainSlotState::Free)
        {
            slot = &candidate;
            break;
        }
    }

    if (!slot)
        return BrainApplyCheck::Stale;

    BrainApplyCheck check = BrainApplyCheck::Stale;
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->Guid() == apply.bot)
            check = slot->CheckApplyLocked(apply.seq, apply.linkGeneration);

        if (check == BrainApplyCheck::Accept)
            slot->applyQueued = true;
    }

    if (check == BrainApplyCheck::Stale)
        slot->staleApplies.fetch_add(1, std::memory_order_relaxed);

    if (check != BrainApplyCheck::Accept)
        return check;

    {
        std::lock_guard<std::mutex> lock(_applyMutex);
        _applyQueue.push_back(std::move(apply));
    }

    _applyCv.notify_all();
    return BrainApplyCheck::Accept;
}

void BrainMgr::OnDetach(BrainWire::Apply&& detach)
{
    BrainBot* slot = nullptr;
    for (BrainBot& candidate : UsedSlots())
    {
        if (candidate.Guid() == detach.bot && candidate.State() != BrainSlotState::Free)
        {
            slot = &candidate;
            break;
        }
    }

    if (!slot)
        return;

    bool queue = false;
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        BrainSlotState const state = slot->State();
        // Once per slot, so the apply queue stays bounded
        if (slot->Guid() == detach.bot && !slot->detachQueued &&
            slot->linkGen.load(std::memory_order_relaxed) == detach.linkGeneration &&
            (state == BrainSlotState::Registered || state == BrainSlotState::Attached ||
             state == BrainSlotState::Broken))
        {
            slot->detachQueued = true;
            queue = true;
        }
    }

    if (!queue)
        return;

    {
        std::lock_guard<std::mutex> lock(_applyMutex);
        _applyQueue.push_back(std::move(detach));
    }

    _applyCv.notify_all();
}

void BrainMgr::OnLinkLost()
{
    {
        std::lock_guard<std::mutex> lock(_applyMutex);
        _applyLinkLost = true;
    }

    _applyCv.notify_all();
}
