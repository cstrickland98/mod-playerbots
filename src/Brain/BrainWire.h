/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINWIRE_H
#define PLAYERBOTS_BRAINWIRE_H

#include "Define.h"
#include <string>
#include <string_view>
#include <vector>

// The frame codec of the in-process brain link (wow-next docs/BRAIN-WIRE.md sections 2 and 7). Pure: no game headers,
// so the unit tests run it without a world.
namespace BrainWire
{
    constexpr uint16 WIRE_MAJOR = 1;
    constexpr uint16 WIRE_MINOR = 0;
    constexpr size_t FRAME_HEADER_SIZE = 13;  // kind u8, bot u64, length u32
    constexpr uint32 MAX_FRAME_BODY = 16u << 20;
    constexpr uint32 MAX_GO_FRAME_BODY = 1u << 20;  // what the module reads (rewrite.P5-MODULE.md 6.1)
    constexpr size_t MAX_STR = 4096;
    constexpr uint16 MAX_PACKET_ENTRY_PAYLOAD = 1024;  // larger entries are decoded, then refused at the drain
    constexpr uint16 OPCODE_COUNT = 0x521;             // NUM_MSG_TYPES; BrainMgr.cpp asserts they match
    constexpr uint32 NO_TIMER = 0xFFFFFFFF;
    constexpr char HELLO_MAGIC[4] = {'W', 'N', 'B', 'W'};

    enum class FrameKind : uint8
    {
        HelloModule = 1,
        Attached = 2,
        View = 3,
        Packet = 4,
        Detached = 5,
        Error = 6,
        MarkApplied = 7,
        DrainRefused = 8,
        HelloGo = 16,
        Apply = 17,
        Detach = 18
    };

    enum class ErrorCode : uint16
    {
        TapBacklog = 1,
        Version = 2,
        Protocol = 3  // a protocol error by the peer, a bad Hello magic included
    };

    enum class Refusal : uint8
    {
        OpcodeNotAllowed = 1,
        // 2 (not in brain mode) is reserved and never sent: such an Apply is stale
        NotInWorld = 3,
        PayloadTooLong = 4,
        ByteBufferException = 5,
        FaceTargetNotFound = 6
    };

    enum class EntryType : uint8
    {
        Packet = 1,
        MoveTo = 2,
        Stop = 3,
        FaceObject = 4,
        FaceAngle = 5,
        Logout = 6,
        Mark = 7
    };

    enum class PacketDir : uint8
    {
        ClientToServer = 0,  // an applied packet of a recorded bot
        ServerToClient = 1   // tapped
    };

    bool IsValidUtf8(uint8 const* data, size_t size);

    // Appends little-endian primitives to a byte vector.
    class Writer
    {
    public:
        explicit Writer(std::vector<uint8>& out) : _out(out) {}

        void U8(uint8 value) { _out.push_back(value); }
        void U16(uint16 value);
        void U32(uint32 value);
        void U64(uint64 value);
        void I32(int32 value) { U32(static_cast<uint32>(value)); }
        void F32(float value);
        void Bool(bool value) { U8(value ? 1 : 0); }
        void Str(std::string_view value);  // cut at 4096 bytes on a UTF-8 boundary
        void Bytes(uint8 const* data, size_t size);

        // Writes a frame header with a zero length and returns where the length goes; EndFrame patches it.
        size_t BeginFrame(FrameKind kind, uint64 bot);
        void EndFrame(size_t lengthAt);

    private:
        std::vector<uint8>& _out;
    };

    // Reads little-endian primitives with a sticky error: after the first failure every read returns zero.
    class Reader
    {
    public:
        Reader(uint8 const* data, size_t size) : _data(data), _size(size) {}

        uint8 U8();
        uint16 U16();
        uint32 U32();
        uint64 U64();
        int32 I32() { return static_cast<int32>(U32()); }
        float F32();  // NaN and infinity are invalid
        bool Bool();  // 0 or 1
        std::string Str();
        uint16 Count() { return U16(); }
        uint8 const* Take(size_t size, char const* what);

