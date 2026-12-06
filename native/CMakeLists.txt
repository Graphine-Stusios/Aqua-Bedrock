cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(AquaBedrockNative LANGUAGES CXX)
endif()

    include(CTest)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# One static C/C++ runtime for every native target. The in-game DLL is loaded into Minecraft's
# process, so it must not depend on a Visual C++ runtime being resolvable there, and all linked
# static libraries must agree with it (mixing /MD and /MT is a link error).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(aqua_runtime INTERFACE)
target_include_directories(aqua_runtime INTERFACE AquaCore/include)
target_compile_features(aqua_runtime INTERFACE cxx_std_23)

add_library(aqua_telemetry_core INTERFACE)
target_include_directories(aqua_telemetry_core INTERFACE Telemetry/include)
target_link_libraries(aqua_telemetry_core INTERFACE aqua_runtime)

add_library(aqua_game INTERFACE)
target_include_directories(aqua_game INTERFACE Game/include)
target_link_libraries(aqua_game INTERFACE aqua_runtime)

add_library(aqua_renderer INTERFACE)
target_include_directories(aqua_renderer INTERFACE Renderer/include)
target_link_libraries(aqua_renderer INTERFACE aqua_runtime)

add_library(aqua_input INTERFACE)
target_include_directories(aqua_input INTERFACE Input/include)
target_link_libraries(aqua_input INTERFACE aqua_runtime)

add_library(aqua_modules INTERFACE)
target_include_directories(aqua_modules INTERFACE Modules/include)
target_link_libraries(aqua_modules INTERFACE aqua_runtime aqua_game)

add_library(aqua_hud_modules STATIC Modules/src/hud_module_registry.cpp)
target_include_directories(aqua_hud_modules PUBLIC Modules/include)
target_link_libraries(aqua_hud_modules PUBLIC aqua_modules)

add_library(aqua_windows_platform INTERFACE)
target_include_directories(aqua_windows_platform INTERFACE Platform/Windows/include)
target_link_libraries(aqua_windows_platform INTERFACE aqua_runtime aqua_input)

add_library(aqua_native_core STATIC src/core.cpp)
target_include_directories(aqua_native_core PUBLIC include)
target_compile_definitions(aqua_native_core PRIVATE UNICODE _UNICODE)
target_link_libraries(aqua_native_core PUBLIC aqua_runtime)

