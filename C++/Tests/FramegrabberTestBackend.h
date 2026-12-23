#pragma once

#include "FramegrabberSourceController.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

/**
 * @brief Synthetic Framegrabber module surface for adapter tests.
 *
 * No SDK, board, camera or applet is touched. The state copies the shapes the real module
 * returns, so the controller sees the same tree, access modes and readback rules.
 */
struct FramegrabberTestState
{
    std::mutex mutex;
    std::vector<FramegrabberSystem::BoardInfo> boards;
    std::vector<Framegrabber::AppletInfo> catalog;
    std::vector<Framegrabber::AppletFeatureNode> appletModel;
    /** @brief Applet values keyed by (dma << 32) | parameter id. */
    std::map<std::uint64_t, std::int64_t> integers;
    std::map<std::uint64_t, double> floats;
    std::map<std::uint64_t, std::string> strings;
    std::map<std::string, std::string> cameraValues;
    std::mutex observationGateMutex;
    std::condition_variable observationGate;
    bool blockObservation = false;
    bool observationEntered = false;
    bool opened = false;
    bool grabbing = false;
    bool failLiveGrab = false;
    bool control = false;
    std::uint64_t generation = 0;
    int dmaCount = 2;
    int appletCommands = 0;
    int appletCatalogReads = 0;
    int cameraCommands = 0;
    std::vector<unsigned int> cameraDmas{0};
    std::string appletPath;
    std::string appletName;
    std::string loadedBoard;
    std::string configuration;
    std::string savedConfiguration;
    std::string outsideMcfApplet = "C:/outside/legacy.hap";
    /** @brief Let an opt-in test accept an existing external applet file without cataloging it. */
    bool acceptAnyAppletFile = false;
    /** @brief Let an opt-in test apply a non-catalog MCF path without changing the fake catalog. */
    bool acceptAnyConfiguration = false;
    /** @brief Let an opt-in test make an MCF reference an applet outside the catalog. */
    bool mcfReferencesOutsideApplet = false;
    /** @brief Let an opt-in test fail configuration saves. */
    bool failSaveConfiguration = false;
    /** @brief Let an opt-in test fail a configuration load after clearing the path. */
    bool failConfigurationLoadAfterClearingPath = false;
    bool throwAfterNextAppletWrite = false;
    bool extendedCameraXml = false;
    bool cameraXmlEmpty = false;
    bool failCameraGateReads = false;
    bool failCameraAvailabilityReads = false;
    bool cameraWidthAvailable = true;
    bool cameraWidthImplemented = true;
    bool failCameraImplementationReads = false;
    int notImplementedCameraWidthReads = 0;
    int notImplementedCameraWidthWrites = 0;
    int unavailableCameraWidthReads = 0;
    bool widthPrototypeMissing = false;
    bool disconnectBeforePrototype = false;
    std::int64_t widthMaximum = 65535;
    std::optional<Framegrabber::ParameterValue> widthPrototypeOverride;
    std::vector<std::pair<std::int64_t, Framegrabber::ParameterValue>> parameterWrites;

