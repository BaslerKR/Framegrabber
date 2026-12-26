cmake_minimum_required(VERSION 3.16)
project(Framegrabber VERSION 0.4.0 LANGUAGES C CXX)

option(FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN
    "Build the Framegrabber Playground device plugin MODULE."
    OFF
)
option(FRAMEGRABBER_BUILD_TESTS "Build focused Framegrabber adapter tests." OFF)
option(FRAMEGRABBER_BUILD_HARDWARE_TESTS
    "Build the opt-in FrameGrabberTest hardware smoke test."
    OFF)

# The plugin builds against an installed Plugin SDK only; this repository
# needs no Playground checkout, as top-level project or as a subproject.
if(FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN)
    if(NOT COMMAND playground_add_device_plugin)
        find_package(PlaygroundPluginSDK CONFIG REQUIRED)
    endif()
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT BASLER_FG_SDK_DIR AND DEFINED ENV{BASLER_FG_SDK_DIR})
    set(BASLER_FG_SDK_DIR "$ENV{BASLER_FG_SDK_DIR}")
endif()

find_path(BASLER_FG_SDK_DIR
    NAMES cmake/modules/FindFgLib5.cmake
    HINTS
        "${BASLER_FG_SDK_DIR}"
        "/opt/Basler/FramegrabberSDK"
        "C:/Program Files/Basler/FramegrabberSDK"
)

if(NOT BASLER_FG_SDK_DIR)
    message(FATAL_ERROR
        "[Framegrabber] Basler Frame Grabber SDK not found. "
        "Set BASLER_FG_SDK_DIR to the SDK installation root."
    )
endif()

file(TO_CMAKE_PATH "${BASLER_FG_SDK_DIR}" BASLER_FG_SDK_DIR)
set(ENV{BASLER_FG_SDK_DIR} "${BASLER_FG_SDK_DIR}")
list(PREPEND CMAKE_MODULE_PATH "${BASLER_FG_SDK_DIR}/cmake/modules")
set(SISOPLATFORM_DIR "${BASLER_FG_SDK_DIR}/include")

find_package(FgLib5 REQUIRED)
find_package(ClSerSis REQUIRED)
find_package(SisoIoLib REQUIRED)
find_package(SisoPlatform REQUIRED)
find_package(SisoGenicamLib REQUIRED)