add_library(aqua_clickgui STATIC
    Renderer/src/clickgui.cpp
    Renderer/src/hud_widgets.cpp
    Renderer/src/hud_studio.cpp
    Renderer/src/material.cpp
    Renderer/src/resource_catalog.cpp
    Emotes/src/emote_wheel.cpp
)
if(WIN32)
    target_compile_definitions(aqua_clickgui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_include_directories(aqua_clickgui PUBLIC Renderer/include Emotes/include)
target_link_libraries(aqua_clickgui PUBLIC aqua_runtime aqua_renderer aqua_input aqua_modules)

if(WIN32)
    add_executable(aqua_present_helper Telemetry/src/present_helper.cpp)
    target_compile_definitions(aqua_present_helper PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_present_helper PRIVATE aqua_telemetry_core advapi32 tdh)
    set_target_properties(aqua_present_helper PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    foreach(configuration Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${configuration}" configuration_upper)
        set_property(TARGET aqua_present_helper PROPERTY
            "RUNTIME_OUTPUT_DIRECTORY_${configuration_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    endforeach()

    add_library(aqua_windows_renderer STATIC Renderer/src/win32_renderer.cpp)
    target_include_directories(aqua_windows_renderer PUBLIC Renderer/include)
    target_compile_definitions(aqua_windows_renderer PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_windows_renderer
        PUBLIC aqua_clickgui
        PRIVATE d2d1 d3d11 d3dcompiler dcomp dxgi dwrite windowscodecs shlwapi ole32
    )

    add_executable(aqua_ui_harness WIN32
        Harness/main.cpp
        Harness/config_store.cpp
        Harness/harness_state.cpp
        Harness/now_playing.cpp
        Harness/overlay_runtime.cpp
    )
    set_target_properties(aqua_ui_harness PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    )
    foreach(configuration Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${configuration}" configuration_upper)
        set_property(TARGET aqua_ui_harness PROPERTY
            "RUNTIME_OUTPUT_DIRECTORY_${configuration_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    endforeach()
    target_include_directories(aqua_ui_harness PRIVATE Harness)
    target_compile_definitions(aqua_ui_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_ui_harness PRIVATE
        aqua_windows_renderer
        aqua_hud_modules
        aqua_telemetry_core
        comdlg32
        ole32
        psapi
        shell32
        windowsapp
    )
    add_custom_command(TARGET aqua_ui_harness POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/Renderer/resources"
                "$<TARGET_FILE_DIR:aqua_ui_harness>/resources"
        COMMENT "Copying Aqua native UI resources beside the standalone harness"
    )

    add_executable(aqua_ui_snapshots
        Tools/ui_snapshots.cpp
        Harness/harness_state.cpp
    )
    set_target_properties(aqua_ui_snapshots PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    )
    foreach(configuration Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${configuration}" configuration_upper)
        set_property(TARGET aqua_ui_snapshots PROPERTY
            "RUNTIME_OUTPUT_DIRECTORY_${configuration_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    endforeach()
    target_include_directories(aqua_ui_snapshots PRIVATE Harness)
    target_compile_definitions(aqua_ui_snapshots PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_ui_snapshots PRIVATE
        aqua_windows_renderer
        aqua_hud_modules
        ole32
    )
    add_custom_command(TARGET aqua_ui_snapshots POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/Renderer/resources"
                "$<TARGET_FILE_DIR:aqua_ui_snapshots>/resources"
        COMMENT "Copying Aqua native UI resources beside the snapshot tool"
    )

    # ---- In-game client (injected DLL) + injector -------------------------------------
    enable_language(C)   # MinHook is C
    include(FetchContent)
    set(FETCHCONTENT_QUIET OFF)
    # Source-only dependencies (SOURCE_SUBDIR points nowhere so their own CMake is not used).
    FetchContent_Declare(aqua_imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG v1.92.9 GIT_SHALLOW TRUE SOURCE_SUBDIR aqua_no_cmake)       # MIT
    FetchContent_Declare(aqua_minhook GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
        GIT_TAG v1.3.4 GIT_SHALLOW TRUE SOURCE_SUBDIR aqua_no_cmake)        # BSD-2
    FetchContent_Declare(aqua_nanosvg GIT_REPOSITORY https://github.com/memononen/nanosvg.git
        GIT_TAG 239e102ec2c691f2902e20ace2ed36ee4a35cfe6 SOURCE_SUBDIR aqua_no_cmake)  # zlib
    FetchContent_MakeAvailable(aqua_imgui aqua_minhook aqua_nanosvg)

    add_library(aqua_bedrock_hook SHARED
        Hook/dx_hook.cpp
        Hook/runtime.cpp
        Hook/imgui_canvas.cpp
        Harness/config_store.cpp
        Harness/harness_state.cpp
        Harness/now_playing.cpp
        ${aqua_imgui_SOURCE_DIR}/imgui.cpp
        ${aqua_imgui_SOURCE_DIR}/imgui_draw.cpp
        ${aqua_imgui_SOURCE_DIR}/imgui_tables.cpp
        ${aqua_imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${aqua_imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
        ${aqua_imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp
        ${aqua_minhook_SOURCE_DIR}/src/buffer.c
        ${aqua_minhook_SOURCE_DIR}/src/hook.c
        ${aqua_minhook_SOURCE_DIR}/src/trampoline.c
        ${aqua_minhook_SOURCE_DIR}/src/hde/hde64.c
    )
    set_target_properties(aqua_bedrock_hook PROPERTIES
        OUTPUT_NAME aqua_bedrock
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    )
    foreach(configuration Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${configuration}" configuration_upper)
        set_property(TARGET aqua_bedrock_hook PROPERTY
            "RUNTIME_OUTPUT_DIRECTORY_${configuration_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    endforeach()
    target_include_directories(aqua_bedrock_hook PRIVATE Hook Harness
        ${aqua_imgui_SOURCE_DIR} ${aqua_imgui_SOURCE_DIR}/backends
        ${aqua_minhook_SOURCE_DIR}/include ${aqua_minhook_SOURCE_DIR}/src
        ${aqua_nanosvg_SOURCE_DIR}/src)
    target_compile_definitions(aqua_bedrock_hook PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_bedrock_hook PRIVATE
        aqua_clickgui aqua_hud_modules
        d3d11 d3d12 dxgi d3dcompiler dwmapi ole32 shell32 user32 winmm windowsapp
    )
    add_custom_command(TARGET aqua_bedrock_hook POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/Renderer/resources"
                "$<TARGET_FILE_DIR:aqua_bedrock_hook>/resources"
        COMMENT "Copying Aqua UI resources beside the in-game DLL"
    )

    add_executable(aqua_injector Injector/injector.cpp)
    set_target_properties(aqua_injector PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    )
    foreach(configuration Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${configuration}" configuration_upper)
        set_property(TARGET aqua_injector PROPERTY
            "RUNTIME_OUTPUT_DIRECTORY_${configuration_upper}" "${CMAKE_CURRENT_SOURCE_DIR}/dist")
    endforeach()
    target_compile_definitions(aqua_injector PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MINGW)
        target_link_options(aqua_injector PRIVATE -municode)
    endif()
    target_link_libraries(aqua_injector PRIVATE advapi32 shell32)
endif()

if(BUILD_TESTING)
    add_executable(aqua_native_ui_tests
        tests/ui_tests.cpp
        Harness/harness_state.cpp
    )
    target_include_directories(aqua_native_ui_tests PRIVATE Harness)
    target_link_libraries(aqua_native_ui_tests PRIVATE aqua_clickgui aqua_hud_modules)
    add_test(NAME aqua_native_ui_tests COMMAND aqua_native_ui_tests)

    if(WIN32)
        add_executable(aqua_telemetry_tests
            tests/telemetry_tests.cpp
            Harness/harness_state.cpp
        )
        target_include_directories(aqua_telemetry_tests PRIVATE Harness)
        target_link_libraries(aqua_telemetry_tests PRIVATE
            aqua_telemetry_core aqua_hud_modules aqua_clickgui)
        add_test(NAME aqua_telemetry_tests COMMAND aqua_telemetry_tests)

        add_executable(aqua_harness_tests
            tests/harness_tests.cpp
            Harness/config_store.cpp
            Harness/harness_state.cpp
            Harness/overlay_runtime.cpp
        )
        target_include_directories(aqua_harness_tests PRIVATE Harness)
        target_compile_definitions(aqua_harness_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(aqua_harness_tests PRIVATE
            aqua_clickgui aqua_hud_modules aqua_telemetry_core ole32)
        add_test(NAME aqua_harness_tests COMMAND aqua_harness_tests)

        add_executable(aqua_overlay_runtime_tests
            tests/overlay_runtime_tests.cpp
            Harness/overlay_runtime.cpp
        )
        target_include_directories(aqua_overlay_runtime_tests PRIVATE Harness Renderer/include)
        target_compile_definitions(aqua_overlay_runtime_tests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(aqua_overlay_runtime_tests PRIVATE aqua_windows_renderer user32 ole32)
        add_test(NAME aqua_overlay_runtime_tests COMMAND aqua_overlay_runtime_tests)
    endif()
endif()