    [[nodiscard]] std::string cameraXml(const bool extended) const
    {
        std::string xml = R"(<?xml version="1.0"?>
<RegisterDescription>
  <RegisterBlock>
    <Category Name="Root">
      <pFeature>Image</pFeature>
    </Category>
    <Category Name="Image">
      <DisplayName>Image</DisplayName>
      <pFeature>Width</pFeature>
      <pFeature>PixelFormat</pFeature>
      <pFeature>SerialNumber</pFeature>
      <pFeature>Gain</pFeature>
      <pFeature>Test</pFeature>
    </Category>
    <Integer Name="Width">
      <DisplayName>Width</DisplayName>
      <Description>Sensor width</Description>
      <Unit>px</Unit>
      <Visibility>Beginner</Visibility>
      <pValue>WidthReg</pValue>
      <pIsImplemented>WidthImplemented</pIsImplemented>
      <pIsAvailable>WidthAvailable</pIsAvailable>
    </Integer>
    <Integer Name="WidthReg">
      <AccessMode>RW</AccessMode>
    </Integer>
    <Integer Name="WidthImplemented">
      <pValue>WidthImplementedReg</pValue>
    </Integer>
    <Integer Name="WidthImplementedReg">
      <AccessMode>RO</AccessMode>
    </Integer>
    <Boolean Name="WidthAvailable">
      <pValue>WidthAvailableReg</pValue>
    </Boolean>
    <Boolean Name="WidthAvailableReg">
      <AccessMode>RW</AccessMode>
    </Boolean>
    <Enumeration Name="PixelFormat">
      <DisplayName>Pixel format</DisplayName>
      <Visibility>Expert</Visibility>
      <pValue>PixelFormatReg</pValue>
      <EnumEntry Name="Mono8"><Value>0</Value></EnumEntry>
      <EnumEntry Name="RGB8"><Value>1</Value></EnumEntry>
    </Enumeration>
    <Enumeration Name="PixelFormatReg">
      <AccessMode>RW</AccessMode>
    </Enumeration>
    <String Name="SerialNumber">
      <DisplayName>Serial number</DisplayName>
      <ImposedAccessMode>RO</ImposedAccessMode>
      <pValue>SerialReg</pValue>
    </String>
    <String Name="SerialReg">
      <AccessMode>RW</AccessMode>
    </String>
    <Float Name="Gain">
      <DisplayName>Gain</DisplayName>
      <pValue>GainReg</pValue>
      <pIsLocked>GainLocked</pIsLocked>
    </Float>
    <Float Name="GainReg">
      <AccessMode>RW</AccessMode>
    </Float>
    <Boolean Name="GainLocked">
      <pValue>GainLockedReg</pValue>
    </Boolean>
    <Boolean Name="GainLockedReg">
      <AccessMode>RW</AccessMode>
    </Boolean>
    <Command Name="Test">
      <DisplayName>Test</DisplayName>
      <Visibility>Guru</Visibility>
      <pCommand>TestReg</pCommand>
    </Command>
    <Command Name="TestReg">
      <AccessMode>WO</AccessMode>
    </Command>
  </RegisterBlock>
</RegisterDescription>)";
        if (extended)
        {
            const std::string height = R"(
    <Integer Name="Height">
      <DisplayName>Height</DisplayName>
      <pValue>HeightReg</pValue>
    </Integer>
    <Integer Name="HeightReg">
      <AccessMode>RW</AccessMode>
    </Integer>)";
            const auto close = xml.rfind("  </RegisterBlock>");
            xml.insert(close, height + "\n");
            const auto feature = xml.find("      <pFeature>Test</pFeature>");
            xml.insert(feature + std::string("      <pFeature>Test</pFeature>").size(),
                       "\n      <pFeature>Height</pFeature>");
        }
        return xml;
    }

};

/** @brief Builds one ready-to-use synthetic backend and its owned state. */
struct FramegrabberTestBackend
{
    FramegrabberTestState state;

