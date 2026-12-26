## Unreleased

- Preserve the original DMA format identity, exact readable bytes and row layout in the canonical SDK frame. Use read-only typed views when the byte layout matches, retain separate derived samples when conversion is needed, and keep unlabelled raw data without inventing an image format.

- Offer every loadable applet instead of stopping at 64. The catalog ends at the SDK applet iterator's count and every entry becomes an option the catalog lookup resolves back to it (its name when that name is unambiguous case-insensitively, else its exact path, so a name another applet also answers to by case, file or stem is never offered), so an applet beyond the 64th loads when its value is given explicitly. The host's argument-required prompt still lists at most 64 options.

- Fill the capture facts of copied and fixed-buffer frames through one shared path, so both carry the same time, camera, image tag and sequence metadata.

- Let the frame grabber write images straight into Playground's frame memory, so an image that needs no conversion is not copied any more. The frames arrive in order, and a buffer is not written again while its frame is in use.

- Give each frame the number of the frame grabber instead of a number counted by Playground.

- End a capture whose hardware went away. A pulled camera cable used to look like a long wait and Live went on silently. While no image arrives the camera and the board are now asked, reading only, whether they are still there: a lost camera fails the capture with a reason and a lost board reports the device as lost. A camera that answers never ends a wait for a trigger.

- Say that no camera answered on the port, and what to check, when a start finds no camera. The SDK detail goes to the log.

- Give each frame the camera's vendor, model, serial number and exposure time, read once before the capture, and read the timestamp frequency once instead of for every frame.

- Send the messages of the core to the Playground log. They were written to the console, where nobody saw them.

- Report a failed hardware stop instead of looking like a normal stop: camera and DMA stop failures are collected per run and reported once by `stop()` after the cleanup, the plugin throws them from its stop (also after a Single that already delivered its frame), and DMA buffer memory that did not stop is kept and released before the next start. Already-stopped and disconnected-camera results stay unreported.

- Rework the Playground plugin on the Plugin SDK v1. Boards are found by search and opened directly; a board without a bootable applet still opens so one can be loaded. Applet and MCF loading, saving and camera discovery are device actions, and the panel shows the loaded applet and configuration state. Live and Single capture work with parameters during capture, and each frame carries its device frame number, timestamp, image tag and sequence. The `boards` and `applets-refresh` actions are gone: boards come from search and applets are listed on open.

- Report explicitly unavailable or unimplemented camera features without reading or displaying a value. A failed access-state check still allows best-effort observation and reports a distinct write error.

- Bound every generation-keyed parameter cache (observations, published descriptors, camera feature XML, per-connection inventory revisions and scope-order baselines) to the live connection generation independently of notification subscriptions: a reconnect, applet or configuration replacement retires the obsolete generation's observations, camera XML and inventory revisions, a disconnect clears the caches, and same-generation descriptor and inventory revisions plus query fences are unchanged.

- Deliver the frame payload and producer sequence through DeviceFrame in the device adapter. Retain an active frame callback until it returns when the consumer is cleared or replaced.

- Share immutable camera feature declarations across parameter requests while the XML is unchanged. Each request still checks the current XML and observes live feature values and access gates.

- Use one MCF tracking state for applet writes. An uncertain baseline stays unknown after later writes until the configuration tracking is reset.

- Validate tool calls without reading the applet catalog for unrelated requests. Published choices and retry prompts still reflect the current catalog.

- Share numeric limit handling across applet and camera features while preserving the bounds reported by each source.

- Confirm every `Fg_loadConfig` apply (same-applet, init fallback, rollback reinstall) by requiring `FG_OK` plus a clean NULL last-error channel sampled immediately before and after the call, so a split result that the SDK records as a fault (SDK 5.11.10 `FG_INVALID_CONFIGFILE`) fails instead of establishing the configuration association, and a non-zero value already present before the call is reported separately as unconfirmed; an unverified rollback reopens the previous applet without assigning its configuration. The hardware smoke MCF branch now asserts a differing saved value with a verified pre-load reset, direct-write restoration, and distinct exit codes for false-success mismatch, unconfirmed load refusal, readback failure and restore failure.

