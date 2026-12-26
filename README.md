# Framegrabber

Framegrabber is a C++17 acquisition library for Basler frame grabber boards. It owns SDK handles, applet and configuration loading, multi-DMA acquisition, buffer lifetime, and optional CoaXPress camera control.

## Capabilities

- Discover boards and create independently owned `Framegrabber` instances.
- Enumerate the applets the SDK can load on a board and load them by name or path.
- Load and save MCF configuration files.
- Start every configured DMA channel and identify each image by `dmaIndex`.
- Expose applet features and supported camera features through typed APIs.
- Build a widget-free Playground device plugin against the Plugin SDK v1.

## Requirements

- CMake 3.16 or newer and a C++17 compiler.
- A Basler Frame Grabber SDK installation containing the FgLib5, ClSerSis, SisoIoLib, SisoPlatform, and SisoGenicamLib CMake packages.
- `BASLER_FG_SDK_DIR` when the SDK is not installed in a searched default location.
- An installed Plugin SDK when `FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN=ON`. The SDK is source-only; neither the plugin nor the SDK runtime source compiled into it requires a Qt kit. The plugin package links no Qt Widgets, `Playground::UI` (DesignSystem) library or OpenGL.

Operating-system and board support are defined by the installed SDK and driver. Do not infer hardware support from compilation alone.

## Integration

The core library is the default and does not discover or link Qt:

```cmake
add_subdirectory(path/to/Framegrabber/C++ Framegrabber-build)
target_link_libraries(consumer PRIVATE Framegrabber::Framegrabber)
```

The module ships no Qt widget target. Enable `FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN` to build the widget-free device plugin; the host's standard device panel is its only session UI. The plugin declares the Configuration card (Applet and MCF lines with their action buttons) as status; the host draws the panel from those lines and the declared actions alone.

The plugin-side adapter (`FramegrabberGraphicsAdapter`, built only with the plugin) lets the frame grabber write straight into Playground frame buffers (`Fg_AddMem`, blocking acquisition). The frame retains the original DMA component, including its vendor `FG_FORMAT`, exact readable bytes, row layout and capture facts. A documented standard physical layout is recorded separately only when the SDK-reported storage depth and format establish it. An exactly representable typed image shares those bytes without another sample copy, including supported packed 10-, 12- and 14-bit samples written least significant bit first. `FG_BITALIGNMENT` does not change that board packing. A typed presentation that requires fitting has separate samples and provenance pointing to the original component; an original with no supported interpretation is retained without a typed image. The DMA does not write into a buffer again before nobody reads its frame any more. When there is no memory for fixed buffers or the driver does not accept them, the log says why, and the adapter copies the readable DMA span into one host frame allocation with the existing overwrite check. Each accepted DMA frame is delivered separately with the DMA index as its source index; the consumer owns multi-source presentation. A transfer without readable data, a frame storage refusal, or a copy that loses the overwrite check cannot publish a frame. Unusable transfers are reported as failed frames of their DMA source; refused storage is counted as dropped by the SDK and ends a waiting Single with the refusal reason.

Every fit is recorded in a fixed-capacity per-frame anomaly record (`FramegrabberFrameAnomalies.h`, eight entries plus per-reason overflow counts, no allocation per frame) carried by the capture copy gate, counted per DMA in `ChannelStatistics::anomalies`, and logged for the first and every hundredth occurrence of each reason. The fits cover an unreadable or oversized `FG_TRANSFER_LEN` (the declared frame is assumed readable, or only the DMA buffer is read), a short transfer, a partial row or a row below one pixel, padded or narrower rows, an unknown or unusable typed image layout, a source stride below the format's row size, an odd YCbCr 4:2:2 width, and unusable geometry. Where a typed presentation is supported, short rows or missing final samples can be zero-filled and the odd last column can be trimmed in that presentation without changing the retained original bytes. When no valid typed layout can be established, `unknown_format_raw` or `invalid_geometry_raw` records source-only retention, not an invented Mono8 image. The historical `unknown_format_mapped` diagnostic slot remains stable but the canonical adapter no longer emits it by guessing a nearby format. A format with no known bit depth may size the DMA buffers as one byte per pixel for allocation planning alone; this does not establish a reported depth or a standard image encoding.

