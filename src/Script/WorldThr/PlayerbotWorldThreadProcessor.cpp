/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerbotWorldThreadProcessor.h"
#include "BrainMgr.h"
#include "Log.h"
#include "MapMgr.h"
#include "MapThreading.h"
#include "StringFormat.h"
#include <algorithm>
#include <typeinfo>

using namespace std::chrono_literals;

namespace
{
    using Microseconds = std::chrono::microseconds;

    // Must-happen operations run per Update() even when the budget is spent, so the queue always moves
    constexpr uint32 MIN_MUST_HAPPEN_PER_UPDATE = 100;
    constexpr Microseconds MIN_BUDGET = 2ms;
    constexpr uint32 BUDGET_PERCENT_OF_DIFF = 5;
    constexpr uint32 MAX_BUDGET_PERCENT_OF_DIFF = 25;
    constexpr uint32 MAX_BUDGET_MULTIPLIER = 1024;
    // Older than this, the budget doubles each Update() until the oldest must-happen operation is younger again
    constexpr Microseconds CATCH_UP_AGE = 2s;
    constexpr Microseconds OLDEST_WARNING_AGE = 5s;
    constexpr Microseconds SLOW_OPERATION_LIMIT = 20ms;
    constexpr Microseconds REPORT_INTERVAL = 10s;
    // Operations taken from a queue per lock; the ones the budget leaves unrun go back to the front
    constexpr std::size_t DRAIN_CHUNK_SIZE = 32;
    constexpr std::size_t REPORT_TOP_TYPES = 3;

    double ToMs(Microseconds time) { return static_cast<double>(time.count()) / 1000.0; }

    uint32 ToUint32(int64 value) { return static_cast<uint32>(std::clamp<int64>(value, 0, UINT32_MAX)); }
}

void PlayerbotWorldThreadProcessor::Update(uint32 diff)
{
    if (!m_enabled)
        return;

    Clock::time_point const start = m_now();
    QueueSnapshot const before = TakeSnapshot(start);
    Microseconds const budget = NextBudget(diff, before.oldestMustHappenAge);

    BatchStats batch;
    DrainQueue(m_mustHappenQueue, MIN_MUST_HAPPEN_PER_UPDATE, start, budget, batch);
    DrainQueue(m_operationQueue, 0, start, budget, batch);

    Clock::time_point const end = m_now();
    Microseconds const budgetUsed = std::chrono::duration_cast<Microseconds>(end - start);
    QueueSnapshot const after = TakeSnapshot(end);

    m_window.ran += batch.ran;
    RecordBatch(batch, after, budget, budgetUsed);
    UpdateReportWindow(end, after, budget, budgetUsed);
}

std::chrono::microseconds PlayerbotWorldThreadProcessor::NextBudget(uint32 diff, Microseconds oldestMustHappenAge)
{
    Microseconds const diffTime = std::chrono::milliseconds(diff);
    Microseconds const base = std::max(MIN_BUDGET, diffTime * BUDGET_PERCENT_OF_DIFF / 100);
    Microseconds const cap = std::max(base, diffTime * MAX_BUDGET_PERCENT_OF_DIFF / 100);

    if (oldestMustHappenAge <= CATCH_UP_AGE)
        m_budgetMultiplier = 1;
    else if (base * m_budgetMultiplier < cap && m_budgetMultiplier < MAX_BUDGET_MULTIPLIER)
        m_budgetMultiplier *= 2;

    return std::min(cap, base * m_budgetMultiplier);
}

