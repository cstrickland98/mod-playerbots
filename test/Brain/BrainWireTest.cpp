/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The brain link's frame codec against the fixtures of wow-next docs/BRAIN-WIRE.md 9.4, and the slot rules of
// rewrite.P5-MODULE.md 4.1, 5.1 and 6.4 on slots without a link.

#include "BrainBot.h"
#include "BrainMgr.h"
#include "BrainWire.h"
#include "gtest/gtest.h"
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace
{
    std::vector<uint8> Hex(std::string const& text)
    {
        std::vector<uint8> out;
        for (size_t i = 0; i + 1 < text.size(); i += 2)
            out.push_back(static_cast<uint8>(std::stoul(text.substr(i, 2), nullptr, 16)));

        return out;
    }

    // frame_hello_module.bin: kind 1, bot 0, Hello 1.0, peer "mod-playerbots ac001f15"
    std::string const HELLO_MODULE_HEX =
        "01000000000000000021000000574e42570100000017006d6f642d706c61796572626f7473206163303031663135";

    // frame_apply.bin: kind 17, bot 5, the Apply for decision_b2
    std::string const APPLY_HEX =
        "1105000000000000003e000000070000003011000002001201a10103000708090061667465725f6275790704040073656c6c01a001"
        "1400030000f0480030f1070000000000004000000000";

    // The Apply body of frame_apply.bin, decoded in place
    bool DecodeBody(std::vector<uint8> body, BrainWire::Apply& apply, std::string& error)
    {
        apply.body = std::move(body);
        return BrainWire::DecodeApply(apply, error);
    }

    std::vector<uint8> ApplyFixtureBody()
    {
        std::vector<uint8> frame = Hex(APPLY_HEX);
        return std::vector<uint8>(frame.begin() + BrainWire::FRAME_HEADER_SIZE, frame.end());
    }

    // An Apply body: Seq 1, no timer, no wake opcodes, then count entries already encoded in entries
    std::vector<uint8> ApplyBody(uint16 count, std::vector<uint8> const& entries)
    {
        std::vector<uint8> body;
        BrainWire::Writer writer(body);
        writer.U32(1);
        writer.U32(BrainWire::NO_TIMER);
        writer.U16(0);
        writer.U16(count);
        writer.Bytes(entries.data(), entries.size());
        return body;
    }

    // Keeps BrainSlots::InUse balanced: every test slot taken is freed again
    struct TestSlot
    {
        BrainBot slot;

        explicit TestSlot(BrainSlotState state, uint64 guid = 5)
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            slot.ResetLocked();
            slot.guid.store(guid);
            slot.TakeLocked(state);
        }

        ~TestSlot()
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            if (slot.State() != BrainSlotState::Free)
                slot.FreeLocked();
        }
    };
}

TEST(BrainWireTest, HelloModuleFixture)
{
    std::vector<uint8> out;
    BrainWire::AppendHello(out, "mod-playerbots ac001f15");
    EXPECT_EQ(out, Hex(HELLO_MODULE_HEX));

    BrainWire::FrameHeader const header = BrainWire::ParseFrameHeader(out.data());
    EXPECT_EQ(header.kind, uint8(BrainWire::FrameKind::HelloModule));
    EXPECT_EQ(header.bot, 0u);
    EXPECT_EQ(header.length, out.size() - BrainWire::FRAME_HEADER_SIZE);

    // The same body is a valid Hello for the decoder (the Go Hello has the same layout)
    BrainWire::Hello hello;
    std::string error;
    EXPECT_EQ(BrainWire::DecodeHello(out.data() + BrainWire::FRAME_HEADER_SIZE, header.length, hello, error),
              BrainWire::HelloResult::Ok);
    EXPECT_EQ(hello.major, 1);
    EXPECT_EQ(hello.minor, 0);
    EXPECT_EQ(hello.peer, "mod-playerbots ac001f15");
}

