#include "Framegrabber.h"
#include "FramegrabberCaptureTransaction.h"
#include "FramegrabberSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace
{

using namespace std::chrono_literals;

bool waitForStop(const Framegrabber& board)
{
    const auto deadline = std::chrono::steady_clock::now() + 60s;
    while (board.isGrabbing())
    {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

struct AlignedBlock
{
    std::vector<void*> ptrs;
    std::size_t bytes = 0;
    std::atomic<bool>* destroyed = nullptr;

    ~AlignedBlock()
    {
        for (void* p : ptrs)
        {
#ifdef _WIN32
            _aligned_free(p);
#else
            std::free(p);
#endif
        }
        if (destroyed) destroyed->store(true, std::memory_order_release);
    }
};

} // namespace

int main()
{
    FramegrabberSystem system(true, [](const std::string& message, const bool warning) {
        (warning ? std::cerr : std::cout) << "[Framegrabber] " << message << std::endl;
    });
    if (!system.isInitialized() || !system.updateFramegrabberList())
    {
        std::cerr << "Failed to initialize FramegrabberSystem.\n";
        return 1;
    }
    const auto boards = system.getCachedBoardInfo();
    if (boards.empty())
    {
        std::cout << "No Basler frame grabber board attached; skipping fixed-buffer hardware test.\n";
        return 77;
    }

    const auto applets = system.getLoadableApplets(boards.front().displayName());
    const auto applet = std::find_if(applets.begin(), applets.end(), [](const auto& item) {
        return item.name == "FrameGrabberTest" || item.path.find("FrameGrabberTest") != std::string::npos;
    });
    if (applet == applets.end())
    {
        std::cout << "FrameGrabberTest applet not available; skipping fixed-buffer hardware test.\n";
        return 77;
    }
    Framegrabber* const board = system.addFramegrabber();
    if (!board || !board->loadApplet(applet->path))
    {
        std::cerr << "Failed to load FrameGrabberTest applet: "
                  << (board ? board->lastError().message : std::string("null board")) << "\n";
        return 1;
    }

    // 1. Fixed-buffer ACQ_BLOCK + FG_UNBLOCK test: held buffer must never be overwritten by DMA.
    std::mutex fixedMu;
    std::condition_variable fixedCv;
    std::size_t fixedDelivered = 0;
    bool hasHeld = false;
    std::size_t heldIndex = 0;
    std::vector<std::uint8_t> heldSnap;
    bool heldOverwritten = false;
    std::size_t heldReusedAfterUnblock = 0;
    std::function<void(std::size_t)> fixedReuse;
    std::atomic<bool> ownerDestroyed{false};
    std::atomic<std::size_t> acquireCount{0};
    std::size_t negotiatedBytes = 0;
    std::size_t negotiatedCount = 0;

    FramegrabberDetail::FixedBufferHooks hooks;
    hooks.acquire = [&](const unsigned int, const std::size_t bytes, const std::size_t minCount,
                        std::function<void(std::size_t)> reuse) {
        acquireCount.fetch_add(1U, std::memory_order_relaxed);
        FramegrabberDetail::FixedBufferAllocation alloc;
        if ((bytes & 3U) != 0U)
        {
            std::cerr << "Fixed buffer size not a multiple of 4: " << bytes << "\n";
            return alloc;
        }
        const std::size_t count = minCount + 4U;
        auto block = std::make_shared<AlignedBlock>();
        block->bytes = bytes;
        block->destroyed = &ownerDestroyed;
        for (std::size_t i = 0; i < count; ++i)
        {
            const std::size_t allocBytes = (bytes + 4095U) & ~std::size_t{4095U};
#ifdef _WIN32
            void* p = _aligned_malloc(allocBytes, 4096U);
#else
            void* p = nullptr;
            if (posix_memalign(&p, 4096U, allocBytes) != 0) p = nullptr;
#endif
            if (!p) return alloc;
            std::memset(p, 0xCC, bytes);
            block->ptrs.push_back(p);
            alloc.buffers.push_back(p);
        }
        {
            std::lock_guard<std::mutex> lock(fixedMu);
            fixedReuse = std::move(reuse);
            negotiatedBytes = bytes;
            negotiatedCount = count;
        }
        alloc.bytes = bytes;
        alloc.owner = std::move(block);
        return alloc;
    };
    hooks.deliver = [&](const FramegrabberDetail::CaptureFrameDescriptor&,
                        const std::shared_ptr<void>& owner,
                        const std::size_t bufferIndex,
                        const std::size_t readableBytes,
                        FramegrabberDetail::FrameAnomalies&,
                        bool& deliveredOut) {
        const auto* const block = static_cast<const AlignedBlock*>(owner.get());
        std::function<void(std::size_t)> toReuse;
        {
            std::lock_guard<std::mutex> lock(fixedMu);
            const auto* const ptr = static_cast<const std::uint8_t*>(block->ptrs[bufferIndex]);
            if (!hasHeld && heldSnap.empty())
            {
                hasHeld = true;
                heldIndex = bufferIndex;
                heldSnap.assign(ptr, ptr + readableBytes);
            }
            else if (hasHeld)
            {
                if (bufferIndex == heldIndex
                    || std::memcmp(block->ptrs[heldIndex], heldSnap.data(), heldSnap.size()) != 0)
                {
                    heldOverwritten = true;
                }
                toReuse = fixedReuse;
            }
            else
            {
                if (bufferIndex == heldIndex) ++heldReusedAfterUnblock;
                toReuse = fixedReuse;
            }
            ++fixedDelivered;
        }
        fixedCv.notify_all();
        deliveredOut = true;
        if (toReuse) toReuse(bufferIndex);
        return FramegrabberDetail::CaptureTransactionOutcome::Delivered;
    };

    FramegrabberDetail::CaptureTransactionAccess::setFixedBufferHooks(*board, std::move(hooks));
    board->grab(0);
    {
        std::unique_lock<std::mutex> lock(fixedMu);
        const bool gotFirst = fixedCv.wait_for(lock, 60s, [&] { return fixedDelivered >= 16U; });
        if (!gotFirst || heldOverwritten || !hasHeld)
        {
            std::cerr << "Fixed-buffer ACQ_BLOCK phase 1 failed: delivered=" << fixedDelivered
                      << " overwritten=" << heldOverwritten << " hasHeld=" << hasHeld << "\n";
            lock.unlock();
            board->stop();
            return 2;
        }
        // Unblock the held slot via reuse() and verify it cycles back into DMA reception.
        const std::size_t idx = heldIndex;
        const auto fn = fixedReuse;
        hasHeld = false;
        lock.unlock();
        if (fn) fn(idx);

        lock.lock();
        const bool cycled = fixedCv.wait_for(lock, 60s, [&] { return heldReusedAfterUnblock >= 1U; });
        if (!cycled)
        {
            std::cerr << "Unblocked buffer never cycled back into DMA: delivered=" << fixedDelivered << "\n";
            lock.unlock();
            board->stop();
            return 3;
        }
    }

    if (!board->stop() || !waitForStop(*board))
    {
        std::cerr << "Failed to stop fixed-buffer capture cleanly.\n";
        return 4;
    }
    FramegrabberDetail::CaptureTransactionAccess::clearFixedBufferHooks(*board);
    if (acquireCount.load() != 1U || !ownerDestroyed.load(std::memory_order_acquire))
    {
        std::cerr << "Fixed-buffer teardown check failed: acquire=" << acquireCount.load()
                  << " ownerDestroyed=" << ownerDestroyed.load() << "\n";
        return 5;
    }

    // 2. The copying path must keep working cleanly on the same board afterwards: first when the consumer cannot
    // give its buffers, then without hooks.
    std::atomic<std::size_t> managedCount{0};
    const auto cbId = board->registerGrabCallback([&](const Framegrabber::Image& img, std::size_t) {
        if (img.data() != nullptr && img.width > 0 && img.height > 0)
            managedCount.fetch_add(1U, std::memory_order_release);
    });
    if (cbId == 0) return 6;
    FramegrabberDetail::FixedBufferHooks refusing;
    refusing.acquire = [&](unsigned int, std::size_t, std::size_t, std::function<void(std::size_t)>)
        -> FramegrabberDetail::FixedBufferAllocation {
        acquireCount.fetch_add(1U, std::memory_order_relaxed);
        throw std::runtime_error("No memory for frame buffers.");
    };
    refusing.deliver = [](const FramegrabberDetail::CaptureFrameDescriptor&, const std::shared_ptr<void>&,
                          std::size_t, std::size_t, FramegrabberDetail::FrameAnomalies&, bool&) {
        return FramegrabberDetail::CaptureTransactionOutcome::DroppedInvalidOrFailed;
    };
    FramegrabberDetail::CaptureTransactionAccess::setFixedBufferHooks(*board, std::move(refusing));
    board->grab(3);
    if (!waitForStop(*board) || managedCount.load(std::memory_order_acquire) != 3U || acquireCount.load() != 2U)
    {
        std::cerr << "Capture without the consumer's buffers failed: count=" << managedCount.load()
                  << " acquire=" << acquireCount.load() << "\n";
        return 8;
    }
    FramegrabberDetail::CaptureTransactionAccess::clearFixedBufferHooks(*board);
    managedCount.store(0U, std::memory_order_release);
    board->grab(3);
    if (!waitForStop(*board) || managedCount.load(std::memory_order_acquire) != 3U)
    {
        std::cerr << "Managed-mode follow-up grab failed: count=" << managedCount.load() << "\n";
        return 7;
    }
    board->deregisterGrabCallback(cbId);
    board->close();

    std::cout << "Fixed-buffer ACQ_BLOCK/FG_UNBLOCK hardware test passed on " << boards.front().displayName()
              << " (" << negotiatedCount << "x" << negotiatedBytes << " bytes, delivered=" << fixedDelivered
              << ", unblockedReused=" << heldReusedAfterUnblock << ", managedFollowUp=3).\n";
    return 0;
}
