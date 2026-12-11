cmake_minimum_required(VERSION 3.16)
project(baton_vr VERSION 1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C++ runtime: no Visual C++ redistributable needed on the user's PC.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# OpenVR SDK root (contains headers/): https://github.com/ValveSoftware/openvr
set(OPENVR_SDK_PATH "" CACHE PATH "Root of the OpenVR SDK")
# SDL2 Visual C++ development package root (contains include/ and lib/x64/):
# https://github.com/libsdl-org/SDL/releases  (SDL2 2.32.x)
set(SDL2_PATH "" CACHE PATH "Root of the SDL2 VC development package")
if(NOT OPENVR_SDK_PATH OR NOT SDL2_PATH)
    message(FATAL_ERROR "Set OPENVR_SDK_PATH and SDL2_PATH.")
endif()

# All binaries land in <build dir>/Release (or /Debug); Setup.cmd uses obj\cmake, where the UI project picks them up.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<CONFIG>)

# ── SteamVR driver ───────────────────────────────────────────────────────────
add_library(driver_baton_vr SHARED
    src/driver_factory.cpp
    src/provider.cpp
    src/controller_device.cpp
    src/tracker_device.cpp
)
target_include_directories(driver_baton_vr PRIVATE ${OPENVR_SDK_PATH}/headers src)
target_link_libraries(driver_baton_vr PRIVATE xinput ws2_32 shell32 advapi32)
set_target_properties(driver_baton_vr PROPERTIES PREFIX "")   # SteamVR wants no "lib" prefix

# ── Input engine (loaded by BatonVR.exe) ─────────────────────────────
add_library(baton_vr_input SHARED src/input/engine.cpp)
target_include_directories(baton_vr_input PRIVATE ${SDL2_PATH}/include src)
target_compile_definitions(baton_vr_input PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_link_directories(baton_vr_input PRIVATE ${SDL2_PATH}/lib/x64)
target_link_libraries(baton_vr_input PRIVATE SDL2 delayimp)
set_target_properties(baton_vr_input PROPERTIES OUTPUT_NAME BatonVRInput PREFIX "")
if(MSVC)
    target_compile_options(baton_vr_input PRIVATE /utf-8 /W4)
    target_link_options(baton_vr_input PRIVATE /DELAYLOAD:SDL2.dll /MAP)
endif()
add_custom_command(TARGET baton_vr_input POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SDL2_PATH}/lib/x64/SDL2.dll $<TARGET_FILE_DIR:baton_vr_input>)