        void Fail(char const* what);
        bool Ok() const { return _error.empty(); }
        std::string const& Error() const { return _error; }
        size_t Offset() const { return _offset; }

    private:
        uint8 const* _data;
        size_t _size;
        size_t _offset = 0;
        std::string _error;
    };

    struct FrameHeader
    {
        uint8 kind = 0;
        uint64 bot = 0;
        uint32 length = 0;
    };

    FrameHeader ParseFrameHeader(uint8 const* data);  // FRAME_HEADER_SIZE bytes

    // A Go frame body over 1 MiB is a protocol error (an Apply needs far less)
    inline bool IsGoFrameLengthValid(uint32 length) { return length <= MAX_GO_FRAME_BODY; }

    // Module-to-Go frames, each appended whole (header and body) to out.
    void AppendHello(std::vector<uint8>& out, std::string_view peer);
    void AppendAttached(std::vector<uint8>& out, uint64 bot, std::string_view account, std::string_view character,
                        std::string_view role, bool record);
    void AppendView(std::vector<uint8>& out, uint64 bot, uint8 const* sections, size_t size);
    void AppendPacket(std::vector<uint8>& out, uint64 bot, PacketDir dir, uint32 atMs, uint16 opcode,
                      uint8 const* payload, size_t size);
    void AppendDetached(std::vector<uint8>& out, uint64 bot, std::string_view reason);
    void AppendError(std::vector<uint8>& out, uint64 bot, ErrorCode code, std::string_view text);
    void AppendMarkApplied(std::vector<uint8>& out, uint64 bot, uint32 seq, uint8 markerKind, std::string_view label,
                           uint32 atMs);
    void AppendDrainRefused(std::vector<uint8>& out, uint64 bot, uint32 seq, uint16 entry, Refusal reason);

    struct Hello
    {
        uint16 major = 0;
        uint16 minor = 0;
        std::string peer;
    };

    enum class HelloResult
    {
        Ok,
        Malformed,
        BadMagic,
        BadMajor
    };

    HelloResult DecodeHello(uint8 const* data, size_t size, Hello& out, std::string& error);

    // The body of a Detach frame (kind 18).
    bool DecodeReason(uint8 const* data, size_t size, std::string& reason, std::string& error);

    struct ApplyEntry
    {
        EntryType type = EntryType::Stop;
        uint16 opcode = 0;         // Packet
        uint32 payloadOffset = 0;  // Packet: into Apply::body
        uint16 payloadSize = 0;    // Packet
        float x = 0.0f;            // MoveTo
        float y = 0.0f;
        float z = 0.0f;
        uint64 guid = 0;      // FaceObject
        float angle = 0.0f;   // FaceAngle
        uint8 markerKind = 0;  // Mark
        std::string label;     // Mark

        bool PayloadTooLong() const { return payloadSize > MAX_PACKET_ENTRY_PAYLOAD; }
    };

    // A decoded Apply (kind 17), or a Detach (kind 18) when detach is set; queued from the link thread to the drain.
    struct Apply
    {
        uint64 bot = 0;
        uint32 linkGeneration = 0;  // the link it arrived on, set by the link
        bool detach = false;
        std::string reason;  // detach
        uint32 seq = 0;
        uint32 wakeAtMs = NO_TIMER;
        std::vector<uint16> wakeOpcodes;  // strictly ascending, each below OPCODE_COUNT
        std::vector<ApplyEntry> entries;
        std::vector<uint8> body;  // the frame body; packet payloads point into it

        uint8 const* Payload(ApplyEntry const& entry) const { return body.data() + entry.payloadOffset; }
    };

    // Decodes the Apply body held in out.body. Bytes after the last entry are ignored (a later minor may append).
    bool DecodeApply(Apply& out, std::string& error);
}

#endif
