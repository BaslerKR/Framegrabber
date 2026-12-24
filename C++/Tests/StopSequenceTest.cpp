#include "FramegrabberStopSequence.h"

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace
{
using namespace FramegrabberStopSequence;

// Vendor codes (Basler Framegrabber SDK headers): ERR_SGC_NOT_CONNECTED in
// siso_genicam_error.h, FG_TRANSFER_NOT_ACTIVE and FG_CANNOT_STOP in
// fg_error_codes.h / basler_fg.h.
constexpr int kDisconnected = -1211;
constexpr int kNotStarted = -3010;
constexpr int kCameraFailure = -1998;
constexpr int kDmaFailure = -2042;

int failures = 0;

void expect(const bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

struct Fixture
{
    int cameraCode = 0;
    int dmaCode = 0;
    bool connected = true;
    int cameraCalls = 0;
    int dmaCalls = 0;
    int connectedCalls = 0;
    std::string order;
    bool usePortMap = false;
    std::vector<CameraPortEntry> portEntries;
    std::function<bool(unsigned int)> available;

    Callbacks callbacks()
    {
        Callbacks callbacks;
        callbacks.stopCamera = [this](const unsigned int) {
            ++cameraCalls;
            order += 'C';
            return cameraCode;
        };
        callbacks.stopDma = [this](const unsigned int) {
            ++dmaCalls;
            order += 'D';
            return dmaCode;
        };
        callbacks.cameraConnected = [this](const unsigned int dmaIndex) {
            ++connectedCalls;
            if (usePortMap)
            {
                return !cameraDisconnected(portEntries, dmaIndex, available);
            }
            return connected;
        };
        callbacks.cameraCodeIsDisconnected = [](const int code) { return code == kDisconnected; };
        callbacks.dmaCodeIsNormal = [](const int code) { return code == kNotStarted; };
        callbacks.cameraErrorText = [](const int code) {
            return "camera error " + std::to_string(code);
        };
        callbacks.dmaErrorText = [](const int code) {
            return "dma error " + std::to_string(code);
        };
        return callbacks;
    }
};
} // namespace

int main()
{
    {
        Fixture fixture;
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        expect(collector.size() == 0, "successful stops record no failure");
        expect(fixture.order == "CD", "camera stops before the DMA");
        expect(fixture.connectedCalls == 0, "connected is not queried after a successful camera stop");
    }

    {
        Fixture fixture;
        fixture.cameraCode = kCameraFailure;
        Collector collector;
        stopChannel(2, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 1, "a failed camera stop is collected once");
        expect(!failures.empty() && failures[0].dmaIndex == 2
                && failures[0].call == "Sgc_stopAcquisition"
                && failures[0].error == "camera error -1998",
            "camera failure keeps DMA index, call and vendor text");
        expect(fixture.dmaCalls == 1, "the DMA stop still runs after a camera failure");
        expect(fixture.connectedCalls == 0, "connected is not queried for a generic camera failure");
        expect(collector.take().empty(), "a taken failure is reported only once");
    }

    {
        Fixture fixture;
        fixture.dmaCode = kDmaFailure;
        Collector collector;
        stopChannel(1, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 1, "a failed DMA stop is collected once");
        expect(!failures.empty() && failures[0].dmaIndex == 1
                && failures[0].call == "Fg_stopAcquireEx",
            "DMA failure keeps DMA index and call");
    }

    {
        Fixture fixture;
        fixture.cameraCode = kCameraFailure;
        fixture.dmaCode = kDmaFailure;
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 2, "both failed steps are collected");
        expect(fixture.order == "CD", "both steps run in documented order when both fail");
        const std::string text = formatFailures(failures);
        expect(text.find("DMA(0) Sgc_stopAcquisition failed") != std::string::npos
                && text.find("DMA(0) Fg_stopAcquireEx failed") != std::string::npos,
            "formatted report names both failed calls");
    }

    {
        Fixture fixture;
        fixture.dmaCode = kNotStarted;
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        expect(collector.size() == 0, "not-started DMA stop is normal");
    }

    {
        Fixture fixture;
        fixture.cameraCode = kDisconnected;
        fixture.connected = false;
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        expect(collector.size() == 0, "disconnected camera stop is normal");
        expect(fixture.connectedCalls == 1, "connected is queried once after that failure");
        expect(fixture.dmaCalls == 1, "the DMA stop still runs for a disconnected camera");
    }

    {
        Fixture fixture;
        fixture.cameraCode = kDisconnected;
        fixture.connected = true;
        Collector collector;
        stopChannel(3, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 1, "disconnected code with a connected camera is a failure");
        expect(fixture.connectedCalls == 1, "connected is queried for the disconnected code");
    }

    {
        Fixture fixture;
        fixture.dmaCode = kDmaFailure;
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        stopChannel(1, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 2, "two DMAs collect two failures");
        expect(failures.size() == 2 && failures[0].dmaIndex == 0 && failures[1].dmaIndex == 1,
            "failures keep their DMA indices");
        collector.add({0, "Fg_stopAcquireEx", "dma error -2042"});
        collector.clear();
        expect(collector.take().empty(), "a new grab clears collected failures");
    }

    {
        // DMA index and physical port differ (crossed/multi-link layout): DMA 0
        // sits on port 2, DMA 1 on port 0. Only port 2 has no camera.
        Fixture fixture;
        fixture.cameraCode = kDisconnected;
        fixture.usePortMap = true;
        fixture.portEntries = {{0, true, 2}, {1, true, 0}};
        fixture.available = [](const unsigned int physicalPort) { return physicalPort == 0; };
        expect(cameraDisconnected(fixture.portEntries, 0, fixture.available),
            "DMA 0 is disconnected through its physical port 2");
        expect(!cameraDisconnected(fixture.portEntries, 1, fixture.available),
            "DMA 1 stays connected through its physical port 0");
        expect(!cameraDisconnected(fixture.portEntries, 7, fixture.available),
            "an unmapped DMA is never proven disconnected");
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        expect(collector.size() == 0, "unplugged camera on port 2 reports no stop error for DMA 0");
        stopChannel(1, fixture.callbacks(), collector);
        const auto failures = collector.take();
        expect(failures.size() == 1 && failures[0].dmaIndex == 1,
            "connected camera on port 0 keeps the DMA 1 stop error");
        expect(fixture.connectedCalls == 2, "presence is queried through the mapped ports");
    }

    {
        Fixture fixture;
        fixture.cameraCode = kDisconnected;
        fixture.usePortMap = true;
        fixture.portEntries = {{0, false, 0}};
        fixture.available = [](const unsigned int) { return false; };
        Collector collector;
        stopChannel(0, fixture.callbacks(), collector);
        expect(collector.size() == 1, "an unknown physical port keeps the stop error");
    }

    {
        // Race: the first thread is between the failed DMA stop and its
        // collector record while a second thread decides keep-or-free. The
        // decision lives on the channel (set under its lock inside the stop
        // callback), so it must already say "keep" while the collector is
        // still empty. Reading the collector instead would free the memory.
        struct Channel
        {
            std::mutex mutex;
            bool dmaStopFailed = false;
        };
        Channel channel;
        Collector collector;
        std::mutex gateMutex;
        std::condition_variable gateCv;
        bool dmaPaused = false;
        bool releaseDma = false;
        Callbacks callbacks;
        callbacks.stopCamera = [](const unsigned int) { return 0; };
        callbacks.stopDma = [&](const unsigned int) {
            {
                std::lock_guard<std::mutex> lock(channel.mutex);
                channel.dmaStopFailed = true;
            }
            {
                std::unique_lock<std::mutex> lock(gateMutex);
                dmaPaused = true;
                gateCv.notify_all();
                gateCv.wait(lock, [&] { return releaseDma; });
            }
            return kDmaFailure;
        };
        callbacks.dmaCodeIsNormal = [](const int code) { return code == kNotStarted; };
        callbacks.dmaErrorText = [](const int code) {
            return "dma error " + std::to_string(code);
        };
        std::thread first([&] { stopChannel(0, callbacks, collector); });
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            gateCv.wait(lock, [&] { return dmaPaused; });
        }
        expect(collector.size() == 0, "collector is still empty while the first thread pauses before reporting");
        bool keep = false;
        {
            std::lock_guard<std::mutex> lock(channel.mutex);
            keep = shouldKeepDmaMemory(channel.dmaStopFailed);
        }
        expect(keep, "keep-or-free decision sees the failure before the collector report");
        {
            std::lock_guard<std::mutex> lock(gateMutex);
            releaseDma = true;
        }
        gateCv.notify_all();
        first.join();
        expect(collector.take().size() == 1, "the paused failure is reported once after release");
    }

    if (failures != 0)
    {
        std::fprintf(stderr, "%d stop sequence test(s) failed.\n", failures);
        return 1;
    }
    return 0;
}