add_library(Framegrabber STATIC
    Framegrabber.h
    Framegrabber.cpp
    FramegrabberAppletCatalog.h
    FramegrabberCameraGeometry.h
    FramegrabberConnectionWatch.h
    FramegrabberStopSequence.h
    FramegrabberCaptureTransaction.h
    FramegrabberOwnedBufferPool.h
    FramegrabberSystem.h
    FramegrabberSystem.cpp
)
add_library(Framegrabber::Framegrabber ALIAS Framegrabber)
set_target_properties(Framegrabber PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(Framegrabber
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${FgLib5_INCLUDE_DIR}"
        "${ClSerSis_INCLUDE_DIR}"
        "${SisoIoLib_INCLUDE_DIR}"
        "${SisoPlatform_INCLUDE_DIR}"
        "${SisoGenicamLib_INCLUDE_DIR}"
        "${GENICAM_INCLUDE_DIR}"
)

target_link_libraries(Framegrabber
    PUBLIC
        ${FgLib5_LIBRARIES}
        ${ClSerSis_LIBRARIES}
        ${SisoIoLib_LIBRARIES}
        ${SisoGenicamLib_LIBRARIES}
)

if(FRAMEGRABBER_BUILD_TESTS)
    enable_testing()
    add_executable(framegrabber_producer_runtime_counters_test Tests/ProducerRuntimeCountersTest.cpp)
    target_link_libraries(framegrabber_producer_runtime_counters_test PRIVATE Framegrabber::Framegrabber)
    add_test(NAME framegrabber_producer_runtime_counters_test COMMAND framegrabber_producer_runtime_counters_test)
    add_executable(framegrabber_camera_geometry_sync_test
        Tests/CameraGeometrySyncTest.cpp
    )
    target_include_directories(framegrabber_camera_geometry_sync_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    add_test(
        NAME framegrabber_camera_geometry_sync_test
        COMMAND framegrabber_camera_geometry_sync_test
    )
    add_executable(framegrabber_stop_sequence_test
        Tests/StopSequenceTest.cpp
    )
    target_include_directories(framegrabber_stop_sequence_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    add_test(
        NAME framegrabber_stop_sequence_test
        COMMAND framegrabber_stop_sequence_test
    )
    add_executable(framegrabber_connection_watch_test Tests/ConnectionWatchTest.cpp)
    target_include_directories(framegrabber_connection_watch_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME framegrabber_connection_watch_test COMMAND framegrabber_connection_watch_test)
    add_executable(framegrabber_owned_buffer_pool_test
        Tests/OwnedBufferPoolTest.cpp
    )
    target_include_directories(framegrabber_owned_buffer_pool_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    add_test(
        NAME framegrabber_owned_buffer_pool_test
        COMMAND framegrabber_owned_buffer_pool_test
    )
    add_executable(framegrabber_resource_claim_test
        Tests/ResourceClaimTest.cpp
    )
    target_link_libraries(framegrabber_resource_claim_test PRIVATE
        Framegrabber::Framegrabber
    )
    add_test(
        NAME framegrabber_resource_claim_test
        COMMAND framegrabber_resource_claim_test
    )
    add_executable(framegrabber_callback_reentry_test Tests/CallbackReentryTest.cpp)
    target_link_libraries(framegrabber_callback_reentry_test PRIVATE Framegrabber::Framegrabber)
    add_test(NAME framegrabber_callback_reentry_test COMMAND framegrabber_callback_reentry_test)
    add_executable(framegrabber_image_layout_test Tests/ImageLayoutTest.cpp)
    target_include_directories(framegrabber_image_layout_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME framegrabber_image_layout_test COMMAND framegrabber_image_layout_test)
    add_executable(framegrabber_config_load_test Tests/ConfigLoadConfirmationTest.cpp)
    target_include_directories(framegrabber_config_load_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME framegrabber_config_load_test COMMAND framegrabber_config_load_test)
endif()

if(SISOPLATFORM_DEFINITIONS)
    target_compile_definitions(Framegrabber PRIVATE ${SISOPLATFORM_DEFINITIONS})
endif()

if(FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN)
    if(NOT TARGET GraphicsEngine::Contracts)
        message(FATAL_ERROR
            "[Framegrabber] FRAMEGRABBER_BUILD_PLAYGROUND_PLUGIN=ON requires "
            "GraphicsEngine::Contracts from the installed Plugin SDK."
        )
    endif()

    # The part of the plugin that needs the GraphicsEngine SDK: fitting DMA
    # frames into GraphicsFrames and reading camera feature declarations.
    add_library(FramegrabberGraphicsAdapter STATIC
        Utility/PlaygroundAdapter/FramegrabberGraphicsFrameAdapter.h
        Utility/PlaygroundAdapter/FramegrabberGraphicsFrameAdapter.cpp
        Utility/PlaygroundAdapter/Plugin/FramegrabberAppletOptions.h
        Utility/PlaygroundAdapter/Plugin/FramegrabberCameraXml.h
        Utility/PlaygroundAdapter/Plugin/FramegrabberCameraXml.cpp
    )
    set_target_properties(FramegrabberGraphicsAdapter PROPERTIES
        POSITION_INDEPENDENT_CODE ON)
    target_compile_features(FramegrabberGraphicsAdapter PUBLIC cxx_std_17)
    target_compile_definitions(FramegrabberGraphicsAdapter PUBLIC
        $<$<PLATFORM_ID:Windows>:NOMINMAX>)
    target_include_directories(FramegrabberGraphicsAdapter
        PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter"
            "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Plugin"
    )
    target_link_libraries(FramegrabberGraphicsAdapter
        PUBLIC
            Framegrabber::Framegrabber
            GraphicsEngine::Contracts
    )

    include("${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Package/RuntimeStaging.cmake")
    framegrabber_stage_plugin_runtime(FRAMEGRABBER_PLUGIN_RUNTIME_FILES)

    playground_add_device_plugin(FramegrabberPlugin
        ID framegrabber
        NAME "Frame Grabber"
        SUBTITLE "Basler Frame Grabber SDK"
        VERSION ${PROJECT_VERSION}
        DESCRIPTION "Discover Basler frame grabbers, load applets, and acquire images from multiple DMA channels."
        SOURCES Utility/PlaygroundAdapter/Plugin/FramegrabberPlugin.cpp
        LIBRARIES FramegrabberGraphicsAdapter Framegrabber::Framegrabber
        RUNTIME_FILES ${FRAMEGRABBER_PLUGIN_RUNTIME_FILES}
        ENVIRONMENT
            BASLER_FG_SDK_DIR=runtime
            BASLER_FGSDK_LOGGING_CONFIG=runtime/bin/BaslerFgSdkLogging.properties
        ICON "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Package/icon.png"
    )
    # tools/plugins/workspace.py stages packages through this target name.
    add_custom_target(FramegrabberPluginPackageStage DEPENDS FramegrabberPluginPackage)
    message(STATUS "[Framegrabber] FramegrabberPlugin enabled.")

    if(FRAMEGRABBER_BUILD_TESTS)
        enable_testing()
        add_executable(framegrabber_graphics_image_adapter_test
            Utility/PlaygroundAdapter/Tests/GraphicsFrameAdapterTest.cpp
        )
        target_link_libraries(framegrabber_graphics_image_adapter_test
            PRIVATE
                FramegrabberGraphicsAdapter
        )
        add_test(
            NAME framegrabber_graphics_image_adapter_test
            COMMAND framegrabber_graphics_image_adapter_test
        )
        add_executable(framegrabber_applet_options_test
            Utility/PlaygroundAdapter/Tests/AppletOptionsTest.cpp
        )
        target_link_libraries(framegrabber_applet_options_test
            PRIVATE
                FramegrabberGraphicsAdapter
        )
        add_test(
            NAME framegrabber_applet_options_test
            COMMAND framegrabber_applet_options_test
        )
        add_executable(framegrabber_camera_xml_test
            Utility/PlaygroundAdapter/Tests/CameraXmlTest.cpp
        )
        target_link_libraries(framegrabber_camera_xml_test
            PRIVATE
                FramegrabberGraphicsAdapter
        )
        add_test(
            NAME framegrabber_camera_xml_test
            COMMAND framegrabber_camera_xml_test
        )
    endif()
endif()

if(FRAMEGRABBER_BUILD_HARDWARE_TESTS)
    enable_testing()
    add_executable(FramegrabberHardwareSmokeTest Tests/HardwareSmokeTest.cpp)
    target_link_libraries(FramegrabberHardwareSmokeTest PRIVATE Framegrabber::Framegrabber)
    add_test(NAME FramegrabberHardwareSmokeTest COMMAND FramegrabberHardwareSmokeTest)
    set_tests_properties(FramegrabberHardwareSmokeTest PROPERTIES
        LABELS "hardware;framegrabber"
        SKIP_RETURN_CODE 77
        TIMEOUT 180)
    add_executable(FramegrabberFixedBufferHardwareTest Tests/FixedBufferHardwareTest.cpp)
    target_link_libraries(FramegrabberFixedBufferHardwareTest PRIVATE Framegrabber::Framegrabber)
    add_test(NAME FramegrabberFixedBufferHardwareTest COMMAND FramegrabberFixedBufferHardwareTest)
    set_tests_properties(FramegrabberFixedBufferHardwareTest PROPERTIES
        LABELS "hardware;framegrabber"
        SKIP_RETURN_CODE 77
        TIMEOUT 120)
endif()

message(STATUS "[Framegrabber] Basler Frame Grabber SDK root: ${BASLER_FG_SDK_DIR}")

# Tests run standalone (ctest, offscreen, no hardware): the vendor runtime
# that core-linked tests import is found through BASLER_FG_SDK_DIR, not an
# ambient PATH.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
    foreach(framegrabber_test IN ITEMS
            framegrabber_producer_runtime_counters_test
            framegrabber_camera_geometry_sync_test
            framegrabber_owned_buffer_pool_test
            framegrabber_resource_claim_test
            framegrabber_callback_reentry_test
            framegrabber_image_layout_test
            framegrabber_config_load_test
            framegrabber_connection_watch_test
            framegrabber_graphics_image_adapter_test
            framegrabber_applet_options_test
            framegrabber_camera_xml_test
            FramegrabberHardwareSmokeTest
            FramegrabberFixedBufferHardwareTest)
        if(TEST ${framegrabber_test})
            set(framegrabber_test_env "QT_QPA_PLATFORM=set:offscreen")
            if(WIN32 AND BASLER_FG_SDK_DIR)
                string(APPEND framegrabber_test_env
                    ";PATH=path_list_prepend:${BASLER_FG_SDK_DIR}/bin"
                    ";BASLER_FG_SDK_DIR=set:${BASLER_FG_SDK_DIR}")
            endif()
            set_tests_properties(${framegrabber_test} PROPERTIES
                ENVIRONMENT_MODIFICATION "${framegrabber_test_env}")
        endif()
    endforeach()
endif()

# Keep contract assertions active in Release validation.
foreach(module_test IN ITEMS framegrabber_graphics_image_adapter_test framegrabber_applet_options_test framegrabber_camera_xml_test)
    if(TARGET ${module_test})
        target_compile_options(${module_test} PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/UNDEBUG>
            $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-UNDEBUG>)
    endif()
endforeach()
