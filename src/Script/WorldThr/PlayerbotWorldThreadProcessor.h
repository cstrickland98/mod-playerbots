/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLAYERBOTWORLDTHREADPROCESSOR_H
#define PLAYERBOTS_PLAYERBOTWORLDTHREADPROCESSOR_H

#include "Errors.h"
#include "Log.h"
#include "PlayerbotOperation.h"
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <vector>

/**
 * @brief Processes thread-unsafe bot operations in the world thread
 *
 * The PlayerbotWorldThreadProcessor manages a queue of operations that must be executed
 * in the world thread rather than map threads. This ensures thread safety for operations
 * like group modifications, LFG, guilds, battlegrounds, etc.
 *
 * Architecture:
 * - Map threads queue operations via QueueOperation()
 * - World thread processes operations via Update() (called from WorldScript::OnUpdate)
 * - Two FIFO queues: must-happen operations (uncapped, drained first) and best-effort operations
 *   (capped at m_maxQueueSize, dropped when full)
 * - Each Update() runs at least a floor of must-happen operations, then drains to a time budget derived
 *   from the world update diff; the budget grows while the oldest must-happen operation waits too long.
 *   Best-effort operations run only in what is left of the budget
 * - Both queues protected by one mutex
 *
 * Usage:
 *   auto op = std::make_unique<MyOperation>(botGuid, params);
 *   PlayerbotWorldThreadProcessor::instance().QueueOperation(std::move(op));
 */
class PlayerbotWorldThreadProcessor
{
public:
    using Clock = std::chrono::steady_clock;
    using ClockFunction = Clock::time_point (*)();

    static PlayerbotWorldThreadProcessor& instance()
    {
        static PlayerbotWorldThreadProcessor instance;

        return instance;
    }

    /**
     * @brief Update and process queued operations (called from world thread)
     *
     * This method should be called from WorldScript::OnUpdate hook, which runs in the world thread.
     * It drains the queues to a time budget derived from diff.
     *
     * @param diff Duration of the last world update in milliseconds
     */
    void Update(uint32 diff);

    /**
     * @brief Queue an operation for execution in the world thread
     *
     * Thread-safe method that can be called from any thread (typically map threads).
     * The operation will be executed later during Update(). Operations whose MustHappen() is true
     * are never dropped; others are dropped when the best-effort queue is full.
     *
     * @param operation Unique pointer to the operation (ownership is transferred)
     * @return true if operation was queued, false if it was null or the best-effort queue is full
     */
    bool QueueOperation(std::unique_ptr<PlayerbotOperation> operation);

    /**
     * @brief Get current queue size
     *
     * Thread-safe method for monitoring queue size.
     *
     * @return Number of operations waiting to be processed, both queues combined
     */
    uint32 GetQueueSize() const;

    struct QueueSizes
    {
        uint32 mustHappen = 0;
        uint32 bestEffort = 0;

        uint32 Total() const { return mustHappen + bestEffort; }
    };

    /**
     * @brief Get the size of each queue (thread-safe)
     */
    QueueSizes GetQueueSizes() const;

    // How long the oldest queued must-happen operation has waited, 0 when none is queued (thread-safe)
    uint32 GetOldestMustHappenAgeMs() const;

    /**
     * @brief Clear all queued operations
     *
     * Used during shutdown or emergency situations.
     */
    void ClearQueue();

    /**
     * @brief Get statistics about operation processing
     */
    struct Statistics
    {
        uint64 totalOperationsQueued = 0;
        uint64 totalOperationsProcessed = 0;
        uint64 totalOperationsFailed = 0;
        uint64 totalOperationsSkipped = 0;      // no longer valid when their turn came
        uint64 totalOperationsDropped = 0;      // best-effort queue was full
        uint32 currentQueueSize = 0;            // both queues combined
        uint32 currentMustHappenQueueSize = 0;
        uint32 currentBestEffortQueueSize = 0;
        uint32 maxQueueSize = 0;                // peak of currentQueueSize
        uint32 averageExecutionTimeUs = 0;
        uint32 oldestMustHappenAgeMs = 0;       // at the end of the last Update()
        uint32 lastBudgetUs = 0;
        uint32 lastBudgetUsedUs = 0;
        uint32 budgetMultiplier = 1;            // above 1 while catching up on old must-happen operations
        // Over the last report window
        uint32 queuedPerSecond = 0;
        uint32 processedPerSecond = 0;
        uint32 budgetUsedPercent = 0;
    };

    Statistics GetStatistics() const;

    /**
     * @brief Enable/disable operation processing
     *
     * When disabled, operations are still queued but not processed.
     * Useful for testing or temporary suspension.
     *
     * @param enabled true to enable processing, false to disable
     */
    void SetEnabled(bool enabled) { m_enabled = enabled; }