TEST(BrainWireTest, HelloRejects)
{
    std::vector<uint8> body = Hex("574e42570100000017006d6f642d706c61796572626f7473206163303031663135");
    BrainWire::Hello hello;
    std::string error;

    std::vector<uint8> badMagic = body;
    badMagic[0] = 'X';
    EXPECT_EQ(BrainWire::DecodeHello(badMagic.data(), badMagic.size(), hello, error),
              BrainWire::HelloResult::BadMagic);

    std::vector<uint8> badMajor = body;
    badMajor[4] = 2;
    EXPECT_EQ(BrainWire::DecodeHello(badMajor.data(), badMajor.size(), hello, error),
              BrainWire::HelloResult::BadMajor);

    std::vector<uint8> otherMinor = body;
    otherMinor[6] = 7;
    EXPECT_EQ(BrainWire::DecodeHello(otherMinor.data(), otherMinor.size(), hello, error),
              BrainWire::HelloResult::Ok);
    EXPECT_EQ(hello.minor, 7);

    EXPECT_EQ(BrainWire::DecodeHello(body.data(), 3, hello, error), BrainWire::HelloResult::Malformed);
    EXPECT_EQ(BrainWire::DecodeHello(body.data(), body.size() - 1, hello, error),
              BrainWire::HelloResult::Malformed);

    // Bytes after the peer string are a later minor's fields: ignored
    std::vector<uint8> longer = body;
    longer.push_back(0x42);
    EXPECT_EQ(BrainWire::DecodeHello(longer.data(), longer.size(), hello, error), BrainWire::HelloResult::Ok);
}

TEST(BrainWireTest, ApplyFixture)
{
    std::vector<uint8> const frame = Hex(APPLY_HEX);
    ASSERT_EQ(frame.size(), 75u);
    BrainWire::FrameHeader const header = BrainWire::ParseFrameHeader(frame.data());
    EXPECT_EQ(header.kind, uint8(BrainWire::FrameKind::Apply));
    EXPECT_EQ(header.bot, 5u);
    EXPECT_EQ(header.length, 62u);
    EXPECT_TRUE(BrainWire::IsGoFrameLengthValid(header.length));

    BrainWire::Apply apply;
    std::string error;
    ASSERT_TRUE(DecodeBody(ApplyFixtureBody(), apply, error)) << error;
    EXPECT_EQ(apply.seq, 7u);
    EXPECT_EQ(apply.wakeAtMs, 4400u);
    EXPECT_EQ(apply.wakeOpcodes, (std::vector<uint16>{0x112, 0x1A1}));
    ASSERT_EQ(apply.entries.size(), 3u);

    EXPECT_EQ(apply.entries[0].type, BrainWire::EntryType::Mark);
    EXPECT_EQ(apply.entries[0].markerKind, 8);
    EXPECT_EQ(apply.entries[0].label, "after_buy");

    EXPECT_EQ(apply.entries[1].type, BrainWire::EntryType::Mark);
    EXPECT_EQ(apply.entries[1].markerKind, 4);
    EXPECT_EQ(apply.entries[1].label, "sell");

    BrainWire::ApplyEntry const& sell = apply.entries[2];
    EXPECT_EQ(sell.type, BrainWire::EntryType::Packet);
    EXPECT_EQ(sell.opcode, 0x1A0);  // CMSG_SELL_ITEM
    ASSERT_EQ(sell.payloadSize, 20);
    EXPECT_FALSE(sell.PayloadTooLong());
    std::vector<uint8> const payload(apply.Payload(sell), apply.Payload(sell) + sell.payloadSize);
    EXPECT_EQ(payload, Hex("030000f0480030f1070000000000004000000000"));
}

