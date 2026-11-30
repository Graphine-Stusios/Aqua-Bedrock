cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(AquaBedrockNative LANGUAGES CXX)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(aqua_runtime INTERFACE)
target_include_directories(aqua_runtime INTERFACE AquaCore/include)
target_compile_features(aqua_runtime INTERFACE cxx_std_23)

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
    Renderer/src/hud_studio.cpp
    Renderer/src/resource_catalog.cpp
)
target_include_directories(aqua_clickgui PUBLIC Renderer/include)
target_link_libraries(aqua_clickgui PUBLIC aqua_runtime aqua_renderer aqua_input aqua_modules)

if(WIN32)
    add_library(aqua_windows_renderer STATIC Renderer/src/win32_renderer.cpp)
    target_include_directories(aqua_windows_renderer PUBLIC Renderer/include)
    target_compile_definitions(aqua_windows_renderer PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_windows_renderer
        PUBLIC aqua_clickgui
        PRIVATE d2d1 d3d11 dxgi dwrite windowscodecs shlwapi ole32
    )

    add_executable(aqua_ui_harness WIN32
        Harness/main.cpp
        Harness/config_store.cpp
        Harness/harness_state.cpp
    )
    target_include_directories(aqua_ui_harness PRIVATE Harness)
    target_compile_definitions(aqua_ui_harness PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(aqua_ui_harness PRIVATE
        aqua_windows_renderer
        aqua_hud_modules
        ole32
        shell32
    )
    add_custom_command(TARGET aqua_ui_harness POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/Renderer/resources"
                "$<TARGET_FILE_DIR:aqua_ui_harness>/resources"
        COMMENT "Copying Aqua native UI resources beside the standalone harness"
    )
endif()

if(BUILD_TESTING)
    add_executable(aqua_native_ui_tests tests/ui_tests.cpp)
    target_link_libraries(aqua_native_ui_tests PRIVATE aqua_clickgui)
    add_test(NAME aqua_native_ui_tests COMMAND aqua_native_ui_tests)

    if(WIN32)
        add_executable(aqua_harness_tests
            tests/harness_tests.cpp
            Harness/config_store.cpp
            Harness/harness_state.cpp
        )
        target_include_directories(aqua_harness_tests PRIVATE Harness)
        target_compile_definitions(aqua_harness_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(aqua_harness_tests PRIVATE aqua_clickgui aqua_hud_modules ole32)
        add_test(NAME aqua_harness_tests COMMAND aqua_harness_tests)
    endif()
endif()