    bool IsEnabled() const { return m_enabled; }

    // For tests only: replaces the clock used for queue stamps, budgets and timings. Set it before anything is queued
    void SetClock(ClockFunction clock) { m_now = clock ? clock : &SteadyNow; }

    // Adds the processor's counters to the core's per-minute map threading report. Call once, from the world thread
    void RegisterReportCounters();

    // Whether the caller may touch state kept for the world thread only: it is the world thread, or no map update
    // runs (startup, shutdown)
    static bool InWorldThreadContext();

private:
    struct QueuedOperation
    {
        std::unique_ptr<PlayerbotOperation> operation;
        Clock::time_point queuedAt;
    };

    using OperationQueue = std::deque<QueuedOperation>;

    // Queue state read under one lock of m_queueMutex
    struct QueueSnapshot
    {
        QueueSizes sizes;
        std::chrono::microseconds oldestMustHappenAge{0};
        uint64 queued = 0;
        uint64 dropped = 0;
        uint32 peak = 0;
    };

    // Counters of one Update(), merged into m_stats under one lock
    struct BatchStats
    {
        uint32 processed = 0;
        uint32 failed = 0;
        uint32 skipped = 0;
        uint32 ran = 0;
        std::chrono::microseconds executionTime{0};
    };

    struct OperationTypeStats
    {
        std::string name;
        uint64 count = 0;
        std::chrono::microseconds time{0};
    };

    // What the periodic backlog report adds up, world thread only
    struct ReportWindow
    {
        Clock::time_point start;
        bool started = false;
        bool backlog = false;
        uint32 updates = 0;
        uint64 queuedAtStart = 0;
        uint64 ran = 0;
        std::chrono::microseconds budget{0};
        std::chrono::microseconds budgetUsed{0};
        std::chrono::microseconds oldestMustHappenAge{0};
        std::unordered_map<std::type_index, OperationTypeStats> byType;
    };

    PlayerbotWorldThreadProcessor() { LOG_INFO("playerbots", "PlayerbotWorldThreadProcessor initialized"); }
    ~PlayerbotWorldThreadProcessor() { this->ClearQueue(); }

    static Clock::time_point SteadyNow() { return Clock::now(); }

    std::chrono::microseconds NextBudget(uint32 diff, std::chrono::microseconds oldestMustHappenAge);

    // Runs operations from the front of queue until it is empty, or minOperations ran and the budget is spent
    uint32 DrainQueue(OperationQueue& queue, uint32 minOperations, Clock::time_point drainStart,
                      std::chrono::microseconds budget, BatchStats& batch);

    void RunOperation(PlayerbotOperation& operation, BatchStats& batch);

    QueueSnapshot TakeSnapshot(Clock::time_point now) const;

    void RecordBatch(BatchStats const& batch, QueueSnapshot const& snapshot, std::chrono::microseconds budget,
                     std::chrono::microseconds budgetUsed);

    void UpdateReportWindow(Clock::time_point now, QueueSnapshot const& snapshot, std::chrono::microseconds budget,
                            std::chrono::microseconds budgetUsed);

    void LogBacklog(QueueSnapshot const& snapshot, double windowSeconds) const;

    /**
     * @brief Check if queue is approaching capacity
     *
     * Logs warning if queue is getting full.
     */
    void CheckQueueHealth(QueueSizes const& sizes) const;

    // Caller must hold m_queueMutex
    QueueSizes GetQueueSizesLocked() const;

    // Thread-safe queues, both guarded by m_queueMutex
    mutable std::mutex m_queueMutex;
    OperationQueue m_mustHappenQueue;
    OperationQueue m_operationQueue;  // best-effort, capped
    uint64 m_queuedCount = 0;
    uint64 m_droppedCount = 0;
    uint32 m_peakQueueSize = 0;

    // Configuration
    bool m_enabled = true;
    uint32 m_maxQueueSize = 10000;         // Maximum operations in the best-effort queue
    uint32 m_queueWarningThreshold = 80;  // Warn when queue reaches this percentage
    ClockFunction m_now = &SteadyNow;

    // Statistics
    mutable std::mutex m_statsMutex;
    Statistics m_stats;

    // World thread only
    uint32 m_budgetMultiplier = 1;
    Clock::time_point m_lastOldestWarning;
    ReportWindow m_window;
};

// Builds with map-thread checks assert that state kept for the world thread only is not touched by a map thread
#ifdef ACORE_MAP_THREAD_CHECKS
#define ASSERT_PLAYERBOTS_WORLD_THREAD() \
    ASSERT(PlayerbotWorldThreadProcessor::InWorldThreadContext(), \
           "Playerbots world-thread-only state touched by another thread during a map update")
#else
#define ASSERT_PLAYERBOTS_WORLD_THREAD() ((void)0)
#endif

#endif