- Stop rejecting DMA frames for validation reasons: a short, partial-row, oversized, padded, unreadable-length, odd-width or unknown-format transfer is fitted into a valid GraphicsEngine image (nearest format by bit depth, otherwise raw bytes as Mono8; zero-filled where bytes are missing; rows copied into a valid stride) and published, with each fit counted in a fixed-capacity per-frame anomaly record, `ChannelStatistics::anomalies` and rate-limited logging. Only a transfer with zero bytes is dropped. A Single now ends at once with the refusal reason when its frame is dropped for ClassRefused, Capacity or ClassNotPrepared instead of waiting for its 30 s deadline.

- Drop a frame refused by the frame context (ClassRefused or Capacity) without latching a refusal so the run continues and the next frame asks again, and report an image extent overflow as a per-frame invalid drop instead of Capacity.

- Migrate managed DMA capture to a synchronous admitted frame transaction with overwrite verification and cancellation before publication.

- Migrate the Playground adapter, stream, controller, and tests to the immutable `GraphicsFrame` handle and `GraphicsFrameBuilder`, borrowing core buffer leases with `GraphicsBorrow::Immutable` without adding copies and routing borrow/publish failures through the existing image-rejection sink.

- Contain frame-storage exceptions on acquisition workers, count the dropped frames, prevent callback/lifecycle re-entry from deadlocking stop or applet replacement, and report control-gate or lifecycle refusals explicitly. Worker identity is tracked independently of `std::thread` objects to avoid racing identification with `join()`, and acquisition-stop status is published once at stop request without confusing a still-starting peer DMA with a completed run.
- Refuse parameter writes that cannot be represented by the SDK type, distinguish missing/unsupported SDK types from invalid values, fail writes closed when camera lock/availability gates cannot be read without blocking valid reads, and preserve snapshot-before-terminal notification ordering.
- Validate complete image rows in `Framegrabber::Image::isValid()`, count every refused DMA layout as rejected, and add an opt-in `FrameGrabberTest` hardware smoke target for DMA, lifecycle, failure and re-entry scenarios.
- Report rejected DMA image layouts through the optional image diagnostic sink, with the failed rule and numeric input layout.

- Ship the package icon from this repository (`C++/Utility/PlaygroundAdapter/Package/icon.png`) instead of the SDK-installed Resources brand asset. Include `DeviceRuntime/Contract/DevicePluginSession.h` from the contract include root; the SDK no longer installs a `PlaygroundWidget` header path or vendor icons.

