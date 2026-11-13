/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerbotWorldThreadProcessor.h"
#include "Log.h"
#include "MapMgr.h"
#include "MapThreading.h"
#include "Timer.h"
#include <algorithm>

void PlayerbotWorldThreadProcessor::Update(uint32 diff)
{
    if (!m_enabled)
        return;

    // Accumulate time
    m_timeSinceLastUpdate += diff;

    // Don't process too frequently to reduce overhead
    if (m_timeSinceLastUpdate < m_updateInterval)
        return;

    m_timeSinceLastUpdate = 0;

    // Check queue health (warn if getting full)
    CheckQueueHealth();

    // Process a batch of operations
    ProcessBatch();
}

bool PlayerbotWorldThreadProcessor::QueueOperation(std::unique_ptr<PlayerbotOperation> operation)
{
    if (!operation)
    {
        LOG_ERROR("playerbots", "Attempted to queue null operation");
        return false;
    }

    bool const mustHappen = operation->MustHappen();

    std::lock_guard<std::mutex> lock(m_queueMutex);

    if (mustHappen)
        m_mustHappenQueue.push(std::move(operation));
    else
    {
        if (m_operationQueue.size() >= m_maxQueueSize)
        {
            LOG_ERROR("playerbots",
                      "PlayerbotWorldThreadProcessor best-effort queue is full ({} operations, {} must-happen "
                      "pending). Dropping operation: {}",
                      m_maxQueueSize, m_mustHappenQueue.size(), operation->GetName());

            std::lock_guard<std::mutex> statsLock(m_statsMutex);
            m_stats.totalOperationsSkipped++;
            return false;
        }

        m_operationQueue.push(std::move(operation));
    }

    UpdateQueueSizeStatsLocked();
    return true;
}

void PlayerbotWorldThreadProcessor::ProcessBatch()
{
    // Extract a batch of operations from the queue
    std::vector<std::unique_ptr<PlayerbotOperation>> batch;
    batch.reserve(m_batchSize);

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);

        // Extract up to batchSize operations, must-happen first
        while (!m_mustHappenQueue.empty() && batch.size() < m_batchSize)
        {
            batch.push_back(std::move(m_mustHappenQueue.front()));
            m_mustHappenQueue.pop();
        }

        while (!m_operationQueue.empty() && batch.size() < m_batchSize)
        {
            batch.push_back(std::move(m_operationQueue.front()));
            m_operationQueue.pop();
        }

        UpdateQueueSizeStatsLocked();
    }

    // Execute operations outside of lock to avoid blocking queue
    uint32 totalExecutionTime = 0;
    for (auto& operation : batch)
    {
        if (!operation)
            continue;

        try
        {
            // Check if operation is still valid
            if (!operation->IsValid())
            {
                LOG_DEBUG("playerbots", "Skipping invalid operation: {}", operation->GetName());

                std::lock_guard<std::mutex> statsLock(m_statsMutex);
                m_stats.totalOperationsSkipped++;
                continue;
            }

            // Time the execution
            uint32 startTime = getMSTime();

            // Execute the operation
            bool success = operation->Execute();

            uint32 executionTime = GetMSTimeDiffToNow(startTime);
            totalExecutionTime += executionTime;

            // Log slow operations
            if (executionTime > 100)
                LOG_WARN("playerbots", "Slow operation: {} took {}ms", operation->GetName(), executionTime);

            // Update statistics
            std::lock_guard<std::mutex> statsLock(m_statsMutex);
            if (success)
                m_stats.totalOperationsProcessed++;
            else
            {
                m_stats.totalOperationsFailed++;
                LOG_DEBUG("playerbots", "Operation failed: {}", operation->GetName());
            }
        }
        // A throwing operation is dropped, also a must-happen one: run again, it would most likely throw again and
        // block the queue. The log says which kind it was, since a dropped must-happen change leaves state wrong
        catch (std::exception const& e)
        {
            LOG_ERROR("playerbots", "Exception in {} operation {}, dropped: {}",
                      operation->MustHappen() ? "must-happen" : "best-effort", operation->GetName(), e.what());

            std::lock_guard<std::mutex> statsLock(m_statsMutex);
            m_stats.totalOperationsFailed++;
        }
        catch (...)
        {
            LOG_ERROR("playerbots", "Unknown exception in {} operation {}, dropped",
                      operation->MustHappen() ? "must-happen" : "best-effort", operation->GetName());

            std::lock_guard<std::mutex> statsLock(m_statsMutex);
            m_stats.totalOperationsFailed++;
        }
    }

    // Update average execution time
    if (!batch.empty())
    {
        std::lock_guard<std::mutex> statsLock(m_statsMutex);
        uint32 avgTime = totalExecutionTime / static_cast<uint32>(batch.size());
        // Exponential moving average
        m_stats.averageExecutionTimeMs =
            (m_stats.averageExecutionTimeMs * 9 + avgTime) / 10;  // 90% old, 10% new
    }
}

void PlayerbotWorldThreadProcessor::CheckQueueHealth()
{
    QueueSizes const sizes = GetQueueSizes();
    uint32 threshold = (m_maxQueueSize * m_queueWarningThreshold) / 100;

    // the must-happen queue has no cap, so the best-effort cap's threshold is its backlog warning too
    if (sizes.bestEffort >= threshold || sizes.mustHappen >= threshold)
    {
        LOG_WARN("playerbots",
                 "PlayerbotWorldThreadProcessor backlog: best-effort {}% full ({}/{}), must-happen {} (uncapped). "
                 "Consider increasing update frequency or batch size.",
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

void PlayerbotWorldThreadProcessor::UpdateQueueSizeStatsLocked()
{
    QueueSizes const sizes = GetQueueSizesLocked();

    std::lock_guard<std::mutex> statsLock(m_statsMutex);
    m_stats.currentMustHappenQueueSize = sizes.mustHappen;
    m_stats.currentBestEffortQueueSize = sizes.bestEffort;
    m_stats.currentQueueSize = sizes.Total();
    m_stats.maxQueueSize = std::max(m_stats.maxQueueSize, m_stats.currentQueueSize);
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

void PlayerbotWorldThreadProcessor::ClearQueue()
{
    std::lock_guard<std::mutex> lock(m_queueMutex);

    QueueSizes const sizes = GetQueueSizesLocked();
    if (sizes.Total() > 0)
        LOG_INFO("playerbots", "Clearing {} queued operations ({} must-happen, {} best-effort)", sizes.Total(),
                 sizes.mustHappen, sizes.bestEffort);

    while (!m_mustHappenQueue.empty())
        m_mustHappenQueue.pop();

    while (!m_operationQueue.empty())
        m_operationQueue.pop();

    UpdateQueueSizeStatsLocked();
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
