/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainWire.h"
#include <cmath>
#include <cstring>

namespace BrainWire
{
    bool IsValidUtf8(uint8 const* data, size_t size)
    {
        size_t i = 0;
        while (i < size)
        {
            uint8 const lead = data[i];
            if (lead < 0x80)
            {
                ++i;
                continue;
            }

            size_t extra = 0;
            uint8 low = 0x80;
            uint8 high = 0xBF;
            if (lead >= 0xC2 && lead <= 0xDF)
                extra = 1;
            else if (lead >= 0xE0 && lead <= 0xEF)
            {
                extra = 2;
                if (lead == 0xE0)
                    low = 0xA0;  // overlong
                else if (lead == 0xED)
                    high = 0x9F;  // surrogates
            }
            else if (lead >= 0xF0 && lead <= 0xF4)
            {
                extra = 3;
                if (lead == 0xF0)
                    low = 0x90;  // overlong
                else if (lead == 0xF4)
                    high = 0x8F;  // above U+10FFFF
            }
            else
                return false;

            if (size - i <= extra)
                return false;

            if (data[i + 1] < low || data[i + 1] > high)
                return false;

            for (size_t k = 2; k <= extra; ++k)
                if (data[i + k] < 0x80 || data[i + k] > 0xBF)
                    return false;

            i += extra + 1;
        }

        return true;
    }

    void Writer::U16(uint16 value)
    {
        _out.push_back(static_cast<uint8>(value));
        _out.push_back(static_cast<uint8>(value >> 8));
    }

    void Writer::U32(uint32 value)
    {
        for (int shift = 0; shift < 32; shift += 8)
            _out.push_back(static_cast<uint8>(value >> shift));
    }

    void Writer::U64(uint64 value)
    {
        for (int shift = 0; shift < 64; shift += 8)
            _out.push_back(static_cast<uint8>(value >> shift));
    }

    void Writer::F32(float value)
    {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        U32(bits);
    }

    void Writer::Str(std::string_view value)
    {
        size_t size = value.size();
        if (size > MAX_STR)
        {
            size = MAX_STR;
            while (size > 0 && (static_cast<uint8>(value[size]) & 0xC0) == 0x80)
                --size;
        }

        U16(static_cast<uint16>(size));
        Bytes(reinterpret_cast<uint8 const*>(value.data()), size);
    }

    void Writer::Bytes(uint8 const* data, size_t size)
    {
        if (size != 0)
            _out.insert(_out.end(), data, data + size);
    }

    size_t Writer::BeginFrame(FrameKind kind, uint64 bot)
    {
        U8(static_cast<uint8>(kind));
        U64(bot);
        size_t const lengthAt = _out.size();
        U32(0);
        return lengthAt;
    }

    void Writer::EndFrame(size_t lengthAt)
    {
        uint32 const length = static_cast<uint32>(_out.size() - lengthAt - 4);
        for (size_t i = 0; i < 4; ++i)
            _out[lengthAt + i] = static_cast<uint8>(length >> (8 * i));
    }

    void Reader::Fail(char const* what)
    {
        if (_error.empty())
            _error = std::string(what) + " at byte " + std::to_string(_offset);
    }

    uint8 const* Reader::Take(size_t size, char const* what)
    {
        if (!_error.empty())
            return nullptr;

        if (size > _size - _offset)
        {
            Fail(what);
            return nullptr;
        }

        uint8 const* at = _data + _offset;
        _offset += size;
        return at;
    }

    uint8 Reader::U8()
    {
        uint8 const* at = Take(1, "short u8");
        return at ? at[0] : 0;
    }

    uint16 Reader::U16()
    {
        uint8 const* at = Take(2, "short u16");
        return at ? static_cast<uint16>(at[0] | (at[1] << 8)) : 0;
    }

    uint32 Reader::U32()
    {
        uint8 const* at = Take(4, "short u32");
        if (!at)
            return 0;

        uint32 value = 0;
        for (int i = 3; i >= 0; --i)
            value = (value << 8) | at[i];

        return value;
    }

    uint64 Reader::U64()
    {
        uint8 const* at = Take(8, "short u64");
        if (!at)
            return 0;

        uint64 value = 0;
        for (int i = 7; i >= 0; --i)
            value = (value << 8) | at[i];

        return value;
    }

    float Reader::F32()
    {
        uint32 const bits = U32();
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        if (!std::isfinite(value))
        {
            Fail("non-finite f32");
            return 0.0f;
        }

        return value;
    }

    bool Reader::Bool()
    {
        uint8 const value = U8();
        if (value > 1)
        {
            Fail("bool not 0 or 1");
            return false;
        }

        return value == 1;
    }

    std::string Reader::Str()
    {
        uint16 const size = U16();
        if (size > MAX_STR)
        {
            Fail("string over 4096 bytes");
            return {};
        }

        uint8 const* at = Take(size, "short string");
        if (!at)
            return {};

        if (!IsValidUtf8(at, size))
        {
            Fail("invalid UTF-8");
            return {};
        }

        if (std::memchr(at, 0, size) != nullptr)
        {
            Fail("NUL in string");
            return {};
        }

        return std::string(reinterpret_cast<char const*>(at), size);
    }

    FrameHeader ParseFrameHeader(uint8 const* data)
    {
        Reader reader(data, FRAME_HEADER_SIZE);
        FrameHeader header;
        header.kind = reader.U8();
        header.bot = reader.U64();
        header.length = reader.U32();
        return header;
    }