TEST(BrainWireTest, ApplyEveryEntryType)
{
    std::vector<uint8> entries;
    BrainWire::Writer writer(entries);
    writer.U8(uint8(BrainWire::EntryType::MoveTo));
    writer.F32(-8913.5f);
    writer.F32(-130.25f);
    writer.F32(82.5f);
    writer.U8(uint8(BrainWire::EntryType::Stop));
    writer.U8(uint8(BrainWire::EntryType::FaceObject));
    writer.U64(0xF1300002C4000001ull);
    writer.U8(uint8(BrainWire::EntryType::FaceAngle));
    writer.F32(1.5f);
    writer.U8(uint8(BrainWire::EntryType::Logout));
    writer.U8(uint8(BrainWire::EntryType::Packet));
    writer.U16(0x142);  // CMSG_ATTACKSTOP, empty
    writer.U16(0);
    std::vector<uint8> body = ApplyBody(6, entries);
    body.push_back(0x99);  // bytes after the last entry: ignored

    BrainWire::Apply apply;
    std::string error;
    ASSERT_TRUE(DecodeBody(body, apply, error)) << error;
    ASSERT_EQ(apply.entries.size(), 6u);
    EXPECT_EQ(apply.wakeAtMs, BrainWire::NO_TIMER);
    EXPECT_TRUE(apply.wakeOpcodes.empty());
    EXPECT_EQ(apply.entries[0].type, BrainWire::EntryType::MoveTo);
    EXPECT_EQ(apply.entries[0].x, -8913.5f);
    EXPECT_EQ(apply.entries[0].y, -130.25f);
    EXPECT_EQ(apply.entries[0].z, 82.5f);
    EXPECT_EQ(apply.entries[1].type, BrainWire::EntryType::Stop);
    EXPECT_EQ(apply.entries[2].type, BrainWire::EntryType::FaceObject);
    EXPECT_EQ(apply.entries[2].guid, 0xF1300002C4000001ull);
    EXPECT_EQ(apply.entries[3].type, BrainWire::EntryType::FaceAngle);
    EXPECT_EQ(apply.entries[3].angle, 1.5f);
    EXPECT_EQ(apply.entries[4].type, BrainWire::EntryType::Logout);
    EXPECT_EQ(apply.entries[5].type, BrainWire::EntryType::Packet);
    EXPECT_EQ(apply.entries[5].opcode, 0x142);
    EXPECT_EQ(apply.entries[5].payloadSize, 0);
}

TEST(BrainWireTest, ApplyMalformed)
{
    BrainWire::Apply apply;
    std::string error;

    // Truncated body: the packet payload runs past the end
    std::vector<uint8> truncated = ApplyFixtureBody();
    truncated.pop_back();
    EXPECT_FALSE(DecodeBody(truncated, apply, error));
    EXPECT_FALSE(error.empty());

    // Too short for the header fields
    EXPECT_FALSE(DecodeBody(Hex("07000000"), apply, error));

    // Unknown entry type: the first entry's type byte (after Seq, WakeAtMs, 2 opcodes and the count) set to 9
    std::vector<uint8> unknownType = ApplyFixtureBody();
    ASSERT_EQ(unknownType[16], uint8(BrainWire::EntryType::Mark));
    unknownType[16] = 9;
    EXPECT_FALSE(DecodeBody(unknownType, apply, error));

    // NaN and infinite coordinates
    std::vector<uint8> nan;
    BrainWire::Writer nanWriter(nan);
    nanWriter.U8(uint8(BrainWire::EntryType::MoveTo));
    nanWriter.F32(std::numeric_limits<float>::quiet_NaN());
    nanWriter.F32(0.0f);
    nanWriter.F32(0.0f);
    EXPECT_FALSE(DecodeBody(ApplyBody(1, nan), apply, error));

    std::vector<uint8> infinite;
    BrainWire::Writer infiniteWriter(infinite);
    infiniteWriter.U8(uint8(BrainWire::EntryType::FaceAngle));
    infiniteWriter.F32(std::numeric_limits<float>::infinity());
    EXPECT_FALSE(DecodeBody(ApplyBody(1, infinite), apply, error));

    // Wake opcodes not strictly ascending, repeated, or out of range
    EXPECT_FALSE(DecodeBody(Hex("01000000ffffffff0200a10112010000"), apply, error));
    EXPECT_FALSE(DecodeBody(Hex("01000000ffffffff0200120112010000"), apply, error));
    EXPECT_FALSE(DecodeBody(Hex("01000000ffffffff010021050000"), apply, error));
    EXPECT_TRUE(DecodeBody(Hex("01000000ffffffff010020050000"), apply, error)) << error;

    // More entries counted than present
    EXPECT_FALSE(DecodeBody(ApplyBody(2, {uint8(BrainWire::EntryType::Stop)}), apply, error));

    // Mark labels: invalid UTF-8, a NUL, longer than 4096 bytes
    EXPECT_FALSE(DecodeBody(ApplyBody(1, Hex("07080200c328")), apply, error));
    EXPECT_FALSE(DecodeBody(ApplyBody(1, Hex("0708010000")), apply, error));
    std::vector<uint8> longLabel = Hex("07080110");
    longLabel.resize(longLabel.size() + 0x1001, 'a');
    EXPECT_FALSE(DecodeBody(ApplyBody(1, longLabel), apply, error));

    // A Go frame body over 1 MiB is refused before it is read
    EXPECT_FALSE(BrainWire::IsGoFrameLengthValid(BrainWire::MAX_GO_FRAME_BODY + 1));
    EXPECT_TRUE(BrainWire::IsGoFrameLengthValid(BrainWire::MAX_GO_FRAME_BODY));
}

