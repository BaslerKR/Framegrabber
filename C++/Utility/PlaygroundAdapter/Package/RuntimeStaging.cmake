# Stages the curated Basler Frame Grabber SDK runtime below fg-runtime/ in
# the build directory at configure time, so playground_add_device_plugin()
# can ship its subdirectories as RUNTIME_FILES (runtime/bin, runtime/lib,
# runtime/dll and runtime/genicam in the staged package).

function(framegrabber_stage_plugin_runtime output_variable)
    set(${output_variable} "" PARENT_SCOPE)
    if(NOT WIN32)
        return()
    endif()

    set(logging_config
        "${CMAKE_CURRENT_SOURCE_DIR}/Utility/PlaygroundAdapter/Package/BaslerFgSdkLogging.properties")
    if(NOT EXISTS "${logging_config}")
        message(FATAL_ERROR
            "[Framegrabber] SDK logging configuration is missing at '${logging_config}'.")
    endif()

    set(PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR
        "${BASLER_FG_SDK_DIR}/bin" CACHE PATH
        "Directory containing the Basler Frame Grabber SDK runtime binaries.")
    if(NOT IS_DIRECTORY "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}")
        message(FATAL_ERROR
            "[Framegrabber] Required SDK runtime directory not found at "
            "'${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}'. "
            "Set PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR or BASLER_FG_SDK_DIR.")
    endif()

    foreach(framegrabber_required_runtime_name
            fglib5.dll
            siso-core.dll
            siso_auxport.dll
            siso_genicam.dll
            siso_hal.dll
            siso_hw.dll
            siso_log.dll
            SiSoCsRt.dll
            siso-lib-environment.dll
            common-logging-dispatcher.dll
            ProducerCXP.cti)
        set(framegrabber_required_runtime
            "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/${framegrabber_required_runtime_name}")
        if(NOT EXISTS "${framegrabber_required_runtime}")
            message(FATAL_ERROR
                "[Framegrabber] Required capture runtime is missing: "
                "${framegrabber_required_runtime}")
        endif()
    endforeach()
    if(NOT EXISTS "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/common-logging-log4cpp.dll" AND
       NOT EXISTS "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/common-logging-log4cxx.dll")
        message(FATAL_ERROR
            "[Framegrabber] Required logging backend is missing under "
            "'${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}'. "
            "Expected common-logging-log4cpp.dll or common-logging-log4cxx.dll.")
    endif()
    foreach(framegrabber_plugin_name
            siso-plugin-environment-physical-boards.dll
            siso-plugin-environment-physical-dll.dll
            siso-plugin-environment-physical-hap.dll)
        set(framegrabber_plugin
            "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/plugins/${framegrabber_plugin_name}")
        if(NOT EXISTS "${framegrabber_plugin}")
            message(FATAL_ERROR
                "[Framegrabber] Required board plugin is missing: ${framegrabber_plugin}")
        endif()
    endforeach()

    # Names loaded after process start stay in this directory, so the installed bin is copied
    # whole instead of enumerated. Qt is Core-owned: a private Qt in the package can shadow the
    # worker's Qt and break the plugin's ABI, so exclude the SDK's Qt runtime and qt4/OpenGL
    # payloads. microDiagnostics is a standalone Qt Widgets GUI tool and siso_gpudirect is a
    # standalone GPUDirect helper that imports the system opengl32.dll; neither is part of the
    # curated capture runtime, and no staged capture payload imports or names siso_gpudirect.dll.
    set(payload_dir "${CMAKE_CURRENT_BINARY_DIR}/fg-runtime")
    file(REMOVE_RECURSE "${payload_dir}")
    file(MAKE_DIRECTORY "${payload_dir}/lib" "${payload_dir}/dll")
    file(INSTALL "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/"
        DESTINATION "${payload_dir}/bin"
        USE_SOURCE_PERMISSIONS
        PATTERN "Qt5*" EXCLUDE
        PATTERN "Qt6*" EXCLUDE
        PATTERN "qt.conf" EXCLUDE
        PATTERN "icu*" EXCLUDE
        PATTERN "qt5" EXCLUDE
        PATTERN "qt6" EXCLUDE
        PATTERN "platforms" EXCLUDE
        PATTERN "imageformats" EXCLUDE
        PATTERN "styles" EXCLUDE
        PATTERN "iconengines" EXCLUDE
        PATTERN "tls" EXCLUDE
        PATTERN "networkinformation" EXCLUDE
        PATTERN "generic" EXCLUDE
        PATTERN "sqldrivers" EXCLUDE
        PATTERN "qt*" EXCLUDE
        REGEX "(qt4|opengl32sw|siso_gpudirect|[Mm]icro[Dd]iagnostics)" EXCLUDE)
    file(COPY "${logging_config}" DESTINATION "${payload_dir}/bin")

    get_filename_component(framegrabber_sdk_root
        "${PLAYGROUND_LOCAL_FRAMEGRABBER_RUNTIME_DIR}/.." ABSOLUTE)

    file(GLOB framegrabber_sdk_board_entries
        LIST_DIRECTORIES true
        RELATIVE "${framegrabber_sdk_root}/dll"
        "${framegrabber_sdk_root}/dll/*"
    )
    set(framegrabber_cxp_models)
    foreach(framegrabber_board_entry IN LISTS framegrabber_sdk_board_entries)
        set(framegrabber_board_dir
            "${framegrabber_sdk_root}/dll/${framegrabber_board_entry}")
        if(IS_DIRECTORY "${framegrabber_board_dir}" AND
           framegrabber_board_entry MATCHES "^(iF-CXP.*|iW-CXP.*)$")
            list(APPEND framegrabber_cxp_models "${framegrabber_board_entry}")
        endif()
    endforeach()
    if(NOT framegrabber_cxp_models)
        message(FATAL_ERROR
            "[Framegrabber] No iF/iW CXP applet directories were found under "
            "'${framegrabber_sdk_root}/dll'.")
    endif()
    list(SORT framegrabber_cxp_models)
    message(STATUS
        "[Framegrabber] Bundling iF/iW CXP applets for: ${framegrabber_cxp_models}")
    foreach(framegrabber_model IN LISTS framegrabber_cxp_models)
        file(COPY "${framegrabber_sdk_root}/dll/${framegrabber_model}"
            DESTINATION "${payload_dir}/dll")
    endforeach()
    foreach(framegrabber_hardware_runtime_name siso_hw_me5.dll siso_hw_me6.dll)
        set(framegrabber_hardware_runtime
            "${framegrabber_sdk_root}/lib/${framegrabber_hardware_runtime_name}")
        if(NOT EXISTS "${framegrabber_hardware_runtime}")
            message(FATAL_ERROR
                "[Framegrabber] Required hardware runtime is missing at "
                "'${framegrabber_hardware_runtime}'.")
        endif()
        file(COPY "${framegrabber_hardware_runtime}" DESTINATION "${payload_dir}/lib")
    endforeach()

    set(framegrabber_runtime_files
        "${payload_dir}/bin" "${payload_dir}/lib" "${payload_dir}/dll")
    if(IS_DIRECTORY "${framegrabber_sdk_root}/genicam")
        file(COPY "${framegrabber_sdk_root}/genicam" DESTINATION "${payload_dir}")
        list(APPEND framegrabber_runtime_files "${payload_dir}/genicam")
    endif()
    set(${output_variable} "${framegrabber_runtime_files}" PARENT_SCOPE)
endfunction()
