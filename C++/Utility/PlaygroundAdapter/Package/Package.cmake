# Device-owned Playground plugin identity.
# Allowed commands are quoted `set(PLAYGROUND_PLUGIN_* ...)` assignments.
# Host schema, ABI, and icon names come from DeviceRuntime.h.
# Repeat NAME=value to declare multiple environment paths for one variable.
set(PLAYGROUND_PLUGIN_ID "framegrabber")
set(PLAYGROUND_PLUGIN_VERSION "0.4.0")
# Host-provided frame storage (IFrameStorageClient) first ships in Core 0.7.0.
set(PLAYGROUND_PLUGIN_MINIMUM_CORE_VERSION "0.7.0")
set(PLAYGROUND_PLUGIN_DISPLAY_NAME "Frame Grabber")
# Optional presentation metadata; consumers must export it to manifests/catalogs.
set(PLAYGROUND_PLUGIN_SUBTITLE "Basler Frame Grabber SDK")
set(PLAYGROUND_PLUGIN_DESCRIPTION "Discover Basler frame grabbers, load applets, and acquire images from multiple DMA channels.")
set(PLAYGROUND_PLUGIN_ADD_ACTION_TEXT "Frame Grabber")
set(PLAYGROUND_PLUGIN_SESSION_TYPE "Frame Grabber")
set(PLAYGROUND_PLUGIN_MENU_ORDER 200)
set(PLAYGROUND_PLUGIN_INSTANCING "package")
set(PLAYGROUND_PLUGIN_SESSION_SERVICES "graphicsEngine" "scriptEditor")
set(PLAYGROUND_PLUGIN_MODULE_WINDOWS "FramegrabberPlugin.dll")
set(PLAYGROUND_PLUGIN_MODULE_LINUX "FramegrabberPlugin.so")
set(PLAYGROUND_PLUGIN_MODULE_MACOS "FramegrabberPlugin.so")
set(PLAYGROUND_PLUGIN_LIBRARY_DIRECTORIES
    "runtime/bin"
    "runtime/bin/plugins"
    "runtime/lib")
set(PLAYGROUND_PLUGIN_ENVIRONMENT_PATHS
    "BASLER_FG_SDK_DIR=runtime")
set(PLAYGROUND_PLUGIN_ENVIRONMENT_FILES
    "BASLER_FGSDK_LOGGING_CONFIG=runtime/bin/BaslerFgSdkLogging.properties")
set(PLAYGROUND_PLUGIN_FULL_PANEL_ENTRY "ui/DevicePanel.qml")