TEST(BrainWireTest, ApplyOversizePacketEntryIsKept)
{
    // Len 1025: decoded and kept, refused at the drain with reason 4, so the refusal is reported per entry
    for (uint16 size : {uint16(1024), uint16(1025)})
    {
        std::vector<uint8> entry;
        BrainWire::Writer writer(entry);
        writer.U8(uint8(BrainWire::EntryType::Packet));
        writer.U16(0x095);  // CMSG_MESSAGECHAT
        writer.U16(size);
        entry.resize(entry.size() + size, 0x41);
        entry.push_back(uint8(BrainWire::EntryType::Stop));

        BrainWire::Apply apply;
        std::string error;
        ASSERT_TRUE(DecodeBody(ApplyBody(2, entry), apply, error)) << error;
        ASSERT_EQ(apply.entries.size(), 2u);
        EXPECT_EQ(apply.entries[0].payloadSize, size);
        EXPECT_EQ(apply.entries[0].PayloadTooLong(), size > BrainWire::MAX_PACKET_ENTRY_PAYLOAD);
        EXPECT_EQ(apply.Payload(apply.entries[0])[size - 1], 0x41);
        EXPECT_EQ(apply.entries[1].type, BrainWire::EntryType::Stop);
    }
}

TEST(BrainWireTest, DetachReason)
{
    std::string reason;
    std::string error;
    std::vector<uint8> body = Hex("0f00696e70726f632073687574646f776e");  // "inproc shutdown"
    ASSERT_TRUE(BrainWire::DecodeReason(body.data(), body.size(), reason, error)) << error;
    EXPECT_EQ(reason, "inproc shutdown");
    EXPECT_FALSE(BrainWire::DecodeReason(body.data(), body.size() - 1, reason, error));
}