    FramegrabberTestBackend()
    {
        FramegrabberSystem::BoardInfo board;
        board.index = 0;
        board.name = "Test Board";
        board.serial = "SN1";
        board.firmware = "1.0";
        board.driver = "5.11";
        board.hardware = "imaFlex CXP-12 Penta";
        state.boards.push_back(board);

        Framegrabber::AppletInfo first;
        first.name = "Acquisition";
        first.file = "Acquisition.hap";
        first.path = "C:/applets/Acquisition.hap";
        first.version = "1.2";
        first.description = "Synthetic acquisition applet";
        first.dmaCount = 2;
        first.cameraCount = 1;
        first.active = true;
        first.supportsCameraControl = true;
        Framegrabber::AppletInfo second;
        second.name = "Second";
        second.file = "Second.hap";
        second.path = "C:/applets/Second.hap";
        second.version = "1.0";
        second.dmaCount = 1;
        Framegrabber::AppletInfo duplicate = second;
        duplicate.file = "Second-alt.hap";
        duplicate.path = "C:/applets/Second-alt.hap";
        state.catalog = {first, second, duplicate};

        auto integer = [](const char* name, const std::int64_t id, const bool writable) {
            Framegrabber::AppletFeatureNode node;
            node.name = name;
            node.accessName = name;
            node.displayName = name;
            node.parameterId = id;
            node.kind = Framegrabber::AppletFeatureKind::Integer;
            node.readable = true;
            node.writable = writable;
            return node;
        };
        Framegrabber::AppletFeatureNode acquisition;
        acquisition.name = "Acquisition";
        acquisition.displayName = "Acquisition";
        acquisition.kind = Framegrabber::AppletFeatureKind::Category;
        acquisition.children.push_back(integer("Width", 1, true));
        Framegrabber::AppletFeatureNode mode;
        mode.name = "Mode";
        mode.accessName = "Mode";
        mode.displayName = "Mode";
        mode.parameterId = 2;
        mode.kind = Framegrabber::AppletFeatureKind::Enumeration;
        mode.readable = true;
        mode.writable = true;
        mode.enumEntries = {{"Off", "Off", 0}, {"On", "On", 1}};
        acquisition.children.push_back(mode);
        Framegrabber::AppletFeatureNode acquire;
        acquire.name = "Acquire";
        acquire.accessName = "Acquire";
        acquire.displayName = "Acquire";
        acquire.parameterId = 3;
        acquire.kind = Framegrabber::AppletFeatureKind::Command;
        acquire.readable = false;
        acquire.writable = true;
        acquisition.children.push_back(acquire);
        Framegrabber::AppletFeatureNode device;
        device.name = "Device";
        device.displayName = "Device";
        device.kind = Framegrabber::AppletFeatureKind::Category;
        Framegrabber::AppletFeatureNode model;
        model.name = "Model";
        model.accessName = "Model";
        model.displayName = "Model";
        model.parameterId = 4;
        model.kind = Framegrabber::AppletFeatureKind::String;
        model.readable = true;
        model.writable = false;
        device.children.push_back(model);
        Framegrabber::AppletFeatureNode gain;
        gain.name = "Gain";
        gain.accessName = "Gain";
        gain.displayName = "Gain";
        gain.parameterId = 5;
        gain.kind = Framegrabber::AppletFeatureKind::Float;
        gain.readable = true;
        gain.writable = true;
        device.children.push_back(gain);
        state.appletModel = {acquisition, device};

        for (unsigned int dma = 0; dma < 2; ++dma)
        {
            const std::uint64_t base = std::uint64_t(dma) << 32;
            state.integers[base | 1] = dma == 0 ? 640 : 320;
            state.integers[base | 2] = 0;
            state.integers[base | 3] = 0;
            state.strings[base | 4] = dma == 0 ? "Synthetic" : "Second";
            state.floats[base | 5] = dma == 0 ? 1.5 : 2.5;
        }
        state.cameraValues["Width"] = "1280";
        state.cameraValues["PixelFormat"] = "Mono8";
        state.cameraValues["SerialNumber"] = "SN-1";
        state.cameraValues["Gain"] = "1.5";
    }