The Playground device plugin is a separate MODULE built by one `playground_add_device_plugin()` call against the installed Plugin SDK. The plugin source includes only `<Playground/DevicePlugin.h>` and the module's own headers. Package identity (id `framegrabber`, name `Frame Grabber`, version from the project) is declared in that call; the staged vendor runtime (`runtime/bin`, `runtime/lib`, `runtime/dll`) is the curated payload of `Utility/PlaygroundAdapter/Package/RuntimeStaging.cmake`. The same call declares the subtitle and the vendor environment (`BASLER_FG_SDK_DIR=runtime`, `BASLER_FGSDK_LOGGING_CONFIG=runtime/bin/BaslerFgSdkLogging.properties`), which Playground sets before the plugin loads; `bin` and `lib` are passed as separate runtime directories so each becomes a library directory of the package.

### Playground session contract

- **Devices.** Search reports one device per board (stable id from the board
  name and serial, details for serial, firmware, driver and hardware) with
  `frameGrabberKey(serial)` as its exclusive key. Opening a board enumerates
  its applets and loads the active, else the power-up, applet. A board without
  a bootable applet still opens with no sources, so an applet can be loaded;
  Live and Single then report unavailable.
- **Sources.** One source per DMA channel (`dma.<index>`, named `DMA <index>`),
  re-declared whenever an applet or configuration load replaces the setup.
  Single captures one frame per DMA; parameters and commands work during Live
  and Single.
- **Capture ending by itself.** When a DMA worker ends acquisition on its own
  (the driver ends the transfer, acquisition cannot start, camera startup fails
  after start returned, or the hardware goes away), the core reports it through
  `registerCaptureEndedCallback` and the plugin ends the capture with that
  reason: `deviceLost()` when the board is gone, `captureFailed()` otherwise.
  When no camera answers at start, the reason names the DMA port and asks to
  check cable and power; the SDK detail goes to the log. A single unusable DMA
  frame is a failed frame of its source instead; a copy whose buffer was
  overwritten is dropped and counted.
- **Lost camera or board.** A cable pulled during Live only looks like a long
  wait, so while no image arrives the core asks every 2 s whether the hardware
  is still there, reading only: the board status from the driver, and for a CXP
  camera its `DeviceVersion` bootstrap register (for a Camera Link applet the
  `FG_CAMSTATUS` parameter). Three checks in a row without an answer end the
  capture. A camera that answers never ends a wait for a trigger, and a question
  that already failed when the capture started is not asked at all.
- **Declared actions.** `framegrabber.applet-load`, `framegrabber.applet-load-file`,
  `framegrabber.configuration-load`, `framegrabber.configuration-save` and
  `framegrabber.cameras-refresh` change the device and publish the panel icons
  they always had; `framegrabber.state`, `framegrabber.applets` and
  `framegrabber.cameras` only observe. Applet load declares a choice prompt over
  the installed catalog; duplicated applet names fall back to their exact catalog
  paths so every option loads. `framegrabber.applet-load-file` and
  `framegrabber.configuration-load` choose their file with an open-file editor
  that only a person can answer; configuration save uses a save-file editor.
  Configuration load offers only installed applets when the MCF reference is
  outside the catalog (the user is asked to choose one mid-action). Load actions
  report bounded progress and are not cancellable, because `Fg_Init` and
  `Fg_InitConfig` cannot be cancelled. Loading an applet or an MCF re-declares
  sources, parameters, actions and status afterwards.