- Restore arbitrary applet loading through a Host-provided file selection: declare `framegrabber.applet-load-file` with a Host-owned `file-open` input (title and applet name filters) beside the installed-catalog route. The Host shows the native dialog on the GUI thread and passes the chosen absolute path; the plugin opens no dialog and validates that the file exists and ends in `.hap`, `.dll` or `.so`, reporting SDK load failures with their reason. On Windows the existence check uses the native wide path while the path handed to the narrow `Fg_Init` API uses the process code page; a path that cannot be represented is refused with an explicit reason. Configuration load and save use the same encoding rule. A non-catalog applet's SDK tags are queried after load so CoaXPress camera control is initialized when the SDK reports it; otherwise the module logs the limitation. Automation routes are refused by the Host before the worker call, preserving the GUI-only native-library posture.
- Remove the Qt control widget, `Framegrabber::QtWidget` and `FramegrabberPresentation`. The plugin now derives from `QObject` and `IDeviceRuntime`, creates no dock or session widget, and leaves the session UI to the host device panel. The package target links only the runtime contract, the adapter and Qt Core/Concurrent/Xml, with no Qt Widgets, Resources widget/dialog library or OpenGL. Arbitrary applet files are selected by the Host panel and loaded through `framegrabber.applet-load-file`.
- Make the board optional for `framegrabber.applet-load` and `framegrabber.configuration-load`: an omitted board uses the session's connected board, and a session without one refuses with an explicit reason before any device effect. An explicit board keeps the existing validation and board-switch refusal. The typed argument prompts now ask only for the applet or the configuration file, so a caller needs no board-specific rule.
- Build against the widget-free device runtime SDK: the contract target is `Playground::DeviceRuntimeContract`, headers live under `DeviceRuntime/Contract`, and the interface is `IDeviceRuntime`. The temporary widget library and its Qt Widgets/Resources dependencies are removed.
- Adapt to the new device runtime ABI: `discoverDevices(QString*)` and `createSession(QString*)` no longer exchange a `QVariantMap`. Discovered boards are retained in a plugin-owned member guarded by a mutex and reused at session creation; drop the `createDockWidgets`/`DevicePluginDock` override and the SDK widget include path.
- Declare a hierarchical Playground session: one exclusive board connection owns its DMA-channel sources, `device.targets` lists the cached boards and `device.connect` loads the board's active, else power-up, applet as the opening action. Board discovery stays a session-creation step and Live stays on `source.start`/`source.stop`.
- Publish semantic action presentation and prompt kinds for the module actions. Applet load offers the installed catalog through an enum prompt (duplicated names fall back to their exact paths) and a missing or non-catalog applet returns the typed `argument_required` prompt without effects; configuration load offers a file-open prompt plus only installed applets, and configuration save offers a file-save prompt. Arbitrary native-library paths remain a GUI choice. Load actions report bounded progress and answer cancellation with an explicit unsupported reason because the SDK cannot cancel `Fg_Init`/`Fg_InitConfig`.
- Expose the `Camera:<transport>:<dma>` parameter scope beside `Applet:<dma>`, with category paths, visibility, representation, units, limits and enum entries. Camera writability combines the referenced access mode, dynamic `pIsLocked`/`pIsAvailable` gates and the current acquisition state, and is re-observed after transitions. Deltas are measured against the last published inventory, so a read or inventory never consumes a write delta. Parameter change subscriptions deliver a snapshot, revision-stamped deltas and a bounded-queue resync snapshot, and release waits for in-flight delivery.
- Add hardware-free controller tests and the opt-in Playground parameter loopback test.
- Drop favourites saved by the retired widget; the Host panel uses its package-level default `Plugins/framegrabber/Favorites` (owner decision https://github.com/Minu-Park/Playground/issues/440#issuecomment-6941202857).

## v0.4.0 (2026-11-14)

- Require Playground 0.7.0 or later; this package uses the frame storage interface introduced in that release.

- Deliver live frames directly into Playground's shared frame storage, so the frame grabber no longer keeps a separate buffer pool and large frames reach scripts and viewers with one less copy. Standalone consumers keep using the grabber's own storage.

## v0.3.0 (2026-11-13)

- Require Playground 0.6.6 or later; this package uses the device plugin interface introduced in that release.

- Claim the host-owned `siso-board:<serial>` resource immediately before `Fg_Init`/`Fg_InitConfig` and hold it until the public close completes. Release the claim when an open or previous-applet restore fails without an adopted handle, so a failed open cannot block another plugin. A board already owned by another Playground plugin is rejected with that plugin's package id and display name instead of attempting a competing native open. The core claim callback remains optional for standalone consumers; the Playground plugin rejects a missing host service. Requires the ABI 7.0 host resource-claim contract.

- Ignore wheel input on unfocused numeric editors so scrolling a feature tree does
  not write device parameters. Clamp floating-point multi-step input to the last
  complete step within the SDK range; use the same tolerance for arrow/key availability.

- Use numeric spin editors for applet and camera integer/float features, with SDK
  bounds and increments, exact 64-bit integers, floating-point round trips and
  rejected-write restoration. Keep commands as Execute buttons and stop treating
  unknown feature types as strings. Add hardware-independent editor regressions.

- Use one tested wait-result classification for DMA loop actions and failure accounting, including idle polls and shutdown.

- Keep one warning per adapter failure at the DMA callback boundary and directly test producer counters, idle-poll exclusion and per-DMA aggregation.

- Add per-run producer diagnostics and Live-only FPS/failure bubbles. Exclude idle polls and DMA policy drops; expose the same counters through the source diagnostics query.

- Remove host-coupled acquisition pacing: the DMA worker no longer waits for a consumer `ready()` credit. The owned buffer pool is non-blocking and a frame whose pool buffer is still retained is dropped before the copy and counted as `poolExhausted`; the ACQ_STANDARD newest-frame and overwrite checks are unchanged. The default DMA buffer count is 6, which raises the per-channel DMA plus owned-pool memory at 127 MP to about 1.53 GB (two 127 MB rings of six buffers).

- Scan every CXP port reported by the board instead of a fixed four-port mask, so Penta boards discover cameras on port 4. After an applet open, configuration load, camera refresh, or newly connected camera, align each connected CXP camera's `Width`/`Height` with the applet's `FG_WIDTH`/`FG_HEIGHT`. Refresh synchronizes every connected camera even on partial discovery. Manual connect and disconnect are refused while acquisition runs, connect returns only its DMA geometry synchronization result, and camera startup is serialized with stop so no camera starts after a stop request. The connect/disconnect commands refresh `lastError` on success. A failed SDK disconnect leaves the cached camera connected and records the error, and a camera-control startup failure stops its DMA worker instead of spinning the frame wait loop; test and non-CXP applets continue without a camera. Missing applet parameters are not applicable; unreadable geometry, write failures and read-back mismatches retain `lastError` and restore the previous pair when the rollback read-back verifies it.

- Report the frame grabber connection, release it and acquire one frame per DMA through Playground's standard device connection tools. Loading an applet still makes the connection, so the standard target and connect tools are shown as unavailable with that reason. The board, applet, configuration and camera tools are renamed from `device.*` to `framegrabber.*`, and the detailed board/applet/counter state moves to `framegrabber.state`. Builds against Plugin SDK 0.2 and requires a Playground release with the standard device connection interface.
- Declare what kind of data each automation tool returns, so Playground can limit what connected assistants receive. Requires a Playground release with the updated automation interface; earlier releases do not list this package's automation tools.
- Take the binary display name from the package definition (`Frame Grabber`).

## v0.2.1 (2026-10-20)

- Match applet open/save controls to the shared neutral icons.

- Use the shared neutral network-card artwork for the package icon.

- Use the shared refresh, single-grab, and live glyphs on the device toolbar.

- Publish the independently built device package with installed SDK validation.

## v0.2.2 (2026-10-29)

- Stop the missing-applet flow when shutdown begins while its picker is open.

- Show the next Live grab command with cameras/stop artwork in all pointer and focus states, and keep its tooltip and accessible name synchronized with acquisition state.

- Raise the DMA buffer count to at least 2; with one buffer every copied frame was discarded as overwritten, so Live delivered nothing and Single timed out.
- Report the SDK result of rejected applet commands instead of `FG_OK`; `executeAppletCommandById()` returns it through an optional output and reports `FG_INVALID_PARAMETER` for unavailable or non-integral command types.
- Route missing-applet selection through the consumer `FileDialogPresenter` used by Load and Save, and remove the separate missing-applet resolver. Without a presenter the widget uses Qt's non-native file dialog.

- Declare semantic layout, device-panel and action-density scopes through Qt properties; preserve independent plain-Qt builds without a theme dependency.

- Share the SDK-independent Qt control composition between the runtime widget and isolated presentation consumers.

- Enumerate loadable applets with the documented SDK iterator (`FG_AIS_FILESYSTEM`, `FG_AF_IS_LOADABLE`). The Setup tab can select, refresh, load and release them, and the session starts with the board's active applet.
- Load applets by unique name or path. Validation failures leave the loaded applet untouched, and SDK error codes and descriptions are reported.
- Initialize from MCF files with `Fg_InitConfig`. When the MCF applet is already loaded, use `Fg_loadConfig`.
- Share one process-wide `Fg_InitLibraries` reference, so discovery no longer releases the SDK under an open session.
- Restart CXP discovery on refresh (`SGC_SP_FLAG_RESET_DISCOVERY_INFOS`), scan all four ports, report applet/camera topology mismatches, and skip cameras without an applet operator index. A missing camera no longer fails configuration loading.
- Stop the CXP camera before the DMA. End a DMA worker when the driver ends its acquisition, instead of retrying. Count skipped, overwritten and rejected frames, and drop copies whose `ACQ_STANDARD` buffer may have been reused during the copy.
- Read `FG_NR_OF_DMAS` per applet process, read string parameters without a fixed buffer, and execute write-only applet commands.
- Declare `device.*` lifecycle tools and `IDeviceParameterControl` applet parameters (`Applet:<dma>`). They share the widget's control gate.
- Let consumers supply themed file dialogs to the control widget.
- Require Core 0.6.0, the first Core that provides the tool and parameter interfaces.

## v0.2.0 (2026-10-08)

- Declare package version 0.2.0, matching the existing project version and release.
- Stage the installed Frame Grabber SDK `bin` directory, and bundle applet directories only for iF and iW CXP boards.
- Package the current GenICam 3.5 runtime without requiring retired GenICam 3.1 serial-protocol DLLs.
- Document explicit Release-only installed SDK configuration.
- Build the standalone device plugin against an installed consumer SDK and stage its module-owned runtime package.

- Report acquisition lifecycle to consumers and retain opt-in stopped-device feature snapshots at the current selector state; expose parameter requests and operation outcomes through diagnostics without changing capture policy.

- Declare the Frame Grabber display name, SDK subtitle, and multi-DMA acquisition summary in package metadata.

- Register stable `dma.N` presentation sources and publish one single-image GraphicsFrame per DMA channel so GraphicsEngine owns automatic single-view/Tabs/Grid presentation without cross-DMA frame assembly.

- Publish DMA images through the identified GraphicsFrame resource collection contract.

- Limit the control statusbar to Idle, Connected, and Live; route operation messages to application logs.

- Publish the frame-grabber controls through the generic host-managed plugin dock contract.

- Link `FramegrabberPlugin` only through `Framegrabber::QtWidget` and `Framegrabber::PlaygroundAdapter` so the core static library is not passed twice to the linker.

- Require ABI / Qt IID 5.0 and recompilation; older packages are rejected. Publish source descriptors through the neutral controller contract.

- Link `Playground::DeviceRuntimeContract` for the `IDeviceRuntime` MODULE.
- Own package identity in `Utility/PlaygroundAdapter/Package/Package.cmake`; the host emits `plugin.json` from `DeviceRuntime.h`.
- Keep the session source controller in `Utility/PlaygroundAdapter/Source` as `FramegrabberSourceController`.
- Declare the Playground plugin runtime payload from this module; the host copies it into the package.
- Move the GraphicsFrame stream/adapter into `Utility/PlaygroundAdapter` as `Framegrabber::PlaygroundAdapter`, and rename the stream/converter to the GraphicsFrame contract.
- Publish GraphicsFrame through `FramegrabberGraphicsFrameStream`; the converter header stays in the adapter translation unit.

- Drain in-flight GraphicsFrame adapter callbacks before stream destruction and cover the shared callback gate contract.
- Move DMA callback registration, ownership return, and GraphicsFrame conversion into the module adapter stream; the parent receives only owned GraphicsFrame values.
- Keep the GraphicsFrame adapter target independent of Qt GUI.
- Keep frame-grabber output on the canonical `GraphicsFrame` host boundary.
- Split the opt-in Qt control panel into `Framegrabber::QtWidget`, leaving the default `Framegrabber::Framegrabber` target free of Qt dependencies.
- Updated the optional scene adapter to consume a neutral scene-contract target without inheriting the visualization runtime; image conversion output is unchanged.
- Replace the corrupted host-layout README with a standalone acquisition contract and correct the buffer pool description.