    [[nodiscard]] FramegrabberSourceController::Backend backend()
    {
        FramegrabberSourceController::Backend result;
        auto* shared = &state;
        result.boards = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->boards;
        };
        result.isOpened = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened;
        };
        result.connectedBoard = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened ? shared->boards.front().displayName() : std::string{};
        };
        result.loadedAppletName = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened ? shared->appletName : std::string{};
        };
        result.loadedAppletVersion = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened ? std::string("1.2") : std::string{};
        };
        result.appletPath = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened ? shared->appletPath : std::string{};
        };
        result.configurationPath = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->opened ? shared->configuration : std::string{};
        };
        result.connectionGeneration = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->generation;
        };
        result.refreshAppletCatalog = [shared](const std::string&) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return !shared->opened;
        };
        result.appletCatalog = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            ++shared->appletCatalogReads;
            return shared->catalog;
        };
        result.resolveApplet = [shared](const std::string& reference) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            for (const auto& applet : shared->catalog)
                if (applet.name == reference || applet.file == reference || applet.path == reference)
                    return applet.path;
            return std::string{};
        };
        result.loadApplet = [shared](const std::string& reference, const std::string& board) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (shared->acceptAnyAppletFile && !reference.empty())
            {
                shared->opened = true;
                shared->grabbing = false;
                ++shared->generation;
                shared->appletName = reference;
                shared->appletPath = reference;
                shared->loadedBoard = board;
                shared->configuration.clear();
                return true;
            }
            for (const auto& applet : shared->catalog)
            {
                if (applet.name != reference && applet.file != reference && applet.path != reference)
                    continue;
                shared->opened = true;
                shared->grabbing = false;
                ++shared->generation;
                shared->appletName = applet.name;
                shared->appletPath = applet.path;
                shared->loadedBoard = board;
                shared->configuration.clear();
                return true;
            }
            return false;
        };
        result.appletPathFromConfiguration = [shared](const std::string& configuration, const std::string&) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (shared->mcfReferencesOutsideApplet && !configuration.empty())
                return shared->outsideMcfApplet;
            if (shared->acceptAnyConfiguration && !configuration.empty()
                && !shared->catalog.empty())
                return shared->catalog.front().path;
            if (configuration == "outside.mcf") return shared->outsideMcfApplet;
            if (configuration == "installed.mcf" && !shared->catalog.empty())
                return shared->catalog.front().path;
            return std::string{};
        };
        result.loadAppletConfiguration =
            [shared](const std::string& applet, const std::string& configuration, const std::string& board) {
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (shared->failConfigurationLoadAfterClearingPath)
                {
                    shared->configuration.clear();
                    return false;
                }
                std::string path = applet;
                if (path.empty())
                    path = (shared->acceptAnyConfiguration || configuration == "installed.mcf")
                        && !shared->catalog.empty()
                        ? shared->catalog.front().path
                        : shared->outsideMcfApplet;
                shared->opened = true;
                shared->grabbing = false;
                ++shared->generation;
                shared->appletName = "Configured";
                shared->appletPath = path;
                shared->loadedBoard = board;
                shared->configuration = configuration;
                return true;
            };
        result.saveConfiguration = [shared](const std::string& configuration) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (shared->failSaveConfiguration) return false;
            shared->savedConfiguration = configuration;
            return true;
        };
        result.close = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->opened = false;
            shared->grabbing = false;
        };
        result.isGrabbing = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->grabbing;
        };
        result.dmaCount = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->dmaCount;
        };
        result.tryBeginControl = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (shared->control) return false;
            shared->control = true;
            return true;
        };
        result.endControl = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->control = false;
        };
        result.controlBusy = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->control;
        };
        result.lastError = [] { return Framegrabber::OperationError{0, {}}; };
        result.acquisitionStatistics = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            std::vector<Framegrabber::ChannelStatistics> channels;
            for (int dma = 0; dma < shared->dmaCount; ++dma)
            {
                Framegrabber::ChannelStatistics channel;
                channel.dmaIndex = static_cast<unsigned int>(dma);
                channels.push_back(channel);
            }
            return channels;
        };
        result.cameraDiscovery = [] { return Framegrabber::CameraDiscovery{0, {}, false}; };
        result.refreshCameras = [](Framegrabber::CameraTransport) { return true; };
        result.cachedCameras = [shared](Framegrabber::CameraTransport transport) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (transport != Framegrabber::CameraTransport::CoaXPress)
                return std::vector<Framegrabber::CameraInfo>{};
            std::vector<Framegrabber::CameraInfo> cameras;
            for (const unsigned int dma : shared->cameraDmas)
                cameras.push_back(Framegrabber::CameraInfo{
                    transport, dma, "Basler", "acA1300", "12345", true});
            return cameras;
        };
        result.runtimeDiagnostics = [shared](std::optional<unsigned>) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return Framegrabber::RuntimeDiagnostics{shared->grabbing, 0, 0};
        };
        result.grab = [shared](const std::size_t frames) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (frames == 0 && shared->failLiveGrab)
                throw std::runtime_error("Synthetic Live grab failure.");
            shared->grabbing = true;
        };
        result.stop = [shared] {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->grabbing = false;
        };
        result.appletFeatureModel = [shared](unsigned) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            return shared->appletModel;
        };
        result.appletParameterLimits = [shared](std::int64_t id, unsigned) {
            Framegrabber::AppletParameterLimits limits;
            if (id == 1)
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                limits.minimum = std::int64_t{1};
                limits.maximum = shared->widthMaximum;
                limits.increment = std::int64_t{1};
            }
            else if (id == 5)
            {
                limits.minimum = 0.0;
                limits.maximum = 10.0;
                limits.increment = 0.5;
            }
            return limits;
        };
        result.getAppletParameter = [shared](std::int64_t id, unsigned dma,
                                             Framegrabber::ParameterValue& value, bool) {
            if (id == 5)
            {
                std::unique_lock<std::mutex> gate(shared->observationGateMutex);
                if (shared->blockObservation)
                {
                    shared->observationEntered = true;
                    shared->observationGate.notify_all();
                    shared->observationGate.wait(gate, [shared] {
                        return !shared->blockObservation;
                    });
                }
            }
            std::lock_guard<std::mutex> lock(shared->mutex);
            const std::uint64_t key = (std::uint64_t(dma) << 32) | std::uint64_t(id);
            switch (id)
            {
            case 1: value = shared->integers.at(key); return true;
            case 2: value = shared->integers.at(key); return true;
            case 3: value = std::int64_t{0}; return true;
            case 4: value = shared->strings.at(key); return true;
            case 5: value = shared->floats.at(key); return true;
            default: return false;
            }
        };
        result.appletParameterPrototype = [shared](std::int64_t id, unsigned) -> std::optional<Framegrabber::ParameterValue> {
            if (id == 1)
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (shared->disconnectBeforePrototype)
                {
                    shared->opened = false;
                    return std::nullopt;
                }
                if (shared->widthPrototypeMissing) return std::nullopt;
                if (shared->widthPrototypeOverride) return shared->widthPrototypeOverride;
            }
            switch (id)
            {
            case 1:
            case 2:
            case 3: return std::int64_t{0};
            case 4: return std::string{};
            case 5: return 0.0;
            default: return std::nullopt;
            }
        };
        result.setAppletParameter = [shared](std::int64_t id, unsigned dma,
                                             const Framegrabber::ParameterValue& value, bool, bool,
                                             int* sdkResult) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            const std::uint64_t key = (std::uint64_t(dma) << 32) | std::uint64_t(id);
            if (const auto* number = std::get_if<std::int64_t>(&value)) shared->integers[key] = *number;
            else if (const auto* number = std::get_if<double>(&value)) shared->floats[key] = *number;
            else if (const auto* text = std::get_if<std::string>(&value)) shared->strings[key] = *text;
            shared->parameterWrites.emplace_back(id, value);
            if (std::exchange(shared->throwAfterNextAppletWrite, false))
                throw std::runtime_error("Synthetic applet write failure after apply.");
            if (sdkResult) *sdkResult = 0;
            return true;
        };
        result.executeAppletCommand = [shared](unsigned, std::int64_t, int* sdkResult) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            ++shared->appletCommands;
            if (sdkResult) *sdkResult = 0;
            return true;
        };
        result.cameraCapabilities = [] {
            return std::vector<Framegrabber::CameraControlCapability>{
                Framegrabber::CameraControlCapability{
                    Framegrabber::CameraTransport::CoaXPress, true, true, true}};
        };
        result.cameraFeatureXml = [shared](Framegrabber::CameraTransport transport, unsigned dma) {
            if (transport != Framegrabber::CameraTransport::CoaXPress) return std::string{};
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (std::find(shared->cameraDmas.begin(), shared->cameraDmas.end(), dma)
                == shared->cameraDmas.end())
                return std::string{};
            if (shared->cameraXmlEmpty) return std::string{};
            return shared->cameraXml(shared->extendedCameraXml);
        };
        result.getCameraFeature = [shared](Framegrabber::CameraTransport, unsigned,
                                           const std::string& name, Framegrabber::ParameterValue& value) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (name == "Width")
            {
                if (!shared->cameraWidthImplemented)
                {
                    ++shared->notImplementedCameraWidthReads;
                    return false;
                }
                if (!shared->cameraWidthAvailable) ++shared->unavailableCameraWidthReads;
                const auto stored = shared->cameraValues.find(name);
                value = std::int64_t{stored == shared->cameraValues.end()
                    ? 1280 : std::stoll(stored->second)};
                return true;
            }
            if (name == "PixelFormat" || name == "SerialNumber")
            {
                value = shared->cameraValues.at(name);
                return true;
            }
            if (name == "GainLocked")
            {
                if (shared->failCameraGateReads) return false;
                value = std::int64_t{1};
                return true;
            }
            if (name == "WidthImplemented")
            {
                if (shared->failCameraImplementationReads) return false;
                value = std::int64_t{shared->cameraWidthImplemented ? 1 : 0};
                return true;
            }
            if (name == "WidthAvailable")
            {
                if (shared->failCameraAvailabilityReads) return false;
                value = std::int64_t{shared->cameraWidthAvailable ? 1 : 0};
                return true;
            }
            if (name == "Gain")
            {
                value = std::stod(shared->cameraValues.at(name));
                return true;
            }
            if (name == "Test")
            {
                value = std::int64_t{0};
                return true;
            }
            return false;
        };
        result.cameraFeatureLimits = [](Framegrabber::CameraTransport, unsigned,
                                        const std::string& name, bool floating) {
            Framegrabber::AppletParameterLimits limits;
            if (name == "Width" && !floating)
            {
                limits.minimum = std::int64_t{1};
                limits.maximum = std::int64_t{8192};
                limits.increment = std::int64_t{1};
            }
            return limits;
        };
        result.setCameraFeature = [shared](Framegrabber::CameraTransport, unsigned,
                                           const std::string& name,
                                           const Framegrabber::ParameterValue& value, bool) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            if (name == "Width" && !shared->cameraWidthImplemented)
            {
                ++shared->notImplementedCameraWidthWrites;
                return false;
            }
            if (const auto* number = std::get_if<std::int64_t>(&value))
                shared->cameraValues[name] = std::to_string(*number);
            else if (const auto* number = std::get_if<double>(&value))
                shared->cameraValues[name] = std::to_string(*number);
            else if (const auto* text = std::get_if<std::string>(&value))
                shared->cameraValues[name] = *text;
            return true;
        };
        result.executeCameraCommand = [shared](Framegrabber::CameraTransport, unsigned,
                                               const std::string&) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            ++shared->cameraCommands;
            return true;
        };
        return result;
    }
};