- **Parameter scopes.** `Applet:<dma>` exposes the applet access names and
  `Camera:<transport>:<dma>` exposes CoaXPress GenICam features, with category
  paths, display text, units, visibility levels, numeric limits and enum
  entries. Camera writability is the access mode observed now, gated by the
  current acquisition state plus the device's `pIsImplemented`, `pIsLocked` and
  `pIsAvailable` gates as declared in its feature XML. The camera feature tree
  is parsed from the XML the SDK returns and re-read when cameras are
  rediscovered. Applet writes go through the parameter's SDK type prototype and
  enumerations are written by entry name; a successful applet write or command
  marks a loaded MCF as modified (unknown when its baseline cannot be confirmed).
- **Panel.** The standard panel shows the Configuration card: the Applet line
  (loaded applet name, else the file name of its path, else "Not loaded") with
  the applet-load buttons, and the MCF line (file name of the loaded
  configuration, "Modified" while applet parameters differ from it, "Unknown"
  when that cannot be confirmed, "Not loaded" without one) with the
  configuration buttons. Camera rediscovery stays in the declared-actions row;
  per-DMA counters remain available from the `framegrabber.state` action.

### Capture metadata

Each accepted DMA image becomes one `GraphicsFrame` whose image carries the
same-transfer capture facts: `FG_IMAGE_NUMBER` as the frame index and id,
`FG_TIMESTAMP_LONG` as the capture time ticks in the device clock at
`FG_TIMESTAMP_LONG_FREQUENCY` Hz (read once per capture), and the adapter's
per-capture sequence as the `framegrabber.captureSequence` frame attribute.
Playground numbers a frame whose number the SDK did not tell. The exposure time
is given only when the camera is known to use the same one for every frame.
`FG_IMAGE_TAG` is the `framegrabber.imageTag` frame attribute. Missing or
failed SDK facts stay absent and valid zero values are retained; trigger and
encoder applet parameters are not per-transfer image facts and are not
published.

A CXP capture also carries the camera's vendor, model and serial number and its
`ExposureTime` in microseconds, read once before the camera starts. The exposure
is given only when the camera times it itself (`ExposureMode` absent or
`Timed`, `ExposureAuto` absent or `Off`), and it is withdrawn for the rest of
the capture after any camera feature write or command.

## Acquisition Contract

```cpp
#include "Framegrabber.h"
#include "FramegrabberSystem.h"

FramegrabberSystem system;
system.updateFramegrabberList();
Framegrabber* board = system.addFramegrabber();

const auto callbackId = board->registerGrabCallback(
    [board](const Framegrabber::Image& image, std::size_t sequence) {
        if (image.isValid()) {
            // Consume or retain image.storage as needed.
        }
    });
```

`FramegrabberSystem::setResourceClaimCallback()` is optional. A standalone consumer that does not need process-wide exclusivity omits it and opens boards without a claim. A consumer that requires an exclusive board claim installs a callback before `addFramegrabber()`; the core calls it with the board serial immediately before `Fg_Init`/`Fg_InitConfig`, holds the returned handle until the public close completes, and refuses the open when the callback returns no handle. The Playground plugin installs no claim callback: the host owns board exclusivity through the device's `frameGrabberKey(serial)`.

Each accepted SDK frame is copied once into a leased pool buffer because DMA memory is owned and reused by the SDK. The pool is coordinated with a mutex; it is not lock-free. Copying an `Image` retains its `shared_ptr` storage and can keep a pool slot occupied, so bound retention in consumers. `OwnedBufferPool::acquire()` never waits: when every pool buffer is retained by a consumer the worker drops that frame before the copy and counts it as `poolExhausted`; the acquisition worker never waits for a consumer.

Acquisition uses `Fg_AcquireEx(..., ACQ_STANDARD, ...)` with `setDMABufferCount()` frame buffers (default 6, minimum 2; smaller values are raised to 2) and waits with `Fg_getLastPicNumberBlockingEx`. In this model the driver never blocks a buffer, so the worker delivers the newest completed frame and handles backpressure as follows:

- Frames that completed while the previous frame was still being processed are counted as `skipped`.
- After each copy the worker reads `NUMBER_OF_GRABBED_IMAGES`. The buffer of frame `n` is reused by frame `n + bufferCount`. If that transfer may have started (`grabbed - n >= bufferCount - 1`), the copy is dropped and counted as `overwritten`, because it can contain data from the later frame.
- A frame whose owned pool buffer is still retained by a consumer is dropped before the copy and counted as `poolExhausted`.
- A custom frame-storage callback that throws or returns empty drops that frame and increments `poolExhausted`; the exception does not terminate the acquisition worker.
- `acquisitionStatistics()` reports `delivered`, `skipped`, `overwritten`, `rejected` (missing image pointer or a transfer with zero bytes), `poolExhausted` and the per-reason fitted `anomalies` for each DMA during and after a run.
- With the buffers of the consumer (`Fg_AddMem`, `ACQ_BLOCK`) frames arrive in order and nothing is overwritten. While every buffer is in use the board drops the images that arrive. Its picture numbers do not show them, so they are counted as `skipped` from the gap in `FG_IMAGE_NUMBER` when the next frame arrives.
- A wait result other than the short wait timeout (for example `FG_TRANSFER_NOT_ACTIVE` after the driver's `FG_TIMEOUT`) ends that DMA worker.

**High-rate startup limitation.** In the Windows imaFlex internal-pattern measurements
reported in [Playground #1222](https://github.com/Minu-Park/Playground/issues/1222)
(about 3,280 images/s, no physical camera), the first blocking image wait
after each acquisition start took about 300 ms. The board was already
receiving images during that wait. About 920 images were counted as skipped
at startup with consumer-provided buffers and about 1,000 with the copying
path; later in a run, 0 to 2 were skipped. The delay also occurred with the
board left open between captures. Delaying the first wait did not remove it.
These measurements do not establish startup loss or first-frame latency
for a free-running or triggered CXP camera.

Stopping follows the SDK order: the CXP camera stream (`Sgc_stopAcquisition`) stops first, then the DMA (`Fg_stopAcquireEx`). After that the buffers are freed (`Fg_FreeMemEx`). A failed stop step is collected per run, logged, and reported once by `stop()` after the cleanup finishes; the Playground plugin throws it from its stop after a Single as well. Buffer memory whose DMA did not stop is kept and released before the next start instead of being freed while the board may still write to it.

The optional log callback of the `FramegrabberSystem` constructor receives every
message of the core (the plugin passes it to the Playground log); without one
the messages are dropped. The core writes nothing to the console.

Callbacks run on acquisition workers. Keep them bounded, do not access GUI objects directly, and stop acquisition and join workers before closing the board or destroying callbacks. `registerCaptureEndedCallback` reports a DMA worker that ends acquisition by itself — the driver ends the transfer, acquisition cannot start on the worker, camera startup fails after `grab()` returned, or the camera or board stops answering while no image arrives — with the DMA index, the reason and whether the board itself is gone; a requested stop and reaching the `grab(frames)` limit are not reported. `GrabbingStatus(false)` is published once per run: a requested stop publishes it on the requesting thread before workers finish and before final statistics are recorded; natural completion publishes it on the last acquisition worker after that run's statistics are recorded. If no channel starts, `grab()` publishes it on the caller thread. A callback may call `stop()` or `requestStop()`, but those calls only request acquisition stop and do not join the worker; `isGrabbing()==false` therefore does not prove that callback execution has finished. Applet/configuration/camera lifecycle changes and a new `grab()` from a callback are refused with an explicit reason. Calling `close()` from a callback only requests acquisition stop and records that the board was not closed; close the board from an owning thread after workers finish. `tryBeginControl()` and `endControl()` return false and set `lastError()` when called from a callback, and a callback cannot release another operation's control gate. A node-update callback may write the same value, but the nested node notification is suppressed. A callback return is not an admission signal: the worker already moved on to the newest frame and never waits for downstream processing.

## Applet and Configuration Contract

All `FramegrabberSystem` instances in a process share one `Fg_InitLibraries(nullptr)` / `Fg_FreeLibraries()` reference. Discovery can run while a session holds an open board.

- **Enumeration.** `refreshAppletCatalog(board)` lists the applets the SDK can load on the board: `Fg_getAppletIterator(FG_AIS_FILESYSTEM, FG_AF_IS_LOADABLE)`, including the `FG_AF_IS_ACTIVE` applet. It runs only while this instance has no open applet; `appletCatalog()` returns the last result. Enumeration ends at the SDK iterator's count, and the plugin offers every catalog entry as an applet option with no count limit of its own: the applet name when the case-insensitive catalog lookup (path, name, file and file stem) resolves that name to this applet alone, else its exact path. An entry without a path offers nothing, because no catalog reference resolves to it. The host's argument-required prompt still lists at most 64 options, so with more applets installed that prompt may not show the later ones, while an explicit applet value is accepted for every catalog entry.
- **Applet loading.** `loadApplet(reference, board)` accepts a file path, a catalog path, or a unique applet name or file name. Use a full path when names are ambiguous or the applet is outside the SDK standard locations (`dll/<board>`, `Hardware Applets/<board>`).
  - Validation failures (unknown board or applet, acquisition running) leave the loaded applet untouched.
  - Otherwise the current applet is released and the board is initialized with `Fg_Init` (`Fg_InitEx` with `FG_INIT_FLAG_DEFAULT`).
  - If initialization fails, the previous applet and configuration are restored.
  - `lastError()` returns the SDK code and description of the failed request.
  - Each successful open increments `connectionGeneration()`.
  - Slave initialization (`FG_INIT_FLAG_SLAVE`) is not supported.
- **Configuration files.** `loadAppletConfiguration("", mcf, board)` reads the applet from the `.mcf` file (`[fglib5] FileName`).
  - If that applet is already loaded, only `Fg_loadConfig` runs.
  - Otherwise the board is initialized with `Fg_InitConfig`. If the SDK cannot locate the MCF applet itself, the locally resolved applet is used with `Fg_Init` + `Fg_loadConfig`.
  - A non-empty applet argument replaces the MCF reference.
  - `saveConfiguration()` writes the `.mcf` with `Fg_saveConfig`; field parameters go to the `.mfs` file with the same stem.
  - Every `Fg_loadConfig` site (same-applet, the `Fg_Init` fallback, and rollback reinstall) confirms only on `FG_OK` plus a clean NULL last-error channel sampled immediately before and after the call, because on SDK 5.11.10.81396 `Fg_loadConfig` can return `FG_OK` while the SDK rejects the file internally (`FG_INVALID_CONFIGFILE` -5000) and applies nothing. If the channel already held a non-zero value before the call and still holds it after `FG_OK`, the result is reported as confirmation unavailable with the pre-existing channel value instead of a split-result fault or a confirmed apply. On that SDK the channel is thread-local and sticky across successful save/get/set calls, and was observed at 0 immediately after a fresh `Fg_Init`. An unconfirmed `Fg_loadConfig` establishes no configuration association, and an unverified rollback reopens the previous applet without assigning its configuration. The different-applet `Fg_InitConfig` path is outside this channel check and relies on its returned handle; when it returns NULL for a locally resolvable MCF, the code falls through to the confirmed `Fg_Init` + `Fg_loadConfig` path (the SDK 5.11.10.81396 raw probe returned NULL with `FG_INVALID_CONFIGFILE`). Full load compatibility remains open until the SDK applies its own saved files.
- **CoaXPress.** Applets tagged `interface=cxp` (except test applets) initialize `Sgc_initBoard`.
  - Discovery scans every physical port reported by the board (four or five CXP ports depending on the model) for 10 s. `refreshCameras()` restarts discovery with `SGC_SP_FLAG_RESET_DISCOVERY_INFOS`.
  - Opening an applet, loading a configuration, refreshing cameras, or connecting a newly discovered camera aligns each connected CXP camera's `Width`/`Height` with the applet's `FG_WIDTH`/`FG_HEIGHT`. Refresh synchronizes every camera that connected, even when another channel failed. A manual connect is refused while acquisition is running, returns only its DMA's geometry synchronization result, and records a failure in `lastError`; a manual disconnect is also refused while acquisition runs. `lastError` is refreshed by these commands. A failed SDK disconnect leaves the cached camera connected and records the SDK error. For camera-control applets, a camera startup failure stops that DMA worker instead of leaving it in the frame wait loop; test and non-CXP applets continue without a camera. Camera startup is serialized with the stop phase, so a stop request cannot be followed by a new camera acquisition start. Missing applet parameters are not applicable, while unreadable geometry, a single missing parameter, write failures and read-back mismatches are failures that retain `lastError`; the previous pair is restored when the rollback read-back verifies it.
  - `ERR_SGC_TOPOLOGY_MISMATCH` is reported through `lastCameraDiscovery()`: the cameras answer, but the applet layout cannot transfer their images.
  - Cameras without an applet operator index (`CAM_PROP_APPLETOPERATORINDEX`) are not bound to a DMA.
- **Control gate.** `tryBeginControl()` / `endControl()` serialize lifecycle commands from every control surface. `endControl()` reports whether it released a gate. Both calls refuse callback/lifecycle re-entry with `lastError()`, and status callbacks report the gate as `ControlStatus`; parameter replacement without a reopen is reported as `ConfigurationStatus`.

## Validation

Validate applet loading, every active DMA channel, payload size and pixel format, timeout handling, camera discovery, feature access, shutdown, and sustained copy/pool pressure on the intended board and camera. A configure or link result is not a hardware acceptance test.

## Installed consumer SDK plugin build

Build the existing plugin project using this repository, an installed Plugin
SDK and the Basler Frame Grabber SDK. No consumer source tree, renderer
or Qt kit is needed for this plugin build. Separate vendor tools may have
their own requirements. The plugin switch enables its owning adapter and vendor SDK
implementation. The package has no theme dependency.

```sh
cmake -S C++ -B build/plugin -DCMAKE_PREFIX_PATH="<PluginSDK>" -DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_BUILD_TYPE=Release -DFRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN=ON -DFRAMEGRABBER_BUILD_TESTS=ON
cmake --build build/plugin --config Release --parallel 4
ctest --test-dir build/plugin -C Release --output-on-failure
cmake --build build/plugin --config Release --target FramegrabberPluginPackageStage
```

Supply the existing vendor SDK options when it is not in the documented default
location. This repository alone, plus the installed Plugin SDK and the vendor SDK, is
enough to configure, build, stage and run the hardware-free tests (`ctest`;
the existing test environment can still set `QT_QPA_PLATFORM=offscreen`);
no Playground checkout is involved. The generated package is `build/plugin/packages/Release/plugins/<id>/current`
on multi-configuration generators and retains the module-owned runtime layout.
It includes the manifest, icon and SDK identity. Staging reconciles only this
generated package. Use a fresh build directory or explicitly update
`PlaygroundPluginSDK_DIR` when selecting another SDK. This Release software
gate does not establish physical-device, Debug or cross-platform acceptance.

The hardware-free tests cover the core contracts, the DMA image fitting and
frame building of the plugin adapter, and the camera feature XML declarations.

Set `CMAKE_BUILD_TYPE=Release` for a single-configuration generator.

The opt-in hardware smoke test requires a supported board and the SDK `FrameGrabberTest` applet. It validates DMA layout, Single and sustained Live acquisition, repeated start/stop and applet reopen, owned-pool exhaustion, callback exception containment, frame-storage failure and stop re-entry, callback control-gate protection, lifecycle refusal during acquisition, recursive node-notification protection, concurrent stop/close, and feature-model reads during applet replacement. SDK initialization or board-enumeration failures fail the test; it skips only when no board or test applet is available.

```sh
cmake -S C++ -B build/hardware -DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_BUILD_TYPE=Release -DFRAMEGRABBER_BUILD_HARDWARE_TESTS=ON
cmake --build build/hardware --config Release --target FramegrabberHardwareSmokeTest
ctest --test-dir build/hardware -C Release -R '^FramegrabberHardwareSmokeTest$' --output-on-failure
```

The test does not establish CXP camera, multi-DMA or sustained-throughput acceptance. MCF save/load runs only on SDK 5.11.9 or later because SDK 5.11.7 crashes inside `Fg_saveConfig` for `FrameGrabberTest` even when called directly. The smoke MCF branch saves an alternate `FG_HEIGHT`, verifiably rewrites the original directly, reloads, and requires the exact saved value back. It separates a load that reported success without applying the saved value (exit 67) from a load that was refused or left unconfirmed (exit 68, logging the board last error) and from a readback failure after a confirmed load (exit 69); a failed restore is exit 70 with the primary outcome logged. On SDK 5.11.10.81396 — whose load path is documented above — the hardware smoke run is expected to reach the unconfirmed-load refusal until the SDK applies its own saved files.

## Declared device and parameter contracts

The plugin implements the Plugin SDK v1 device contract (`<Playground/DevicePlugin.h>`):
search, one device per board, Live and Single capture, parameters and commands
during capture, actions and status lines. The host's standard device panel is
the session UI.

The module declares its own actions. Observe actions complete synchronously:

| Action | Result |
| --- | --- |
| `framegrabber.state` | Board, applet name/path/version, configuration, DMA count, last SDK error (message and code), camera discovery and per-DMA counters as `statistics` rows |
| `framegrabber.applets` | `applets` rows with path, name, file, version, description, DMA and camera counts, active/power-up/loaded flags and camera-control support |
| `framegrabber.cameras` | `cameras` rows (DMA, vendor, model, serial, connected) plus the last CXP discovery |

Device-changing actions run on the device thread and are refused while another
request holds the device; they never stop acquisition implicitly:

| Action | Effect |
| --- | --- |
| `framegrabber.applet-load` | Loads `{applet}` from the installed catalog (`Fg_Init`) |
| `framegrabber.applet-load-file` | Loads `{appletFile}` chosen with the open-file editor; the plugin validates existence and extension before `Fg_Init` |
| `framegrabber.configuration-load` | Applies `{configuration, applet?}`; an MCF whose applet is not installed asks the user to choose an installed one |
| `framegrabber.configuration-save` | Writes `{configuration}` chosen with the save-file editor (`Fg_saveConfig`) |
| `framegrabber.cameras-refresh` | Restarts CXP discovery and re-declares the camera parameters |

Admission rules:

- Every action runs on its own board device; there is no board or connection argument.
- Applet and configuration loads replace the loaded setup and re-declare
  sources, parameters, actions and status.
- Acquisition must be stopped before an applet or configuration load, an MCF
  save or a camera rediscovery; the action is refused as busy otherwise.
- Loads report bounded progress and are not cancellable, because `Fg_Init` and
  `Fg_InitConfig` cannot be cancelled.

Applet parameters use the scope `Applet:<dma>` and their SDK access names (for example `FG_WIDTH`). They have no selectors.

- Values carry their exact types. Enumerations are written by entry name. Limits come from `PROP_ID_MIN`, `PROP_ID_MAX` and `PROP_ID_STEP`.
- Commands are executed from the parameter's declared SDK type, so write-only commands work.
- A successful applet write or command marks a loaded MCF as modified.

CXP camera features remain available through the C++ API and the `Camera:<transport>:<dma>` parameter scope. A CoaXPress applet loaded from a custom file initializes camera control when the SDK reports its tag; when no tag is available the board opens without CXP discovery and the module logs that limitation.
