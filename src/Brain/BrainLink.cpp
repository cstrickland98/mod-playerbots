/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BrainLink.h"
#include "Log.h"
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>
#include <algorithm>

namespace
{
    constexpr std::chrono::milliseconds PUMP_INTERVAL{1};
    constexpr std::chrono::milliseconds INITIAL_BACKOFF{250};
    constexpr std::chrono::milliseconds MAX_BACKOFF{5000};
    constexpr std::chrono::seconds HELLO_TIMEOUT{5};
    constexpr std::chrono::seconds WRITE_STALL_LIMIT{10};
}

char const* BrainLinkStateName(BrainLinkState state)
{
    switch (state)
    {
        case BrainLinkState::Off:
            return "off";
        case BrainLinkState::Connecting:
            return "connecting";
        case BrainLinkState::Ready:
            return "ready";
        case BrainLinkState::Down:
            return "down";
        case BrainLinkState::Stopping:
            return "stopping";
    }

    return "?";
}

BrainLink::BrainLink(BrainLinkHost& host)
    : _host(host), _socket(_io), _pumpTimer(_io), _helloTimer(_io), _backoffTimer(_io), _backoff(INITIAL_BACKOFF)
{
}

BrainLink::~BrainLink()
{
    // Only when StopLink never ran (an aborted start-up): no flush
    if (_thread.joinable())
    {
        _io.stop();
        _thread.join();
    }
}

void BrainLink::Start(boost::asio::ip::tcp::endpoint const& endpoint, std::string peer)
{
    if (_thread.joinable())
        return;

    _endpoint = endpoint;
    _peer = std::move(peer);
    _state.store(BrainLinkState::Connecting, std::memory_order_release);
    boost::asio::post(_io,
                      [this]()
                      {
                          Pump();
                          Connect();
                      });
    _thread = std::thread([this]() { _io.run(); });
}

void BrainLink::Stop(std::chrono::milliseconds timeout)
{
    if (!_thread.joinable())
        return;

    // Flush then close on the link thread; closing cancels the pending read, so the join cannot hang on it
    std::future<void> stopped = _stopped.get_future();
    boost::asio::post(_io,
                      [this]()
                      {
                          _stopping = true;
                          _backoffTimer.cancel();
                          _helloTimer.cancel();
                          if (!_connected || State() != BrainLinkState::Ready)
                          {
                              FinishStop();
                              return;
                          }

                          if (!_writing)
                              StartWrite();

                          if (!_writing)
                              FinishStop();
                      });

    if (stopped.wait_for(timeout) != std::future_status::ready)
        LOG_WARN("playerbots", "Brain link: the last frames were not written within {} ms", timeout.count());

    _io.stop();
    _thread.join();
    _state.store(BrainLinkState::Off, std::memory_order_release);
}

void BrainLink::Connect()
{
    if (_stopping)
        return;

    CloseSocket();
    ++_connection;
    _state.store(BrainLinkState::Connecting, std::memory_order_release);
    _helloReceived = false;
    _closeAfterWrite = false;
    _own.clear();
    _socket.async_connect(_endpoint,
                          [this, connection = _connection](boost::system::error_code const& error)
                          {
                              if (_stopping || connection != _connection)
                                  return;

                              if (error)
                              {
                                  LogFailure("connect: " + error.message());
                                  ScheduleReconnect();
                                  return;
                              }

                              OnConnected();
                          });
}

void BrainLink::OnConnected()
{
    _connected = true;
    boost::system::error_code ignored;
    // Lockstep turns latency into tick length
    _socket.set_option(boost::asio::ip::tcp::no_delay(true), ignored);

    // The module speaks first; the pump writes it
    BrainWire::AppendHello(_own, _peer);

    _helloTimer.expires_after(HELLO_TIMEOUT);
    _helloTimer.async_wait(
        [this, connection = _connection](boost::system::error_code const& error)
        {
            if (error || _helloReceived || _stopping || connection != _connection)
                return;

            Lose("no Hello from the brain within 5 s");
        });

    ReadHeader();
}

void BrainLink::ScheduleReconnect()
{
    _backoffTimer.expires_after(_backoff);
    _backoffTimer.async_wait(
        [this](boost::system::error_code const& error)
        {
            if (error || _stopping)
                return;

            Connect();
        });
    _backoff = std::min(_backoff * 2, MAX_BACKOFF);
}

void BrainLink::LogFailure(std::string const& reason)
{
    // The first failure of a series at INFO, the rest at DEBUG: a brain that is not running yet must not flood the log
    if (!_failedSinceReady)
    {
        _failedSinceReady = true;
        LOG_INFO("playerbots", "Brain link to {}: {}; retrying with backoff", _endpoint.address().to_string(),
                 reason);
    }
    else
        LOG_DEBUG("playerbots", "Brain link: {}; retrying in {} ms", reason, _backoff.count());
}