/** @brief Installs a synthetic backend into a controller created without a Framegrabber. */
struct FramegrabberControllerTestAccess
{
    static void beginImageRejectionRun(FramegrabberSourceController& controller, bool single)
    {
        controller.beginImageRejectionRun(single);
    }

    static void reportImageRejection(FramegrabberSourceController& controller, const GraphicsImage& image,
                                     unsigned int dma, GraphicsImageFailure failure)
    {
        controller.reportImageRejection(image, dma, failure);
    }

    static void install(FramegrabberSourceController& controller, FramegrabberTestBackend& backend)
    {
        controller._backend = backend.backend();
        controller._sessionAvailable.store(true, std::memory_order_release);
    }

    /** @brief Publishes one delta through the module-owned bounded queue. */
    static void publishDelta(FramegrabberSourceController& controller, const std::string& connection,
                             std::vector<DeviceParameterDescriptor> descriptors)
    {
        controller._notifications.publishDelta(connection, std::move(descriptors), {});
    }

    static void drain(FramegrabberSourceController& controller)
    {
        controller._notifications.drain();
    }

    /** @brief Wakes the module observation thread without a public API call. */
    static void wakeObservation(FramegrabberSourceController& controller, bool snapshot)
    {
        controller.wakeObservation(snapshot);
    }