uint32 PlayerbotWorldThreadProcessor::DrainQueue(OperationQueue& queue, uint32 minOperations,
                                                 Clock::time_point drainStart, Microseconds budget, BatchStats& batch)
{
    std::vector<QueuedOperation> chunk;
    chunk.reserve(DRAIN_CHUNK_SIZE);
    uint32 ran = 0;

    auto const budgetSpent = [&]() { return ran >= minOperations && m_now() - drainStart >= budget; };

    while (!budgetSpent())
    {
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            while (!queue.empty() && chunk.size() < DRAIN_CHUNK_SIZE)
            {
                chunk.push_back(std::move(queue.front()));
                queue.pop_front();
            }
        }

        if (chunk.empty())
            break;

        std::size_t next = 0;
        for (; next < chunk.size(); ++next)
        {
            if (budgetSpent())
                break;

            if (chunk[next].operation)
                RunOperation(*chunk[next].operation, batch);

            ++ran;
        }

        if (next < chunk.size())
        {
            // Back to the front in reverse, so the queue keeps its FIFO order
            std::lock_guard<std::mutex> lock(m_queueMutex);
            for (std::size_t i = chunk.size(); i > next; --i)
                queue.push_front(std::move(chunk[i - 1]));

            break;
        }

        chunk.clear();
    }

    batch.ran += ran;
    return ran;
}

void PlayerbotWorldThreadProcessor::RunOperation(PlayerbotOperation& operation, BatchStats& batch)
{
    Clock::time_point const start = m_now();

    try
    {
        if (!operation.IsValid())
        {
            LOG_DEBUG("playerbots", "Skipping invalid operation: {}", operation.GetName());
            ++batch.skipped;
        }
        // Brain bot: the brain acts for it, an engine operation does not (rule G)
        else if (BrainMgr::AnySlots() && !operation.AllowedForBrainBot() &&
                 BrainMgr::IsBrainBotGuid(operation.GetBotGuid()))
        {
            LOG_DEBUG("playerbots", "Skipping {} operation for a brain bot", operation.GetName());
            ++batch.skipped;
        }
        else if (operation.Execute())
            ++batch.processed;
        else
        {
            ++batch.failed;
            LOG_DEBUG("playerbots", "Operation failed: {}", operation.GetName());
        }
    }
    // A throwing operation is dropped, also a must-happen one: run again, it would most likely throw again and
    // block the queue. The log says which kind it was, since a dropped must-happen change leaves state wrong
    catch (std::exception const& e)
    {
        LOG_ERROR("playerbots", "Exception in {} operation {}, dropped: {}",
                  operation.MustHappen() ? "must-happen" : "best-effort", operation.GetName(), e.what());
        ++batch.failed;
    }
    catch (...)
    {
        LOG_ERROR("playerbots", "Unknown exception in {} operation {}, dropped",
                  operation.MustHappen() ? "must-happen" : "best-effort", operation.GetName());
        ++batch.failed;
    }

    Microseconds const took = std::chrono::duration_cast<Microseconds>(m_now() - start);
    batch.executionTime += took;

    // Keyed by type so the name is built once per type, not once per operation
    OperationTypeStats& typeStats = m_window.byType[std::type_index(typeid(operation))];
    if (typeStats.name.empty())
        typeStats.name = operation.GetName();

    ++typeStats.count;
    typeStats.time += took;

    if (took > SLOW_OPERATION_LIMIT)
        LOG_ERROR("playerbots", "Slow world-thread operation: {} took {:.1f} ms (limit {:.0f} ms)", typeStats.name,
                  ToMs(took), ToMs(SLOW_OPERATION_LIMIT));
}

PlayerbotWorldThreadProcessor::QueueSnapshot PlayerbotWorldThreadProcessor::TakeSnapshot(Clock::time_point now) const
{
    QueueSnapshot snapshot;

    std::lock_guard<std::mutex> lock(m_queueMutex);
    snapshot.sizes = GetQueueSizesLocked();
    if (!m_mustHappenQueue.empty())
        snapshot.oldestMustHappenAge =
            std::max(Microseconds(0),
                     std::chrono::duration_cast<Microseconds>(now - m_mustHappenQueue.front().queuedAt));

    snapshot.queued = m_queuedCount;
    snapshot.dropped = m_droppedCount;
    snapshot.peak = m_peakQueueSize;
    return snapshot;
}