TEST(BrainWireTest, ModuleFrames)
{
    std::vector<uint8> out;
    BrainWire::AppendAttached(out, 5, "ACC", "Boti", "solo", true);
    EXPECT_EQ(out, Hex("0205000000000000001200000003004143430400426f74690400736f6c6f01"));

    out.clear();
    uint8 const view[] = {1, 2, 3};
    BrainWire::AppendView(out, 5, view, sizeof(view));
    EXPECT_EQ(out, Hex("03050000000000000003000000010203"));

    out.clear();
    uint8 const payload[] = {0xAA, 0xBB};
    BrainWire::AppendPacket(out, 5, BrainWire::PacketDir::ServerToClient, 4150, 0x1A0, payload, sizeof(payload));
    EXPECT_EQ(out, Hex("040500000000000000090000000136100000a001aabb"));

    out.clear();
    BrainWire::AppendDetached(out, 5, "logout");
    EXPECT_EQ(out, Hex("0505000000000000000800000006006c6f676f7574"));

    out.clear();
    BrainWire::AppendError(out, 5, BrainWire::ErrorCode::TapBacklog, "tap backlog over 64 MiB");
    EXPECT_EQ(out, Hex("0605000000000000001b00000001001700746170206261636b6c6f67206f766572203634204d6942"));

    out.clear();
    BrainWire::AppendMarkApplied(out, 5, 7, 8, "after_buy", 4200);
    EXPECT_EQ(out, Hex("070500000000000000140000000700000008090061667465725f62757968100000"));

    out.clear();
    BrainWire::AppendDrainRefused(out, 5, 7, 2, BrainWire::Refusal::PayloadTooLong);
    EXPECT_EQ(out, Hex("0805000000000000000700000007000000020004"));

    // Frames concatenate: one bot's queue is their append order
    out.clear();
    BrainWire::AppendDetached(out, 5, "a");
    BrainWire::AppendDetached(out, 6, "b");
    ASSERT_EQ(out.size(), 2 * (BrainWire::FRAME_HEADER_SIZE + 3));
    EXPECT_EQ(BrainWire::ParseFrameHeader(out.data() + BrainWire::FRAME_HEADER_SIZE + 3).bot, 6u);
}

TEST(BrainWireTest, Primitives)
{
    std::vector<uint8> out;
    BrainWire::Writer writer(out);
    writer.U8(0x12);
    writer.U16(0x3456);
    writer.U32(0x789ABCDE);
    writer.U64(0x0102030405060708ull);
    writer.I32(-1);
    writer.F32(-0.0f);
    writer.Bool(true);
    writer.Str("\xc3\xa9");  // e acute
    EXPECT_EQ(out, Hex("125634debc9a780807060504030201ffffffff0000008001" "0200c3a9"));

    BrainWire::Reader reader(out.data(), out.size());
    EXPECT_EQ(reader.U8(), 0x12);
    EXPECT_EQ(reader.U16(), 0x3456);
    EXPECT_EQ(reader.U32(), 0x789ABCDEu);
    EXPECT_EQ(reader.U64(), 0x0102030405060708ull);
    EXPECT_EQ(reader.I32(), -1);
    float const negativeZero = reader.F32();
    EXPECT_EQ(negativeZero, 0.0f);
    EXPECT_TRUE(std::signbit(negativeZero));  // -0.0 is kept as written
    EXPECT_TRUE(reader.Bool());
    EXPECT_EQ(reader.Str(), "\xc3\xa9");
    EXPECT_TRUE(reader.Ok());
    EXPECT_EQ(reader.Offset(), out.size());

    // A read past the end fails, and the error sticks
    EXPECT_EQ(reader.U8(), 0);
    EXPECT_FALSE(reader.Ok());
    EXPECT_EQ(reader.U16(), 0);

    // bool is 0 or 1; no Go-to-module frame carries one, so only the primitive is tested
    uint8 const badBool[] = {2};
    BrainWire::Reader boolReader(badBool, sizeof(badBool));
    EXPECT_FALSE(boolReader.Bool());
    EXPECT_FALSE(boolReader.Ok());
}

TEST(BrainWireTest, StringsCutAtUtf8Boundary)
{
    std::string text(BrainWire::MAX_STR - 1, 'a');
    text += "\xc3\xa9";  // two bytes across the 4096 limit
    std::vector<uint8> out;
    BrainWire::Writer writer(out);
    writer.Str(text);
    BrainWire::Reader reader(out.data(), out.size());
    EXPECT_EQ(reader.Str(), std::string(BrainWire::MAX_STR - 1, 'a'));
    EXPECT_TRUE(reader.Ok());
}