void BrainLink::ReadHeader()
{
    boost::asio::async_read(_socket, boost::asio::buffer(_header),
                            [this, connection = _connection](boost::system::error_code const& error, size_t /*size*/)
                            {
                                if (connection != _connection || !_connected)
                                    return;

                                if (error)
                                {
                                    Lose(error == boost::asio::error::eof ? "the brain closed the link"
                                                                          : "read: " + error.message());
                                    return;
                                }

                                _frame = BrainWire::ParseFrameHeader(_header.data());
                                if (!BrainWire::IsGoFrameLengthValid(_frame.length))
                                {
                                    ProtocolError(BrainWire::ErrorCode::Protocol,
                                                  "frame body of " + std::to_string(_frame.length) +
                                                      " bytes over 1 MiB");
                                    return;
                                }

                                _body.resize(_frame.length);
                                ReadBody();
                            });
}

void BrainLink::ReadBody()
{
    boost::asio::async_read(_socket, boost::asio::buffer(_body),
                            [this, connection = _connection](boost::system::error_code const& error, size_t /*size*/)
                            {
                                if (connection != _connection || !_connected)
                                    return;

                                if (error)
                                {
                                    Lose("read: " + error.message());
                                    return;
                                }

                                HandleFrame();
                                if (_connected && !_closeAfterWrite)
                                    ReadHeader();
                            });
}

void BrainLink::HandleFrame()
{
    BrainWire::FrameKind const kind = static_cast<BrainWire::FrameKind>(_frame.kind);
    if (!_helloReceived)
    {
        if (kind != BrainWire::FrameKind::HelloGo)
        {
            ProtocolError(BrainWire::ErrorCode::Protocol,
                          "frame kind " + std::to_string(_frame.kind) + " before the brain's Hello");
            return;
        }

        HandleHello();
        return;
    }

    switch (kind)
    {
        case BrainWire::FrameKind::HelloGo:
            ProtocolError(BrainWire::ErrorCode::Protocol, "second Hello");
            return;
        case BrainWire::FrameKind::Apply:
        {
            BrainWire::Apply apply;
            apply.bot = _frame.bot;
            apply.linkGeneration = Generation();
            apply.body = std::move(_body);
            _body = std::vector<uint8>();
            std::string error;
            if (!BrainWire::DecodeApply(apply, error))
            {
                ProtocolError(BrainWire::ErrorCode::Protocol, "malformed Apply: " + error);
                return;
            }

            uint32 const seq = apply.seq;
            switch (_host.OnApply(std::move(apply)))
            {
                case BrainApplyCheck::Ahead:
                    ProtocolError(BrainWire::ErrorCode::Protocol,
                                  "Apply " + std::to_string(seq) + " is ahead of the bot's last view");
                    return;
                case BrainApplyCheck::Duplicate:
                    ProtocolError(BrainWire::ErrorCode::Protocol,
                                  "second Apply " + std::to_string(seq) + " for one view");
                    return;
                default:  // accepted, or stale: dropped and counted (rewrite.P5-MODULE.md 6.3)
                    return;
            }
        }
        case BrainWire::FrameKind::Detach:
        {
            BrainWire::Apply detach;
            std::string error;
            if (!BrainWire::DecodeReason(_body.data(), _body.size(), detach.reason, error))
            {
                ProtocolError(BrainWire::ErrorCode::Protocol, "malformed Detach: " + error);
                return;
            }

            detach.bot = _frame.bot;
            detach.detach = true;
            detach.linkGeneration = Generation();
            _host.OnDetach(std::move(detach));
            return;
        }
        default:
            // A frame kind of a later minor version (BRAIN-WIRE.md section 1); the Go half sends no other kind
            return;
    }
}

void BrainLink::HandleHello()
{
    BrainWire::Hello hello;
    std::string error;
    switch (BrainWire::DecodeHello(_body.data(), _body.size(), hello, error))
    {
        case BrainWire::HelloResult::Ok:
            break;
        case BrainWire::HelloResult::BadMajor:
            ProtocolError(BrainWire::ErrorCode::Version, error);
            return;
        case BrainWire::HelloResult::BadMagic:
            ProtocolError(BrainWire::ErrorCode::Protocol, error);
            return;
        case BrainWire::HelloResult::Malformed:
            ProtocolError(BrainWire::ErrorCode::Protocol, "malformed Hello: " + error);
            return;
    }

    _helloReceived = true;
    _helloTimer.cancel();
    uint32 const generation = _generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    _state.store(BrainLinkState::Ready, std::memory_order_release);
    _backoff = INITIAL_BACKOFF;
    _failedSinceReady = false;
    LOG_INFO("playerbots", "Brain link up (generation {}): brain \"{}\", wire {}.{}", generation, hello.peer,
             hello.major, hello.minor);
}