    /** @brief Installs a controlled inventory revision allocator state for boundary tests. */
    static void setInventoryRevisionState(FramegrabberSourceController& controller,
                                          std::uint64_t counter, bool exhausted)
    {
        std::lock_guard<std::mutex> lock(controller._observationMutex);
        controller._inventoryRevisionCounter = counter;
        controller._inventoryRevisionExhausted = exhausted;
    }

    /** @brief Reads the current inventory revision allocator state. */
    static std::pair<std::uint64_t, bool> inventoryRevisionState(
        const FramegrabberSourceController& controller)
    {
        std::lock_guard<std::mutex> lock(controller._observationMutex);
        return {controller._inventoryRevisionCounter, controller._inventoryRevisionExhausted};
    }

    /** @brief Counts retained per-scope descriptor-order baselines. */
    static std::size_t scopeBaselineCount(const FramegrabberSourceController& controller)
    {
        std::lock_guard<std::mutex> lock(controller._observationMutex);
        return controller._scopeOrderBaselines.size();
    }

    /** @brief Retained generation-keyed state sizes for one controller. */
    struct GenerationStateCounts
    {
        std::size_t observations = 0;
        std::size_t publishedObservations = 0;
        std::size_t cameraDeclarations = 0;
        std::size_t cameraXmlBytes = 0;
        std::size_t inventoryRevisions = 0;
        std::size_t scopeBaselines = 0;
        std::size_t wildcardScopeOrders = 0;
    };

    /** @brief Copies retained generation-keyed state sizes under the observation lock. */
    static GenerationStateCounts generationStateCounts(const FramegrabberSourceController& controller)
    {
        std::lock_guard<std::mutex> lock(controller._observationMutex);
        GenerationStateCounts counts;
        counts.observations = controller._observations.size();
        counts.publishedObservations = controller._publishedObservations.size();
        counts.cameraDeclarations = controller._cameraDeclarations.size();
        for (const auto& entry : controller._cameraDeclarations)
            counts.cameraXmlBytes += entry.second.xml.size();
        counts.inventoryRevisions = controller._connectionInventoryRevisions.size();
        counts.scopeBaselines = controller._scopeOrderBaselines.size();
        counts.wildcardScopeOrders = controller._wildcardScopeOrder.size();
        return counts;
    }
};