TEST(BrainWireTest, Utf8Validation)
{
    auto valid = [](std::string const& hex)
    {
        std::vector<uint8> bytes = Hex(hex);
        return BrainWire::IsValidUtf8(bytes.data(), bytes.size());
    };

    EXPECT_TRUE(valid(""));
    EXPECT_TRUE(valid("616263"));
    EXPECT_TRUE(valid("c3a9"));      // e acute
    EXPECT_TRUE(valid("e282ac"));    // euro sign
    EXPECT_TRUE(valid("f09f9880"));  // U+1F600
    EXPECT_TRUE(valid("f48fbfbf"));  // U+10FFFF
    EXPECT_FALSE(valid("c080"));     // overlong
    EXPECT_FALSE(valid("e08080"));   // overlong
    EXPECT_FALSE(valid("eda080"));   // surrogate
    EXPECT_FALSE(valid("f4908080"));  // above U+10FFFF
    EXPECT_FALSE(valid("c3"));        // truncated
    EXPECT_FALSE(valid("c328"));      // bad continuation
    EXPECT_FALSE(valid("80"));        // lone continuation
    EXPECT_FALSE(valid("ff"));
}

TEST(BrainSlotTest, BacklogOverflowLeavesOnlyTheError)
{
    TestSlot test(BrainSlotState::Attached, 5);
    BrainBot& slot = test.slot;
    std::lock_guard<std::mutex> lock(slot.mutex);

    uint8 const payload[40] = {};
    BrainWire::AppendPacket(slot.front, 5, BrainWire::PacketDir::ServerToClient, 0, 0x1A0, payload, sizeof(payload));
    EXPECT_TRUE(slot.CheckBacklogLocked(100));
    EXPECT_EQ(slot.State(), BrainSlotState::Attached);

    BrainWire::AppendPacket(slot.front, 5, BrainWire::PacketDir::ServerToClient, 0, 0x1A0, payload, sizeof(payload));
    EXPECT_FALSE(slot.CheckBacklogLocked(100));
    EXPECT_EQ(slot.State(), BrainSlotState::Broken);

    // The unsent frames are gone; an Error code 1 frame carrying the bot's GUID replaces them
    std::vector<uint8> expected;
    BrainWire::AppendError(expected, 5, BrainWire::ErrorCode::TapBacklog, "tap backlog over 64 MiB");
    EXPECT_EQ(slot.front, expected);
}

TEST(BrainSlotTest, ApplyCheck)
{
    TestSlot test(BrainSlotState::Attached, 5);
    BrainBot& slot = test.slot;
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.linkGen.store(2);
    slot.seq = 3;
    slot.outstanding = true;
    slot.outstandingSeq = 3;

    EXPECT_EQ(slot.CheckApplyLocked(3, 2), BrainApplyCheck::Accept);
    EXPECT_EQ(slot.CheckApplyLocked(2, 2), BrainApplyCheck::Stale);  // below the outstanding view
    EXPECT_EQ(slot.CheckApplyLocked(4, 2), BrainApplyCheck::Ahead);  // beyond the last view
    EXPECT_EQ(slot.CheckApplyLocked(3, 1), BrainApplyCheck::Stale);  // from an older link

    slot.applyQueued = true;
    EXPECT_EQ(slot.CheckApplyLocked(3, 2), BrainApplyCheck::Duplicate);

    slot.applyQueued = false;
    slot.outstanding = false;  // drained
    EXPECT_EQ(slot.CheckApplyLocked(3, 2), BrainApplyCheck::Stale);

    // A slot not attached never makes an Apply an error, whatever its Seq: the bot may be logged out and re-added
    slot.state.store(BrainSlotState::Registered);
    slot.seq = 0;
    EXPECT_EQ(slot.CheckApplyLocked(5, 2), BrainApplyCheck::Stale);
    slot.state.store(BrainSlotState::Doomed);
    EXPECT_EQ(slot.CheckApplyLocked(3, 2), BrainApplyCheck::Stale);
}