void PlayerbotWorldThreadProcessor::RecordBatch(BatchStats const& batch, QueueSnapshot const& snapshot,
                                                Microseconds budget, Microseconds budgetUsed)
{
    std::lock_guard<std::mutex> statsLock(m_statsMutex);
    m_stats.totalOperationsQueued = snapshot.queued;
    m_stats.totalOperationsDropped = snapshot.dropped;
    m_stats.totalOperationsProcessed += batch.processed;
    m_stats.totalOperationsFailed += batch.failed;
    m_stats.totalOperationsSkipped += batch.skipped;
    m_stats.currentMustHappenQueueSize = snapshot.sizes.mustHappen;
    m_stats.currentBestEffortQueueSize = snapshot.sizes.bestEffort;
    m_stats.currentQueueSize = snapshot.sizes.Total();
    m_stats.maxQueueSize = std::max(m_stats.maxQueueSize, snapshot.peak);
    m_stats.oldestMustHappenAgeMs =
        ToUint32(std::chrono::duration_cast<std::chrono::milliseconds>(snapshot.oldestMustHappenAge).count());
    m_stats.lastBudgetUs = ToUint32(budget.count());
    m_stats.lastBudgetUsedUs = ToUint32(budgetUsed.count());
    m_stats.budgetMultiplier = m_budgetMultiplier;

    if (batch.ran)
    {
        uint32 const average = ToUint32(batch.executionTime.count() / batch.ran);
        m_stats.averageExecutionTimeUs = (m_stats.averageExecutionTimeUs * 9 + average) / 10;  // 90% old, 10% new
    }
}

void PlayerbotWorldThreadProcessor::UpdateReportWindow(Clock::time_point now, QueueSnapshot const& snapshot,
                                                       Microseconds budget, Microseconds budgetUsed)
{
    if (snapshot.oldestMustHappenAge > OLDEST_WARNING_AGE &&
        (m_lastOldestWarning == Clock::time_point() || now - m_lastOldestWarning >= REPORT_INTERVAL))
    {
        m_lastOldestWarning = now;
        LOG_WARN("playerbots",
                 "PlayerbotWorldThreadProcessor: oldest must-happen operation has waited {:.1f} s ({} must-happen, "
                 "{} best-effort queued, budget x{})",
                 ToMs(snapshot.oldestMustHappenAge) / 1000.0, snapshot.sizes.mustHappen, snapshot.sizes.bestEffort,
                 m_budgetMultiplier);
    }

    if (!m_window.started)
    {
        m_window.started = true;
        m_window.start = now;
        m_window.queuedAtStart = snapshot.queued;
    }

    ++m_window.updates;
    m_window.budget += budget;
    m_window.budgetUsed += budgetUsed;
    m_window.oldestMustHappenAge = std::max(m_window.oldestMustHappenAge, snapshot.oldestMustHappenAge);
    // Work left after the budget ran out; a queue refilled after a drain that finished early is no backlog
    if (snapshot.sizes.Total() && budgetUsed >= budget)
        m_window.backlog = true;

    Microseconds const windowTime = std::chrono::duration_cast<Microseconds>(now - m_window.start);
    if (windowTime < REPORT_INTERVAL)
        return;

    double const windowSeconds = ToMs(windowTime) / 1000.0;
    {
        std::lock_guard<std::mutex> statsLock(m_statsMutex);
        m_stats.queuedPerSecond =
            ToUint32(static_cast<int64>((snapshot.queued - m_window.queuedAtStart) / windowSeconds));
        m_stats.processedPerSecond = ToUint32(static_cast<int64>(m_window.ran / windowSeconds));
        m_stats.budgetUsedPercent =
            m_window.budget.count() ? ToUint32(m_window.budgetUsed.count() * 100 / m_window.budget.count()) : 0;
    }

    if (m_window.backlog)
    {
        LogBacklog(snapshot, windowSeconds);
        CheckQueueHealth(snapshot.sizes);
    }

    m_window = ReportWindow();
    m_window.started = true;
    m_window.start = now;
    m_window.queuedAtStart = snapshot.queued;
}

