/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The brain view encoder against the golden view fixtures of wow-next docs/BRAIN-WIRE.md 9.1 (T-B8's
// brain/testdata), and the pure rules of the view builder. Each view is filled from the content listed in 9.1, not
// from the bytes. The fixture bytes are embedded (the hex of 9.1 plus its zero runs) and checked against the SHA-256
// of 9.1 first, so this copy cannot drift from the files.

#include "BrainViewData.h"
#include "BrainViewWire.h"
#include "CryptoHash.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace
{
constexpr uint64 SELF_GUID = 0x5;
constexpr uint64 GM_GUID = 0x6;
constexpr uint64 VENDOR_GUID = 0xF1300048F0000003;
constexpr uint64 BOAR_GUID = 0xF1300002C4000001;
constexpr uint64 CHEST_GUID = 0xF1100001B3000007;
constexpr uint64 RUBY_GUID = 0x4000000000000007;
constexpr uint64 ITEM_39_GUID = 0x4000000000000008;

std::vector<uint8> FromHex(std::string const& hex)
{
    auto const nibble = [](char c) -> uint8
    {
        if (c >= '0' && c <= '9')
            return uint8(c - '0');
        return uint8(c - 'a' + 10);
    };
    std::vector<uint8> bytes;
    bytes.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        bytes.push_back(uint8((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    return bytes;
}

// A fixture file: the bytes up to the Buyback section header, the 240 zero bytes of the Buyback body, the Quests
// section header and its 500 zero bytes, then the rest (BRAIN-WIRE.md 9.1).
std::vector<uint8> Reassemble(std::string const& head, std::string const& tail)
{
    std::vector<uint8> file = FromHex(head);
    file.insert(file.end(), 240, 0);
    std::vector<uint8> const questsHeader = FromHex("05f4010000");
    file.insert(file.end(), questsHeader.begin(), questsHeader.end());
    file.insert(file.end(), 500, 0);
    std::vector<uint8> const rest = FromHex(tail);
    file.insert(file.end(), rest.begin(), rest.end());
    return file;
}

void ExpectSha256(std::vector<uint8> const& file, std::string const& expectedHex)
{
    Acore::Crypto::SHA256::Digest const digest = Acore::Crypto::SHA256::GetDigestOf(file.data(), file.size());
    std::vector<uint8> const expected = FromHex(expectedHex);
    ASSERT_EQ(expected.size(), digest.size());
    EXPECT_TRUE(std::equal(digest.begin(), digest.end(), expected.begin()));
}

// The module's part of a view: every section before the first tag of 0x20 or above (BRAIN-WIRE.md 3).
std::vector<uint8> ModuleSections(std::vector<uint8> const& file)
{
    std::size_t at = 0;
    while (at + 5 <= file.size() && file[at] < 0x20)
    {
        uint32 const length = uint32(file[at + 1]) | (uint32(file[at + 2]) << 8) | (uint32(file[at + 3]) << 16) |
                              (uint32(file[at + 4]) << 24);
        at += 5 + length;
    }
    return std::vector<uint8>(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(at));
}

// The Self section of view_minimal; the other views change a few fields.
BrainViewSelf MinimalSelf()
{
    BrainViewSelf self;
    self.Guid = SELF_GUID;
    self.X = -8913.5f;
    self.Y = -130.25f;
    self.Z = 82.5f;
    self.O = 1.5f;
    self.Moving = false;
    self.Health = 100;
    self.MaxHealth = 100;
    self.PowerType = 0;
    self.Power[0] = 50;
    self.MaxPower[0] = 50;
    self.Level = 1;
    self.XP = 0;
    self.NextLevelXP = 400;
    self.Money = 0;
    self.Race = 1;
    self.Class = 5;
    self.Gender = 0;
    self.FactionTemplate = 1;
    self.UnitFlags = 0x8;
    self.DynamicFlags = 0;
    self.PlayerFlags = 0;
    self.Target = 0;
    self.StandState = 0;
    self.Dead = false;
    return self;
}

BrainViewItem RubyStack()
{
    BrainViewItem item;
    item.Bag = 255;
    item.Slot = 23;
    item.Guid = RUBY_GUID;
    item.Entry = 36918;
    item.Count = 2;
    return item;
}

BrainViewUnit GameMaster()
{
    BrainViewUnit gm;
    gm.Guid = GM_GUID;
    gm.Entry = 0;
    gm.Kind = BRAIN_UNIT_KIND_PLAYER;
    gm.X = -8915.0f;
    gm.Y = -125.0f;
    gm.Z = 82.5f;
    gm.O = 0.0f;
    gm.Health = 5000;
    gm.MaxHealth = 5000;
    gm.Level = 80;
    gm.FactionTemplate = 1;
    gm.UnitFlags = 0x8;
    gm.NpcFlags = 0;
    gm.DynamicFlags = 0;
    gm.PlayerFlags = 0x8;
    gm.Target = SELF_GUID;
    gm.Dead = false;
    return gm;
}

std::vector<uint8> Encode(BrainViewData const& data)
{
    std::vector<uint8> out;
    EncodeBrainView(data, out);
    return out;
}

// clang-format off
std::string const MINIMAL_HEAD =
    "010e00000001000000000000000000000000000287000000050000000000000000460bc6004002c30000a5420000c03f00640000"
    "00640000000032000000000000000000000000000000000000000000000000000000320000000000000000000000000000000000"
    "00000000000000000000010000000000000090010000000000000105000100000008000000000000000000000000000000000000"
    "00000003040000000000000004f0000000";
std::string const MINIMAL_TAIL =
    "060200000000000702000000000008020000000000200c000000000000000c000000090000002102000000000022020000000000"
    "23020000000000241600000000000000000000000000000000000000000000000000251000000000000000000000000000000000"
    "000000260b0000000000000000000000000000300400000000000000";
std::string const B2_VENDOR_HEAD =
    "010e00000007000000681000000000000000000287000000050000000000000000460bc6004002c30000a5420000c03f00640000"
    "00640000000032000000000000000000000000000000000000000000000000000000320000000000000000000000000000000000"
    "000000000000000000000100000000000000900100000c2700000105000100000008000000000000000000000000000000000000"
    "00000003380000000200ff17070000000000004036900000020000000000000000000000ff180800000000000040270000000100"
    "00001900000019000000000004f0000000";
std::string const B2_VENDOR_TAIL =
    "068e000000020006000000000000000000000003004c0bc60000fac20000a5420000000088130000881300005000000001000000"
    "08000000000000000000000008000000050000000000000000030000f0480030f1f04800000100380bc6000000c30080a4420000"
    "504068100000681000001e0000002300000000000000810000000000000000000000000000000000000000072200000001000500"
    "00000000000000db040000390100050000000000000040771b00d8661b0008020000000000200c000000000000000c0000000900"
    "00002112000000040051000000cb0000004902000002080000220200000000002302000000000024160000000000000000000000"
    "0000000000000000000000000000251000000000000000000000000000000000000000263b00000001030000f0480030f1020001"
    "00000027000000ffffffff040000000100000000000000020000009f000000ffffffff0500000005000000000000003050000000"
    "00000300103c0f00000a00030000f0480030f1020011361000001400030000f0480030f101000000ffffffff0100000015361000"
    "0019000100000000000000ff18000000270000000100000001000000";
std::string const B4_COMBAT_HEAD =
    "010e0000001700000048ee00000000000000000287000000050000000000000000460bc6004002c30000a5420000c03f00b40000"
    "00fa0000000078000000000000000000000000000000000000000000000000000000c80000000000000000000000000000000000"
    "000000000000000000000a000000e2040000b01d00008c00000001050001000000080008000000000000000000010000c4020030"
    "f10000031e0000000100ff17070000000000004036900000020000000000000000000000000004f0000000";
std::string const B4_COMBAT_TAIL =
    "068e000000020006000000000000000000000003004c0bc60000fac20000a5420000000088130000881300005000000001000000"
    "08000000000000000000000008000000050000000000000000010000c4020030f1c40200000100260bc6000003c30000a4420000"
    "90400000000078000000050000000700000000000000000000000d00000000000000000000000000000001070200000000000826"
    "0000000100070000b3010010f1c306000000100bc600000cc30000a2420000003f0103000000000000200c000000000000000c00"
    "0000090000002112000000040051000000cb00000049020000020800002202000000000023020000000000241600000000000000"
    "000000000000000000000000000000000000251a00000001010000c4020030f10107000000010000010300000100000000260b00"
    "000000000000000000000000003050000000000003000854ec00001d00020000000500000000000000010000c4020030f10e0000"
    "0003000000010754ec000010000500000000000000010000c4020030f10b16ee00000a00010000c4020030f10100";
// clang-format on
}  // namespace

TEST(BrainViewWireTest, Minimal)
{
    std::vector<uint8> const file = Reassemble(MINIMAL_HEAD, MINIMAL_TAIL);
    ASSERT_EQ(file.size(), 1050u);
    ExpectSha256(file, "0b48ba13248425b4d302a39ef0936ba6ed54f2d38d82ac006bc5b5e2989a27dd");

    BrainViewData data;
    data.Header.Seq = 1;
    data.Header.NowMs = 0;
    data.Self = MinimalSelf();

    std::vector<uint8> const expected = ModuleSections(file);
    EXPECT_EQ(expected.size(), 939u);
    EXPECT_EQ(Encode(data), expected);
}

TEST(BrainViewWireTest, B2Vendor)
{
    std::vector<uint8> const file = Reassemble(B2_VENDOR_HEAD, B2_VENDOR_TAIL);
    ASSERT_EQ(file.size(), 1414u);
    ExpectSha256(file, "f4dfadc00af2962e4d11f999daa3627e372822f034482d7031d749af749b7a07");

    BrainViewData data;
    data.Header.Seq = 7;
    data.Header.NowMs = 4200;
    data.Self = MinimalSelf();
    data.Self.Money = 9996;

    data.Items.push_back(RubyStack());
    BrainViewItem item39;
    item39.Bag = 255;
    item39.Slot = 24;
    item39.Guid = ITEM_39_GUID;
    item39.Entry = 39;
    item39.Count = 1;
    item39.Durability = 25;
    item39.MaxDurability = 25;
    data.Items.push_back(item39);

    BrainViewUnit vendor;
    vendor.Guid = VENDOR_GUID;
    vendor.Entry = 18672;
    vendor.Kind = BRAIN_UNIT_KIND_CREATURE;
    vendor.X = -8910.0f;
    vendor.Y = -128.0f;
    vendor.Z = 82.25f;
    vendor.O = 3.25f;
    vendor.Health = 4200;
    vendor.MaxHealth = 4200;
    vendor.Level = 30;
    vendor.FactionTemplate = 35;
    vendor.UnitFlags = 0;
    vendor.NpcFlags = 0x81;
    vendor.DynamicFlags = 0;
    vendor.PlayerFlags = 0;
    vendor.Target = 0;
    vendor.Dead = false;
    data.Units.push_back(GameMaster());
    data.Units.push_back(vendor);

    BrainViewAura aura;
    aura.Owner = SELF_GUID;
    aura.Slot = 0;
    aura.Spell = 1243;
    aura.Flags = 0x39;
    aura.CasterLevel = 1;
    aura.Stacks = 0;
    aura.Caster = SELF_GUID;
    aura.MaxDurationMs = 1800000;
    aura.RemainingMs = 1795800;
    data.Auras.push_back(aura);

    std::vector<uint8> const expected = ModuleSections(file);
    EXPECT_EQ(expected.size(), 1163u);
    EXPECT_EQ(Encode(data), expected);
}

TEST(BrainViewWireTest, B4Combat)
{
    std::vector<uint8> const file = Reassemble(B4_COMBAT_HEAD, B4_COMBAT_TAIL);
    ASSERT_EQ(file.size(), 1354u);
    ExpectSha256(file, "5105e88acff707fd56d6c390e0b898e0218ac6078afffaa65e1aa6f171410368");

    BrainViewData data;
    data.Header.Seq = 23;
    data.Header.NowMs = 61000;
    data.Self = MinimalSelf();
    data.Self.Level = 10;
    data.Self.Health = 180;
    data.Self.MaxHealth = 250;
    data.Self.Power[0] = 120;
    data.Self.MaxPower[0] = 200;
    data.Self.XP = 1250;
    data.Self.NextLevelXP = 7600;
    data.Self.Money = 140;
    data.Self.UnitFlags = 0x80008;
    data.Self.Target = BOAR_GUID;

    data.Items.push_back(RubyStack());

    BrainViewUnit boar;
    boar.Guid = BOAR_GUID;
    boar.Entry = 708;
    boar.Kind = BRAIN_UNIT_KIND_CREATURE;
    boar.X = -8905.5f;
    boar.Y = -131.0f;
    boar.Z = 82.0f;
    boar.O = 4.5f;
    boar.Health = 0;
    boar.MaxHealth = 120;
    boar.Level = 5;
    boar.FactionTemplate = 7;
    boar.UnitFlags = 0;
    boar.NpcFlags = 0;
    boar.DynamicFlags = 0x0D;
    boar.PlayerFlags = 0;
    boar.Target = 0;
    boar.Dead = true;
    data.Units.push_back(GameMaster());
    data.Units.push_back(boar);

    BrainViewGameObject chest;
    chest.Guid = CHEST_GUID;
    chest.Entry = 1731;
    chest.X = -8900.0f;
    chest.Y = -140.0f;
    chest.Z = 81.0f;
    chest.O = 0.5f;
    chest.State = 1;
    chest.Type = 3;
    chest.Flags = 0;
    chest.DynFlags = 0;
    data.GameObjects.push_back(chest);

    std::vector<uint8> const expected = ModuleSections(file);
    EXPECT_EQ(expected.size(), 1141u);
    EXPECT_EQ(Encode(data), expected);
}

// The encoder appends, so a caller may put a frame header in front; the header counts land at the right place.
TEST(BrainViewWireTest, AppendsAndWritesHeaderCounts)
{
    BrainViewData data;
    data.Header.Seq = 0x01020304;
    data.Header.NowMs = 0x0A0B0C0D;
    data.Header.UnitsCut = 0x1122;
    data.Header.ObjectsCut = 0x3344;
    data.Header.Unreadable = 0x5566;

    std::vector<uint8> out = {0xEE, 0xFF};
    EncodeBrainView(data, out);
    std::vector<uint8> const header = FromHex("010e000000040302010d0c0b0a2211443366550287000000");
    ASSERT_GT(out.size(), header.size() + 2);
    EXPECT_EQ(out[0], 0xEE);
    EXPECT_EQ(out[1], 0xFF);
    EXPECT_TRUE(std::equal(header.begin(), header.end(), out.begin() + 2));

    data.Clear();
    EXPECT_EQ(data.Header.Seq, 0u);
    EXPECT_EQ(Encode(data).size(), 939u);  // an empty view is the size of view_minimal's module part
}

TEST(BrainViewWireTest, UnitKind)
{
    EXPECT_EQ(BrainUnitKind(GM_GUID, true), BRAIN_UNIT_KIND_PLAYER);
    EXPECT_EQ(BrainUnitKind(0xF140000100000002, false), BRAIN_UNIT_KIND_PET);
    EXPECT_EQ(BrainUnitKind(VENDOR_GUID, false), BRAIN_UNIT_KIND_CREATURE);
    EXPECT_EQ(BrainUnitKind(0xF150000100000002, false), BRAIN_UNIT_KIND_CREATURE);  // vehicle
}

TEST(BrainViewWireTest, Dead)
{
    EXPECT_TRUE(BrainUnitDead(0, BRAIN_UNIT_KIND_CREATURE, 0));
    EXPECT_FALSE(BrainUnitDead(1, BRAIN_UNIT_KIND_CREATURE, 0x10));  // the ghost flag is a player flag
    EXPECT_TRUE(BrainUnitDead(1, BRAIN_UNIT_KIND_PLAYER, 0x10));     // a released ghost has health 1
    EXPECT_FALSE(BrainUnitDead(5000, BRAIN_UNIT_KIND_PLAYER, 0x8));
}

TEST(BrainViewWireTest, AuraFlags)
{
    // view_b2_vendor's aura: effect 0, self-cast, positive; 30 min duration shown
    EXPECT_EQ(BrainAuraFlags(0x19, 1800000, false, false), 0x39);
    EXPECT_EQ(BrainAuraFlags(0x19, 1800000, true, false), 0x19);  // SPELL_ATTR5_DO_NOT_DISPLAY_DURATION
    EXPECT_EQ(BrainAuraFlags(0x19, 0, false, false), 0x19);
    EXPECT_EQ(BrainAuraFlags(0x19, -1, false, false), 0x19);
    EXPECT_EQ(BrainAuraFlags(0x11, 0, false, true), 0x01);     // another paladin's aura is not shown positive
    EXPECT_EQ(BrainAuraFlags(0x81, 5000, false, true), 0xA1);  // a negative aura keeps its bit
    EXPECT_TRUE(BrainAuraHasDuration(0x39));
    EXPECT_FALSE(BrainAuraHasDuration(0x19));
}

TEST(BrainViewWireTest, KeepNearestCapAndOrder)
{
    int objects[5] = {};
    std::vector<BrainViewCandidate<int>> candidates = {
        {400.0, 50, &objects[0]}, {100.0, 40, &objects[1]}, {100.0, 30, &objects[2]},
        {900.0, 10, &objects[3]}, {400.0, 20, &objects[4]},
    };

    // The two nearest are both at 100; then 400 with GUIDs 20 and 50, so the GUID tie keeps 20
    EXPECT_EQ(BrainKeepNearest(candidates, 3), 2u);
    ASSERT_EQ(candidates.size(), 3u);
    EXPECT_EQ(candidates[0].Guid, 20u);
    EXPECT_EQ(candidates[1].Guid, 30u);
    EXPECT_EQ(candidates[2].Guid, 40u);
    EXPECT_EQ(candidates[0].Object, &objects[4]);

    // Under the cap nothing is cut and the list is sorted by GUID
    EXPECT_EQ(BrainKeepNearest(candidates, 64), 0u);
    ASSERT_EQ(candidates.size(), 3u);
    EXPECT_EQ(candidates[0].Guid, 20u);

    EXPECT_EQ(BrainKeepNearest(candidates, 0), 3u);
    EXPECT_TRUE(candidates.empty());
}

TEST(BrainViewWireTest, SaturateU16)
{
    EXPECT_EQ(BrainSaturateU16(0), 0);
    EXPECT_EQ(BrainSaturateU16(0xFFFF), 0xFFFF);
    EXPECT_EQ(BrainSaturateU16(0x10000), 0xFFFF);
}