TEST(BrainSlotTest, ResetKeepsCapacity)
{
    TestSlot test(BrainSlotState::Attached, 5);
    BrainBot& slot = test.slot;
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.front.resize(4096);
    slot.back.resize(8);
    slot.seq = 9;
    slot.outstanding = true;
    slot.wakeAtMs = 77;
    slot.wakeSet.set(0x112);
    slot.views = 4;

    slot.ResetLocked();
    EXPECT_TRUE(slot.front.empty());
    EXPECT_GE(slot.front.capacity(), 4096u);
    EXPECT_EQ(slot.back.size(), 8u);  // the link thread's buffer is not the registration's to touch
    EXPECT_EQ(slot.seq, 0u);
    EXPECT_FALSE(slot.outstanding);
    EXPECT_EQ(slot.wakeAtMs, 0u);  // the first view is built at the first update
    EXPECT_FALSE(slot.wakeSet.any());
    EXPECT_EQ(slot.views.load(), 0u);
}

TEST(BrainSlotTest, TransitionsWithoutALink)
{
    BrainMgr& mgr = BrainMgr::Instance();
    uint32 const inUse = BrainSlots::InUse.load();

    // No link: registration is refused before any slot is taken
    EXPECT_NE(mgr.CanRegister(ObjectGuid(uint64(5))), nullptr);
    EXPECT_EQ(mgr.Register(ObjectGuid(uint64(5)), "ACC", "Boti", "solo", true), nullptr);

    TestSlot test(BrainSlotState::Registered, 5);
    BrainBot& slot = test.slot;
    EXPECT_EQ(BrainSlots::InUse.load(), inUse + 1);
    EXPECT_TRUE(BrainMgr::AnySlots());

    // Only a Registered slot binds a session; the pointer is a key, never dereferenced
    WorldSession* session = reinterpret_cast<WorldSession*>(uintptr_t(0x1000));
    mgr.BindSession(slot, session);
    EXPECT_EQ(slot.session.load(), session);

    // Registered to Attached at login; a second attach finds nothing to do
    EXPECT_EQ(mgr.Attach(slot, nullptr), BrainMgr::AttachResult::Attached);
    EXPECT_EQ(slot.State(), BrainSlotState::Attached);
    mgr.BindSession(slot, nullptr);  // ignored once attached
    EXPECT_EQ(slot.session.load(), session);

    // A doomed slot still attaches (brain mode until its queued logout) and stays doomed
    slot.state.store(BrainSlotState::Doomed);
    EXPECT_EQ(mgr.Attach(slot, nullptr), BrainMgr::AttachResult::Doomed);
    EXPECT_EQ(slot.State(), BrainSlotState::Doomed);

    // With the link not Ready nobody is told: release frees at once and drops the unsent frames
    slot.front.assign(10, 0xAB);
    mgr.Release(slot, "logout");
    EXPECT_EQ(slot.State(), BrainSlotState::Free);
    EXPECT_EQ(slot.session.load(), nullptr);
    EXPECT_TRUE(slot.front.empty());
    EXPECT_NE(slot.releasedMs, 0u);
    EXPECT_EQ(BrainSlots::InUse.load(), inUse);

    // A second exit path is harmless
    mgr.Release(slot, "login failed");
    EXPECT_EQ(slot.State(), BrainSlotState::Free);
    EXPECT_EQ(BrainSlots::InUse.load(), inUse);
    EXPECT_EQ(mgr.Attach(slot, nullptr), BrainMgr::AttachResult::Released);

    // Releasing waits for the link thread; release does nothing more to it
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        slot.TakeLocked(BrainSlotState::Releasing);
    }
    mgr.Release(slot, "logout");
    EXPECT_EQ(slot.State(), BrainSlotState::Releasing);
}