void PlayerbotWorldThreadProcessor::LogBacklog(QueueSnapshot const& snapshot, double windowSeconds) const
{
    std::vector<OperationTypeStats const*> types;
    types.reserve(m_window.byType.size());
    for (auto const& [type, stats] : m_window.byType)
        types.push_back(&stats);

    std::size_t const top = std::min(REPORT_TOP_TYPES, types.size());

    std::string byCount;
    std::partial_sort(types.begin(), types.begin() + top, types.end(),
                      [](OperationTypeStats const* a, OperationTypeStats const* b) { return a->count > b->count; });
    for (std::size_t i = 0; i < top; ++i)
        byCount += Acore::StringFormat("{}{} x{}", i ? ", " : "", types[i]->name, types[i]->count);

    std::string byTime;
    std::partial_sort(types.begin(), types.begin() + top, types.end(),
                      [](OperationTypeStats const* a, OperationTypeStats const* b) { return a->time > b->time; });
    for (std::size_t i = 0; i < top; ++i)
        byTime += Acore::StringFormat("{}{} {:.1f} ms", i ? ", " : "", types[i]->name, ToMs(types[i]->time));

    double const updates = std::max<double>(1.0, m_window.updates);
    LOG_INFO("playerbots",
             "PlayerbotWorldThreadProcessor backlog: {} must-happen, {} best-effort queued, oldest must-happen {:.0f} "
             "ms (window max {:.0f} ms); in {:.0f}/s, out {:.0f}/s; budget used {:.2f} of {:.2f} ms per update, "
             "x{}; most run: {}; most time: {}",
             snapshot.sizes.mustHappen, snapshot.sizes.bestEffort, ToMs(snapshot.oldestMustHappenAge),
             ToMs(m_window.oldestMustHappenAge), (snapshot.queued - m_window.queuedAtStart) / windowSeconds,
             m_window.ran / windowSeconds, ToMs(m_window.budgetUsed) / updates, ToMs(m_window.budget) / updates,
             m_budgetMultiplier, byCount.empty() ? "none" : byCount, byTime.empty() ? "none" : byTime);
}

bool PlayerbotWorldThreadProcessor::QueueOperation(std::unique_ptr<PlayerbotOperation> operation)
{
    if (!operation)
    {
        LOG_ERROR("playerbots", "Attempted to queue null operation");
        return false;
    }

    bool const mustHappen = operation->MustHappen();
    Clock::time_point const now = m_now();

    std::lock_guard<std::mutex> lock(m_queueMutex);

    if (mustHappen)
        m_mustHappenQueue.push_back({std::move(operation), now});
    else
    {
        if (m_operationQueue.size() >= m_maxQueueSize)
        {
            LOG_ERROR("playerbots",
                      "PlayerbotWorldThreadProcessor best-effort queue is full ({} operations, {} must-happen "
                      "pending). Dropping operation: {}",
                      m_maxQueueSize, m_mustHappenQueue.size(), operation->GetName());

            ++m_droppedCount;
            return false;
        }

        m_operationQueue.push_back({std::move(operation), now});
    }

    ++m_queuedCount;
    m_peakQueueSize = std::max(m_peakQueueSize, GetQueueSizesLocked().Total());
    return true;
}

void PlayerbotWorldThreadProcessor::CheckQueueHealth(QueueSizes const& sizes) const
{
    uint32 threshold = (m_maxQueueSize * m_queueWarningThreshold) / 100;

    // the must-happen queue has no cap, so the best-effort cap's threshold is its backlog warning too
    if (sizes.bestEffort >= threshold || sizes.mustHappen >= threshold)
    {
        LOG_WARN("playerbots",
                 "PlayerbotWorldThreadProcessor backlog: best-effort {}% full ({}/{}), must-happen {} (uncapped).",
                 (sizes.bestEffort * 100) / m_maxQueueSize, sizes.bestEffort, m_maxQueueSize, sizes.mustHappen);
    }
}

