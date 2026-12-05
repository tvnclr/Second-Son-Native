cmake_minimum_required(VERSION 3.24)
project(SecondSonNative LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The game's code uses the System V AMD64 calling convention. Every function the game calls into
# is declared __attribute__((sysv_abi)), which MSVC does not have: build with clang-cl.
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Build with clang-cl (see build.ps1).")
endif()

file(GLOB_RECURSE SSN_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
list(FILTER SSN_SOURCES EXCLUDE REGEX "/tests/")

# CMake's RelWithDebInfo inlines only functions marked inline (/Ob1); the walker's many small
# helpers in other forms then stay calls on every draw. /Ob2 lets the compiler choose (task 45).
string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")

# The program's icon in Explorer (assets\ssn.ico, the launcher's spray can) as resource 1; the window
# reads it from there too (src/host/window.cpp, LoadPortIcon). Windows' resource compiler comes with
# the Visual Studio environment build.ps1 sets up.
enable_language(RC)
set(SSN_RESOURCES "${CMAKE_BINARY_DIR}/generated/ssn.rc")
file(CONFIGURE OUTPUT "${SSN_RESOURCES}" CONTENT "1 ICON \"@CMAKE_SOURCE_DIR@/assets/ssn.ico\"\n" @ONLY)
set_property(SOURCE "${SSN_RESOURCES}" APPEND PROPERTY OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/assets/ssn.ico")

add_executable(ssn ${SSN_SOURCES} "${SSN_RESOURCES}")
target_include_directories(ssn PRIVATE "${CMAKE_SOURCE_DIR}/src")
# Official Vulkan API declarations, fetched by tools/fetch-deps.ps1 (not part of this repository).
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include/vulkan/vulkan_core.h")
    message(FATAL_ERROR "Vulkan headers missing: run tools/fetch-deps.ps1 first.")
endif()
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/third_party/SPIRV-Headers/include/spirv/unified1/spirv.hpp")
    message(FATAL_ERROR "SPIR-V headers missing: run tools/fetch-deps.ps1 first.")
endif()
target_include_directories(ssn SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include"
                                              "${CMAKE_SOURCE_DIR}/third_party/SPIRV-Headers/include")
target_compile_definitions(ssn PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
# The interfaces of the optional upscaler bridges (plain C, see the end of this file).
target_include_directories(ssn PRIVATE "${CMAKE_SOURCE_DIR}/dlss-bridge" "${CMAKE_SOURCE_DIR}/fsr-bridge"
                                       "${CMAKE_SOURCE_DIR}/dlssg-bridge")
# The shader translator's own source files: translations kept between runs are named after their
# hash (src/gpu/renderer.cpp, TranslatorStamp), so a build that leaves them alone keeps them.
set(SSN_TRANSLATOR_FILES src/gpu/gcn_spirv.cpp src/gpu/gcn_spirv.h src/gpu/gcn_opcodes.h src/gpu/spirv.cpp src/gpu/spirv.h)
list(JOIN SSN_TRANSLATOR_FILES "|" SSN_TRANSLATOR_LIST)
list(TRANSFORM SSN_TRANSLATOR_FILES PREPEND "${CMAKE_SOURCE_DIR}/" OUTPUT_VARIABLE SSN_TRANSLATOR_PATHS)
set(SSN_TRANSLATOR_STAMP "${CMAKE_BINARY_DIR}/generated/translator_stamp.h")
add_custom_command(OUTPUT "${SSN_TRANSLATOR_STAMP}"
                   COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_SOURCE_DIR}" "-DFILES=${SSN_TRANSLATOR_LIST}"
                           "-DOUT=${SSN_TRANSLATOR_STAMP}" -P "${CMAKE_SOURCE_DIR}/tools/translator_stamp.cmake"
                   DEPENDS ${SSN_TRANSLATOR_PATHS} "${CMAKE_SOURCE_DIR}/tools/translator_stamp.cmake"
                   COMMENT "Hashing the shader translator's source files" VERBATIM)
target_sources(ssn PRIVATE "${SSN_TRANSLATOR_STAMP}")
target_include_directories(ssn PRIVATE "${CMAKE_BINARY_DIR}/generated")
target_compile_options(ssn PRIVATE /W3 /EHsc /Zi /utf-8)
# /HIGHENTROPYVA:NO keeps Windows' own heaps and stacks in the low 4 GB, so the fixed guest ranges
# (32 GB and up, see src/core/addrspace.h) are free when the process starts.
target_link_options(ssn PRIVATE /DEBUG /HIGHENTROPYVA:NO)
# ole32: COM, to make the Windows H.264 decoder; mfuuid and wmcodecdspuuid hold only the GUIDs of
# Media Foundation and of that decoder (mfplat.dll itself is loaded at run time: src/host/h264_decoder.cpp).
# hid and setupapi: a DualSense read directly (src/host/dualsense.cpp). windowscodecs: the Windows Imaging
# Component, to read the button icon pictures (src/base/png_read.cpp; ole32 for its COM).
target_link_libraries(ssn PRIVATE bcrypt synchronization user32 gdi32 ole32 mfuuid wmcodecdspuuid hid setupapi
                                  windowscodecs)

# save-capture: F7 in the legacy build saves a picture and the game's saves into local	est-saves
# (tools/save-capture/save_capture.cpp). A small Windows program apart from the port.
add_executable(save-capture WIN32 "${CMAKE_SOURCE_DIR}/tools/save-capture/save_capture.cpp"
                                  "${CMAKE_SOURCE_DIR}/src/base/png.cpp")
target_include_directories(save-capture PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(save-capture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(save-capture PRIVATE /W3 /EHsc /utf-8)
target_link_libraries(save-capture PRIVATE user32 gdi32 shell32 d3d11 dxgi winmm)

# ssn_dlss.dll, the optional DLSS bridge (dlss-bridge/, MIT license): the only part that talks to
# NVIDIA's NGX. Built only when NVIDIA's DLSS SDK was fetched (tools/fetch-deps.ps1 -Dlss);
# ssn.exe loads it at run time when the setting dlss is on, and runs without it otherwise.
set(SSN_DLSS_SDK "${CMAKE_SOURCE_DIR}/third_party/DLSS")
if(EXISTS "${SSN_DLSS_SDK}/include/nvsdk_ngx_vk.h" AND EXISTS "${SSN_DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib")
    add_library(ssn_dlss SHARED "${CMAKE_SOURCE_DIR}/dlss-bridge/ssn_dlss.cpp")
    target_include_directories(ssn_dlss PRIVATE "${CMAKE_SOURCE_DIR}/dlss-bridge")
    target_include_directories(ssn_dlss SYSTEM PRIVATE "${SSN_DLSS_SDK}/include"
                                                       "${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include")
    target_compile_options(ssn_dlss PRIVATE /W3 /EHsc /Zi /utf-8)
    target_link_options(ssn_dlss PRIVATE /DEBUG)
    # NVIDIA's import library is built for the release C runtime in a DLL (/MD), in every configuration.
    set_target_properties(ssn_dlss PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    target_link_libraries(ssn_dlss PRIVATE "${SSN_DLSS_SDK}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib")
    add_dependencies(ssn ssn_dlss)
else()
    message(STATUS "NVIDIA's DLSS SDK is not in third_party (tools/fetch-deps.ps1 -Dlss): the DLSS bridge is not built")
endif()

# The only target that uses AMD's API. The bridge loads the signed runtime from its own folder.
set(SSN_FSR_SDK "${CMAKE_SOURCE_DIR}/third_party/FidelityFX")
# FSR SDK 2.4.0: a small loader and one signed DLL per kind of effect (FSR Upscaling 4.1 and 3.1.6,
# frame generation 4.0 and 3.1.6).
set(SSN_FSR_KIT "${SSN_FSR_SDK}/Kits/FidelityFX")
set(SSN_FSR_RUNTIME "${SSN_FSR_KIT}/signedbin/amd_fidelityfx_loader_vk.dll")
if(EXISTS "${SSN_FSR_KIT}/api/include/vk/ffx_api_vk.h" AND EXISTS "${SSN_FSR_RUNTIME}")
    add_library(ssn_fsr SHARED "${CMAKE_SOURCE_DIR}/fsr-bridge/ssn_fsr.cpp")
    target_include_directories(ssn_fsr SYSTEM PRIVATE "${SSN_FSR_KIT}/api/include"
                                                      "${SSN_FSR_KIT}/upscalers/include"
                                                      "${SSN_FSR_KIT}/framegeneration/include"
                                                      "${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include")
    # _WINDOWS: ffx_api_loader.h (SDK 2.x) looks the DLL's functions up only with it defined.
    target_compile_definitions(ssn_fsr PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _WINDOWS)
    target_compile_options(ssn_fsr PRIVATE /W3 /EHsc /Zi /utf-8)
    target_link_options(ssn_fsr PRIVATE /DEBUG)
    add_custom_target(ssn_fsr_runtime
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SSN_FSR_RUNTIME}"
                "${SSN_FSR_KIT}/signedbin/amd_fidelityfx_upscaler_vk.dll"
                "${SSN_FSR_KIT}/signedbin/amd_fidelityfx_framegeneration_vk.dll" "$<TARGET_FILE_DIR:ssn_fsr>"
        VERBATIM)
    add_dependencies(ssn ssn_fsr ssn_fsr_runtime)
else()
    message(STATUS "AMD's FidelityFX SDK is not in third_party (tools/fetch-deps.ps1 -Fsr): the FSR bridge is not built")
endif()

# ssn_dlssg.dll, the optional DLSS Frame Generation bridge (dlssg-bridge/, MIT): the only target that
# uses NVIDIA's Streamline headers. It links nothing of NVIDIA's: it loads the signed sl.interposer.dll
# from its own folder at run time. Streamline's signed runtime files are copied beside the program
# (the build folder, never the repository), as AMD's runtime is above.
set(SSN_SL_SDK "${CMAKE_SOURCE_DIR}/third_party/Streamline-sdk")
set(SSN_SL_RUNTIME sl.interposer.dll sl.common.dll sl.dlss_g.dll sl.reflex.dll sl.pcl.dll nvngx_dlssg.dll
                   NvLowLatencyVk.dll)
if(EXISTS "${SSN_SL_SDK}/include/sl_dlss_g.h" AND EXISTS "${SSN_SL_SDK}/bin/x64/sl.interposer.dll")
    add_library(ssn_dlssg SHARED "${CMAKE_SOURCE_DIR}/dlssg-bridge/ssn_dlssg.cpp")
    target_include_directories(ssn_dlssg PRIVATE "${CMAKE_SOURCE_DIR}/fsr-bridge")
    target_include_directories(ssn_dlssg SYSTEM PRIVATE "${SSN_SL_SDK}/include"
                                                        "${CMAKE_SOURCE_DIR}/third_party/Vulkan-Headers/include")
    target_compile_definitions(ssn_dlssg PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(ssn_dlssg PRIVATE /W3 /EHsc /Zi /utf-8)
    target_link_options(ssn_dlssg PRIVATE /DEBUG)
    list(TRANSFORM SSN_SL_RUNTIME PREPEND "${SSN_SL_SDK}/bin/x64/" OUTPUT_VARIABLE SSN_SL_RUNTIME_PATHS)
    add_custom_target(ssn_dlssg_runtime
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${SSN_SL_RUNTIME_PATHS} "$<TARGET_FILE_DIR:ssn_dlssg>"
        VERBATIM)
    add_dependencies(ssn ssn_dlssg ssn_dlssg_runtime)
else()
    message(STATUS "NVIDIA's Streamline kit is not in third_party (tools/fetch-deps.ps1 -Streamline): the DLSS Frame "
                   "Generation bridge is not built")
endif()