    void AppendHello(std::vector<uint8>& out, std::string_view peer)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::HelloModule, 0);
        writer.Bytes(reinterpret_cast<uint8 const*>(HELLO_MAGIC), sizeof(HELLO_MAGIC));
        writer.U16(WIRE_MAJOR);
        writer.U16(WIRE_MINOR);
        writer.Str(peer);
        writer.EndFrame(at);
    }

    void AppendAttached(std::vector<uint8>& out, uint64 bot, std::string_view account, std::string_view character,
                        std::string_view role, bool record)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::Attached, bot);
        writer.Str(account);
        writer.Str(character);
        writer.Str(role);
        writer.Bool(record);
        writer.EndFrame(at);
    }

    void AppendView(std::vector<uint8>& out, uint64 bot, uint8 const* sections, size_t size)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::View, bot);
        writer.Bytes(sections, size);
        writer.EndFrame(at);
    }

    void AppendPacket(std::vector<uint8>& out, uint64 bot, PacketDir dir, uint32 atMs, uint16 opcode,
                      uint8 const* payload, size_t size)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::Packet, bot);
        writer.U8(static_cast<uint8>(dir));
        writer.U32(atMs);
        writer.U16(opcode);
        writer.Bytes(payload, size);
        writer.EndFrame(at);
    }

    void AppendDetached(std::vector<uint8>& out, uint64 bot, std::string_view reason)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::Detached, bot);
        writer.Str(reason);
        writer.EndFrame(at);
    }

    void AppendError(std::vector<uint8>& out, uint64 bot, ErrorCode code, std::string_view text)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::Error, bot);
        writer.U16(static_cast<uint16>(code));
        writer.Str(text);
        writer.EndFrame(at);
    }

    void AppendMarkApplied(std::vector<uint8>& out, uint64 bot, uint32 seq, uint8 markerKind, std::string_view label,
                           uint32 atMs)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::MarkApplied, bot);
        writer.U32(seq);
        writer.U8(markerKind);
        writer.Str(label);
        writer.U32(atMs);
        writer.EndFrame(at);
    }

    void AppendDrainRefused(std::vector<uint8>& out, uint64 bot, uint32 seq, uint16 entry, Refusal reason)
    {
        Writer writer(out);
        size_t const at = writer.BeginFrame(FrameKind::DrainRefused, bot);
        writer.U32(seq);
        writer.U16(entry);
        writer.U8(static_cast<uint8>(reason));
        writer.EndFrame(at);
    }

    HelloResult DecodeHello(uint8 const* data, size_t size, Hello& out, std::string& error)
    {
        Reader reader(data, size);
        uint8 const* magic = reader.Take(sizeof(HELLO_MAGIC), "short magic");
        if (!magic)
        {
            error = reader.Error();
            return HelloResult::Malformed;
        }

        if (std::memcmp(magic, HELLO_MAGIC, sizeof(HELLO_MAGIC)) != 0)
        {
            error = "bad Hello magic";
            return HelloResult::BadMagic;
        }

        out.major = reader.U16();
        out.minor = reader.U16();
        out.peer = reader.Str();
        if (!reader.Ok())
        {
            error = reader.Error();
            return HelloResult::Malformed;
        }

        if (out.major != WIRE_MAJOR)
        {
            error = "peer speaks " + std::to_string(out.major) + "." + std::to_string(out.minor);
            return HelloResult::BadMajor;
        }

        return HelloResult::Ok;
    }

    bool DecodeReason(uint8 const* data, size_t size, std::string& reason, std::string& error)
    {
        Reader reader(data, size);
        reason = reader.Str();
        if (!reader.Ok())
        {
            error = reader.Error();
            return false;
        }

        return true;
    }

    bool DecodeApply(Apply& out, std::string& error)
    {
        Reader reader(out.body.data(), out.body.size());
        out.seq = reader.U32();
        out.wakeAtMs = reader.U32();

        uint16 const opcodes = reader.Count();
        out.wakeOpcodes.clear();
        for (uint16 i = 0; i < opcodes && reader.Ok(); ++i)
        {
            uint16 const opcode = reader.U16();
            if (!reader.Ok())
                break;

            if (opcode >= OPCODE_COUNT)
                reader.Fail("wake opcode out of range");
            else if (!out.wakeOpcodes.empty() && out.wakeOpcodes.back() >= opcode)
                reader.Fail("wake opcodes not strictly ascending");
            else
                out.wakeOpcodes.push_back(opcode);
        }

        uint16 const count = reader.Count();
        out.entries.clear();
        for (uint16 i = 0; i < count && reader.Ok(); ++i)
        {
            ApplyEntry entry;
            uint8 const type = reader.U8();
            switch (static_cast<EntryType>(type))
            {
                case EntryType::Packet:
                {
                    entry.opcode = reader.U16();
                    entry.payloadSize = reader.U16();
                    size_t const offset = reader.Offset();
                    if (reader.Take(entry.payloadSize, "short packet payload"))
                        entry.payloadOffset = static_cast<uint32>(offset);
                    break;
                }
                case EntryType::MoveTo:
                    entry.x = reader.F32();
                    entry.y = reader.F32();
                    entry.z = reader.F32();
                    break;
                case EntryType::FaceObject:
                    entry.guid = reader.U64();
                    break;
                case EntryType::FaceAngle:
                    entry.angle = reader.F32();
                    break;
                case EntryType::Mark:
                    entry.markerKind = reader.U8();
                    entry.label = reader.Str();
                    break;
                case EntryType::Stop:
                case EntryType::Logout:
                    break;
                default:
                    if (reader.Ok())
                        reader.Fail("unknown apply entry type");
                    break;
            }

            entry.type = static_cast<EntryType>(type);
            out.entries.push_back(std::move(entry));
        }

        if (!reader.Ok())
        {
            error = reader.Error();
            return false;
        }

        return true;
    }
}