PlayerbotWorldThreadProcessor::QueueSizes PlayerbotWorldThreadProcessor::GetQueueSizesLocked() const
{
    QueueSizes sizes;
    sizes.mustHappen = static_cast<uint32>(m_mustHappenQueue.size());
    sizes.bestEffort = static_cast<uint32>(m_operationQueue.size());
    return sizes;
}

uint32 PlayerbotWorldThreadProcessor::GetQueueSize() const
{
    return GetQueueSizes().Total();
}

PlayerbotWorldThreadProcessor::QueueSizes PlayerbotWorldThreadProcessor::GetQueueSizes() const
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    return GetQueueSizesLocked();
}

uint32 PlayerbotWorldThreadProcessor::GetOldestMustHappenAgeMs() const
{
    return ToUint32(
        std::chrono::duration_cast<std::chrono::milliseconds>(TakeSnapshot(m_now()).oldestMustHappenAge).count());
}

void PlayerbotWorldThreadProcessor::ClearQueue()
{
    std::lock_guard<std::mutex> lock(m_queueMutex);

    QueueSizes const sizes = GetQueueSizesLocked();
    if (sizes.Total() > 0)
        LOG_INFO("playerbots", "Clearing {} queued operations ({} must-happen, {} best-effort)", sizes.Total(),
                 sizes.mustHappen, sizes.bestEffort);

    m_mustHappenQueue.clear();
    m_operationQueue.clear();

    std::lock_guard<std::mutex> statsLock(m_statsMutex);
    m_stats.currentMustHappenQueueSize = 0;
    m_stats.currentBestEffortQueueSize = 0;
    m_stats.currentQueueSize = 0;
    m_stats.oldestMustHappenAgeMs = 0;
}

void PlayerbotWorldThreadProcessor::RegisterReportCounters()
{
    // The report runs on the world thread and only takes numbers; rates and budget use come from the last
    // backlog report window
    auto const statistic = [](uint32 Statistics::*field)
    {
        return [field]() -> std::size_t { return PlayerbotWorldThreadProcessor::instance().GetStatistics().*field; };
    };

    Acore::MapThreading::RegisterQueueDepthProvider(
        "playerbots", []() -> std::size_t { return PlayerbotWorldThreadProcessor::instance().GetQueueSize(); });
    Acore::MapThreading::RegisterQueueDepthProvider(
        "playerbots_must_happen",
        []() -> std::size_t { return PlayerbotWorldThreadProcessor::instance().GetQueueSizes().mustHappen; });
    Acore::MapThreading::RegisterQueueDepthProvider(
        "playerbots_oldest_ms",
        []() -> std::size_t { return PlayerbotWorldThreadProcessor::instance().GetOldestMustHappenAgeMs(); });
    Acore::MapThreading::RegisterQueueDepthProvider("playerbots_in_per_s", statistic(&Statistics::queuedPerSecond));
    Acore::MapThreading::RegisterQueueDepthProvider("playerbots_out_per_s",
                                                    statistic(&Statistics::processedPerSecond));
    Acore::MapThreading::RegisterQueueDepthProvider("playerbots_budget_used_pct",
                                                    statistic(&Statistics::budgetUsedPercent));
}

bool PlayerbotWorldThreadProcessor::InWorldThreadContext()
{
    return !Acore::MapThreading::IsMapUpdateRunning() || sMapMgr->IsWorldThread();
}

PlayerbotWorldThreadProcessor::Statistics PlayerbotWorldThreadProcessor::GetStatistics() const
{
    std::lock_guard<std::mutex> statsLock(m_statsMutex);
    return m_stats;  // Return a copy
}
