/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRAINLINK_H
#define PLAYERBOTS_BRAINLINK_H

#include <array>
#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <future>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "BrainBot.h"
#include "BrainWire.h"

// What the link thread needs from the brain manager. Each call is made with no brain lock held.
class BrainLinkHost
{
public:
    virtual ~BrainLinkHost() = default;

    // The slots ever used (Free ones included); the slots themselves live as long as the host
    virtual std::span<BrainBot> UsedSlots() = 0;

    // A decoded Apply: checked against its bot's outstanding view and queued, or not
    virtual BrainApplyCheck OnApply(BrainWire::Apply&& apply) = 0;

    // A decoded Detach (apply.detach set)
    virtual void OnDetach(BrainWire::Apply&& detach) = 0;

    // The link was lost; called after the state is Down
    virtual void OnLinkLost() = 0;
};

enum class BrainLinkState : uint8
{
    Off,         // no endpoint
    Connecting,  // connecting, or waiting for the Go Hello
    Ready,       // Hello exchanged
    Down,        // lost, backing off
    Stopping
};

char const* BrainLinkStateName(BrainLinkState state);

// The module's end of the in-process brain link (rewrite.P5-MODULE.md section 6): one thread with its own
// io_context. It does socket I/O and touches only the slots' buffers (under their mutexes) and its own state; it
// never reaches a game object.
class BrainLink
{
public:
    explicit BrainLink(BrainLinkHost& host);
    ~BrainLink();

    BrainLink(BrainLink const&) = delete;
    BrainLink& operator=(BrainLink const&) = delete;

    // World thread, once: starts the thread, which connects to endpoint and reconnects with backoff
    void Start(boost::asio::ip::tcp::endpoint const& endpoint, std::string peer);

    // World thread, at shutdown: writes what the slots hold, closes, joins. Waits at most timeout for the flush.
    void Stop(std::chrono::milliseconds timeout);

    BrainLinkState State() const { return _state.load(std::memory_order_acquire); }
    bool IsReady() const { return State() == BrainLinkState::Ready; }

    // Bumped each time a connection becomes Ready; a slot records it at registration
    uint32 Generation() const { return _generation.load(std::memory_order_acquire); }

private:
    using Clock = std::chrono::steady_clock;

    void Connect();
    void OnConnected();
    void ScheduleReconnect();
    void ReadHeader();
    void ReadBody();
    void HandleFrame();
    void HandleHello();
    void ProtocolError(BrainWire::ErrorCode code, std::string const& text);
    void LogFailure(std::string const& reason);
    void Pump();
    void StartWrite();
    void OnWritten(boost::system::error_code const& error, uint32 connection);
    void Lose(std::string const& reason);
    void CloseSocket();
    void DropLostSlots(uint32 generation);
    void FinishStop();

    BrainLinkHost& _host;
    boost::asio::io_context _io;
    boost::asio::ip::tcp::socket _socket;
    boost::asio::steady_timer _pumpTimer;
    boost::asio::steady_timer _helloTimer;
    boost::asio::steady_timer _backoffTimer;
    std::thread _thread;

    std::atomic<BrainLinkState> _state{BrainLinkState::Off};
    std::atomic<uint32> _generation{0};

    // Link thread only from here on
    boost::asio::ip::tcp::endpoint _endpoint;
    std::string _peer;
    std::chrono::milliseconds _backoff;
    uint32 _connection = 0;          // bumped per connect; handlers of an older socket do nothing
    bool _failedSinceReady = false;  // the first failure of a series logs at INFO, the rest at DEBUG
    bool _connected = false;         // the socket is open (Connecting after connect, Ready)
    bool _helloReceived = false;
    bool _closeAfterWrite = false;  // a protocol error: write own frames, then close
    std::string _closeReason;
    bool _stopping = false;
    std::array<uint8, BrainWire::FRAME_HEADER_SIZE> _header{};
    BrainWire::FrameHeader _frame;
    std::vector<uint8> _body;
    std::vector<uint8> _own;         // link frames (Hello, Error) waiting to be written
    std::vector<uint8> _ownWriting;  // link frames being written
    std::vector<BrainBot*> _taken;   // slots whose back is being written
    std::vector<boost::asio::const_buffer> _gather;
    bool _writing = false;
    Clock::time_point _writeStart;
    std::promise<void> _stopped;
    bool _stopSignalled = false;
};

#endif