void BrainLink::ProtocolError(BrainWire::ErrorCode code, std::string const& text)
{
    LOG_ERROR("playerbots", "Brain link: protocol error by the brain: {}; closing", text);
    // Tell the peer, then close; nothing of the slots is written any more (their run is lost)
    BrainWire::AppendError(_own, 0, code, text);
    _closeAfterWrite = true;
    _closeReason = text;
    if (!_writing)
        StartWrite();
}

void BrainLink::Pump()
{
    if (_stopSignalled)
        return;

    _pumpTimer.expires_after(PUMP_INTERVAL);
    _pumpTimer.async_wait(
        [this](boost::system::error_code const& error)
        {
            if (error != boost::asio::error::operation_aborted)
                Pump();
        });

    if (!_connected)
        return;

    if (_writing)
    {
        // Without this a stuck reader would only show as the backlog overflow
        if (Clock::now() - _writeStart > WRITE_STALL_LIMIT)
            Lose("a write stalled for 10 s");

        return;
    }

    StartWrite();
}

void BrainLink::StartWrite()
{
    if (_writing || !_connected)
        return;

    _gather.clear();
    _taken.clear();
    if (!_own.empty())
    {
        _ownWriting.swap(_own);
        _gather.push_back(boost::asio::buffer(_ownWriting));
    }

    if (State() == BrainLinkState::Ready && !_closeAfterWrite)
    {
        uint32 const generation = Generation();
        for (BrainBot& slot : _host.UsedSlots())
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            BrainSlotState const state = slot.State();
            if (state == BrainSlotState::Free)
                continue;

            // A lost run's frames never reach a later peer; its Detached would name a bot that peer never saw
            if (slot.linkGen.load(std::memory_order_relaxed) != generation)
            {
                slot.front.clear();
                if (state == BrainSlotState::Releasing)
                    slot.FreeLocked();

                continue;
            }

            if (slot.front.empty())
                continue;

            slot.front.swap(slot.back);
            _taken.push_back(&slot);
        }

        for (BrainBot* slot : _taken)
            _gather.push_back(boost::asio::buffer(slot->back));
    }

    if (_gather.empty())
    {
        if (_closeAfterWrite)
            Lose(_closeReason);

        return;
    }

    _writing = true;
    _writeStart = Clock::now();
    boost::asio::async_write(_socket, _gather,
                             [this, connection = _connection](boost::system::error_code const& error, size_t /*size*/)
                             { OnWritten(error, connection); });
}

void BrainLink::OnWritten(boost::system::error_code const& error, uint32 connection)
{
    _writing = false;
    _ownWriting.clear();
    // back is the link thread's alone; cleared, it keeps its capacity for the next swap
    for (BrainBot* slot : _taken)
        slot->back.clear();

    if (error)
    {
        _taken.clear();
        if (connection == _connection && _connected)
            Lose("write: " + error.message());

        return;
    }

    // Nothing is appended to a Releasing slot after its Detached, so an empty front means the Detached is written
    for (BrainBot* slot : _taken)
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->State() == BrainSlotState::Releasing && slot->front.empty())
            slot->FreeLocked();
    }

    _taken.clear();

    if (_closeAfterWrite)
    {
        Lose(_closeReason);
        return;
    }

    if (_stopping)
    {
        StartWrite();
        if (!_writing)
            FinishStop();
    }
}

void BrainLink::Lose(std::string const& reason)
{
    if (!_connected)
        return;

    _connected = false;
    bool const wasReady = State() == BrainLinkState::Ready;
    CloseSocket();
    _helloTimer.cancel();
    _own.clear();
    _closeAfterWrite = false;
    _state.store(_stopping ? BrainLinkState::Stopping : BrainLinkState::Down, std::memory_order_release);

    if (wasReady)
    {
        LOG_WARN("playerbots", "Brain link lost (generation {}): {}", Generation(), reason);
        DropLostSlots(Generation());
        _host.OnLinkLost();
    }
    else
        LogFailure(reason);

    if (_stopping)
        FinishStop();
    else
        ScheduleReconnect();
}

void BrainLink::CloseSocket()
{
    boost::system::error_code ignored;
    if (_socket.is_open())
    {
        _socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ignored);
        _socket.close(ignored);
    }
}

void BrainLink::DropLostSlots(uint32 generation)
{
    // Their frames can go nowhere now. A Releasing slot is freed here, or it would wait for a link that may never come
    // back; the drain dooms the others and their release frees them.
    for (BrainBot& slot : _host.UsedSlots())
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        BrainSlotState const state = slot.State();
        if (state == BrainSlotState::Free || slot.linkGen.load(std::memory_order_relaxed) != generation)
            continue;

        slot.front.clear();
        if (state == BrainSlotState::Releasing)
            slot.FreeLocked();
    }
}

void BrainLink::FinishStop()
{
    if (_stopSignalled)
        return;

    _stopSignalled = true;
    _connected = false;
    CloseSocket();
    _pumpTimer.cancel();
    _state.store(BrainLinkState::Stopping, std::memory_order_release);
    _stopped.set_value();
}
