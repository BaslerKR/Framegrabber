#ifndef FRAMEGRABBERSTOPSEQUENCE_H
#define FRAMEGRABBERSTOPSEQUENCE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

/**
 * @file FramegrabberStopSequence.h
 * @brief Hardware stop sequence for one DMA channel, with failure collection.
 *
 * The documented order is the camera stream first and the frame grabber DMA
 * second. Every step runs even when the one before failed. The callbacks
 * isolate the vendor calls so the decision and collection logic can be tested
 * without a board. Stop failures stay apart from capture failures: they are
 * collected per run and reported by Framegrabber::stop(), never through the
 * capture error channel.
 */

namespace FramegrabberStopSequence
{

struct Failure
{
    unsigned int dmaIndex = 0;
    std::string call;
    std::string error;
};

class Collector
{
public:
    void add(Failure failure)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _failures.push_back(std::move(failure));
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _failures.clear();
    }

    /** @brief Returns the collected failures and clears the collection. */
    std::vector<Failure> take()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        std::vector<Failure> taken = std::move(_failures);
        _failures.clear();
        return taken;
    }

    [[nodiscard]] std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _failures.size();
    }

    /** @brief Copies the failures recorded since @p first, without clearing. */
    [[nodiscard]] std::vector<Failure> failuresSince(const std::size_t first) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (first >= _failures.size())
        {
            return {};
        }
        return std::vector<Failure>(_failures.begin() + static_cast<std::ptrdiff_t>(first), _failures.end());
    }

private:
    mutable std::mutex _mutex;
    std::vector<Failure> _failures;
};

/** @brief Physical port remembered for one DMA's camera, from the discovery scan. */
struct CameraPortEntry
{
    unsigned int dmaIndex = 0;
    bool portKnown = false;
    unsigned int physicalPort = 0;
};

/**
 * @brief Whether this DMA's camera is proven disconnected: its entry has a
 *        known physical port and the presence query finds no camera there.
 *        An unknown port or entry is never disconnected, so the stop failure
 *        that led here stays reported. The presence query receives the
 *        physical port, never the DMA index.
 */
inline bool cameraDisconnected(const std::vector<CameraPortEntry>& entries,
                             const unsigned int dmaIndex,
                             const std::function<bool(unsigned int)>& cameraAvailable)
{
    if (!cameraAvailable)
    {
        return false;
    }
    for (const auto& entry : entries)
    {
        if (entry.dmaIndex == dmaIndex)
        {
            return entry.portKnown && !cameraAvailable(entry.physicalPort);
        }
    }
    return false;
}

struct Callbacks
{
    /** Returns the vendor stop code for the camera stream (0 is success). */
    std::function<int(unsigned int)> stopCamera;
    /** Returns the vendor stop code for the DMA (0 is success). */
    std::function<int(unsigned int)> stopDma;
    std::function<std::string(int)> cameraErrorText;
    std::function<std::string(int)> dmaErrorText;
    /**
     * @brief Whether the camera is still connected. Queried only after a camera
     *        stop failure whose code the disconnected check accepts.
     */
    std::function<bool(unsigned int)> cameraConnected;
    /** @brief Camera codes that can mean a disconnected camera (checked against cameraConnected). */
    std::function<bool(int)> cameraCodeIsDisconnected;
    /** @brief DMA codes that mean already stopped / not started. */
    std::function<bool(int)> dmaCodeIsNormal;
};

/** @brief Stops the camera stream of one DMA; records a failure unless the result is normal. */
inline void stopCameraStep(const unsigned int dmaIndex, const Callbacks& callbacks, Collector& collector)
{
    if (!callbacks.stopCamera)
    {
        return;
    }
    const int code = callbacks.stopCamera(dmaIndex);
    if (code == 0)
    {
        return;
    }
    const bool disconnected = callbacks.cameraCodeIsDisconnected
        && callbacks.cameraCodeIsDisconnected(code)
        && callbacks.cameraConnected
        && !callbacks.cameraConnected(dmaIndex);
    if (!disconnected)
    {
        collector.add({dmaIndex, "Sgc_stopAcquisition",
                       callbacks.cameraErrorText ? callbacks.cameraErrorText(code) : std::to_string(code)});
    }
}

/** @brief Stops the DMA of one channel; records a failure unless the result is normal. */
inline void stopDmaStep(const unsigned int dmaIndex, const Callbacks& callbacks, Collector& collector)
{
    if (!callbacks.stopDma)
    {
        return;
    }
    const int code = callbacks.stopDma(dmaIndex);
    if (code == 0 || (callbacks.dmaCodeIsNormal && callbacks.dmaCodeIsNormal(code)))
    {
        return;
    }
    collector.add({dmaIndex, "Fg_stopAcquireEx",
                   callbacks.dmaErrorText ? callbacks.dmaErrorText(code) : std::to_string(code)});
}

/** @brief Stops the hardware of one channel: camera stream first, then the DMA. */
inline void stopChannel(const unsigned int dmaIndex, const Callbacks& callbacks, Collector& collector)
{
    stopCameraStep(dmaIndex, callbacks, collector);
    stopDmaStep(dmaIndex, callbacks, collector);
}

/**
 * @brief Whether DMA memory must be kept instead of freed, decided on the
 *        channel itself (under its resource lock) at stop time. The collector
 *        only reports; it must never be the source of this decision, because
 *        a second thread can reach the decision while the first thread is
 *        between the failed vendor call and its collector record.
 */
inline bool shouldKeepDmaMemory(const bool dmaStopFailed)
{
    return dmaStopFailed;
}

[[nodiscard]] inline std::string formatFailures(const std::vector<Failure>& failures)
{
    std::string text;
    for (const auto& failure : failures)
    {
        if (!text.empty())
        {
            text += "; ";
        }
        text += "DMA(" + std::to_string(failure.dmaIndex) + ") " + failure.call + " failed";
        if (!failure.error.empty())
        {
            text += ": " + failure.error;
        }
    }
    return text;
}

} // namespace FramegrabberStopSequence

#endif // FRAMEGRABBERSTOPSEQUENCE_H
