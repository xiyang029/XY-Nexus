cmake_minimum_required(VERSION 3.23)
project(nexus VERSION 2.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# One tree builds both halves: x64 has the add-on, NR support and helper; x86 has the client add-on without NGX, shaders or a D3D12 NR pipeline.
# Both use MinHook for the Vulkan device hook. build.cmd selects tools by preset; one configure produces one architecture.

set(NEXUS_ARCH "x64" CACHE STRING "x64 or x86: which half of Nexus this build makes")
if(NEXUS_ARCH STREQUAL "x86" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "NEXUS_ARCH=x86 needs the x86 tools: configure release-x86 from build.cmd (vcvars32)")
elseif(NEXUS_ARCH STREQUAL "x64" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "NEXUS_ARCH=x64 needs the x64 tools (vcvars64)")
endif()

# XMX publishes STL-backed model data to the release XeFG runtime. Keep its
# container layout in Debug too, across all C++ objects that link together.
if(MSVC AND NEXUS_ARCH STREQUAL "x64")
  add_compile_definitions("$<$<AND:$<CONFIG:Debug>,$<COMPILE_LANGUAGE:CXX>>:_ITERATOR_DEBUG_LEVEL=0>")
endif()

# The tests, their helpers (src/testing) and the experiment tools are built only where they exist: the public source tree is the
# add-on alone, built by this same file.
set(NEXUS_WITH_TESTS OFF)
if(EXISTS "${CMAKE_SOURCE_DIR}/src/testing" AND EXISTS "${CMAKE_SOURCE_DIR}/tests/CMakeLists.txt")
  set(NEXUS_WITH_TESTS ON)
endif()

set(NEXUS_RESHADE_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/reshade/include" CACHE PATH "ReShade add-on API headers (pinned tag)")
set(NEXUS_IMGUI_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/imgui" CACHE PATH "Dear ImGui headers matching the pinned ReShade tag")
if(NOT EXISTS "${NEXUS_RESHADE_INCLUDE}/reshade.hpp" OR NOT EXISTS "${NEXUS_IMGUI_INCLUDE}/imgui.h")
  message(FATAL_ERROR "ReShade/ImGui headers not found; run tools\\fetch_deps.cmd")
endif()

# The Streamline SDK headers and the NVAPI headers the same pinned commit bundles: the FG hooks
# (addon/sl_fg_hooks.cpp) and the Reflex override (addon/reflex_override.cpp) speak the sl:: and
# NV_ structures the SDK ships, so no ABI is hand-copied. x64 only, like the code that uses them.
set(NEXUS_SL_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/streamline/include" CACHE PATH "Streamline SDK headers (pinned commit)")
set(NEXUS_NVAPI_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/streamline/external/nvapi" CACHE PATH "NVAPI headers the pinned Streamline commit bundles")
if(NOT EXISTS "${NEXUS_SL_INCLUDE}/sl_dlss_g.h" OR NOT EXISTS "${NEXUS_NVAPI_INCLUDE}/nvapi.h")
  message(FATAL_ERROR "Streamline/NVAPI headers not found; run tools\\fetch_deps.cmd")
endif()

# The Vulkan SDK's headers, for both halves. No Vulkan import library is linked; exports are resolved at run time and nothing from
# the SDK is copied into the repository.
find_path(NEXUS_VULKAN_INCLUDE vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include" DOC "the Vulkan SDK's Include folder")
if(NOT NEXUS_VULKAN_INCLUDE)
  message(FATAL_ERROR "Nexus needs the Vulkan SDK's headers (install the Vulkan SDK; VULKAN_SDK)")
endif()

add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
# The NR floor (nr/types.hpp): no NR network runs on a frame whose shorter side is below the first or whose longer side is below the
# second. One setting for every target, so the add-ons, the helper and the tests always agree. 640x360 is the smallest size probed on hardware.
set(NEXUS_NR_MIN_SHORT_SIDE 360 CACHE STRING "NR floor: the smallest shorter side NR runs on")
set(NEXUS_NR_MIN_LONG_SIDE 640 CACHE STRING "NR floor: the smallest longer side NR runs on")
add_compile_definitions(NEXUS_NR_MIN_SHORT_SIDE=${NEXUS_NR_MIN_SHORT_SIDE} NEXUS_NR_MIN_LONG_SIDE=${NEXUS_NR_MIN_LONG_SIDE})
# The C++ warning and conformance set; MinHook's C sources below keep their own warning level.
add_compile_options(/utf-8 "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/Zc:__cplusplus;/EHsc;/external:W0>")

# The panel owns a private ImGui context. The add-on's ReShade-facing sources
# still use its function table, so they must not see this target's ImGui config.
if(NOT EXISTS "${NEXUS_IMGUI_INCLUDE}/imgui.cpp")
  message(FATAL_ERROR "Dear ImGui sources not found; run tools\\fetch_deps.cmd")
endif()
add_library(nexus_panel STATIC
  "${NEXUS_IMGUI_INCLUDE}/imgui.cpp"
  "${NEXUS_IMGUI_INCLUDE}/imgui_draw.cpp"
  "${NEXUS_IMGUI_INCLUDE}/imgui_tables.cpp"
  "${NEXUS_IMGUI_INCLUDE}/imgui_widgets.cpp"
  src/ui/overlay.cpp src/ui/profiles.cpp src/ui/panel_context.cpp src/ui/panel_font.cpp)
target_include_directories(nexus_panel PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_include_directories(nexus_panel SYSTEM PRIVATE "${NEXUS_IMGUI_INCLUDE}")
target_compile_definitions(nexus_panel PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_USER_CONFIG="ui/private_imgui_config.hpp")

# NEXUS_BUILD_ID = "<version>+<git short hash>[-dirty]", written at every build (not at configure) by
# cmake/build_id.cmake, so XY-Nexus.addon32 and XY-Nexus-helper64.exe built from one tree agree and halves from different
# trees are refused. Targets that include "build_id.hpp" depend on nexus_build_id and add NEXUS_GENERATED.
set(NEXUS_GENERATED "${CMAKE_BINARY_DIR}/generated")
add_custom_target(nexus_build_id ALL
  COMMAND "${CMAKE_COMMAND}" "-DNEXUS_SOURCE_DIR=${CMAKE_SOURCE_DIR}" "-DNEXUS_VERSION=${PROJECT_VERSION}"
          "-DNEXUS_OUTPUT=${NEXUS_GENERATED}/build_id.hpp" -P "${CMAKE_SOURCE_DIR}/cmake/build_id.cmake"
  BYPRODUCTS "${NEXUS_GENERATED}/build_id.hpp"
  COMMENT "nexus build id"
  VERBATIM)

# MinHook, in both halves: the x86 add-on detours vulkan-1.dll's vkCreateDevice too (the x64 half also hooks NGX with it).
set(NEXUS_MINHOOK_DIR "${CMAKE_SOURCE_DIR}/third_party/_deps/minhook" CACHE PATH "MinHook at the commit the pinned ReShade tag records")
if(NOT EXISTS "${NEXUS_MINHOOK_DIR}/include/MinHook.h")
  message(FATAL_ERROR "MinHook not found in ${NEXUS_MINHOOK_DIR}; run tools\\fetch_deps.cmd")
endif()

add_library(nexus_minhook STATIC
  "${NEXUS_MINHOOK_DIR}/src/buffer.c"
  "${NEXUS_MINHOOK_DIR}/src/hook.c"
  "${NEXUS_MINHOOK_DIR}/src/trampoline.c"
  "${NEXUS_MINHOOK_DIR}/src/hde/hde32.c"
  "${NEXUS_MINHOOK_DIR}/src/hde/hde64.c")
target_include_directories(nexus_minhook SYSTEM PUBLIC "${NEXUS_MINHOOK_DIR}/include")
target_compile_options(nexus_minhook PRIVATE /W1)

# MinHook is initialised once per process (MH_ERROR_ALREADY_INITIALIZED counts as started), shared by the NGX hooks
# (x64) and the Vulkan device hook (both halves).
add_library(nexus_minhook_once STATIC src/ngx_hooks/minhook_once.cpp)
target_include_directories(nexus_minhook_once PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(nexus_minhook_once PUBLIC nexus_minhook)

# The Vulkan game side, ReShade-free and D3D12-free, in both halves: the pure device-adjustment decision, the vkCreateDevice hook, the
# loader's functions, the imports and the formats. It logs and writes its pending marker through the half's base library (linked below).
add_library(nexus_vk STATIC
  src/vk/device_adjustment.cpp
  src/vk/loader.cpp
  src/vk/device_hook.cpp
  src/vk/marker_ledger.cpp
  src/vk/interop.cpp
  src/vk/format.cpp
  src/vk/frame.cpp)
target_include_directories(nexus_vk PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_include_directories(nexus_vk SYSTEM PUBLIC "${NEXUS_VULKAN_INCLUDE}")
target_compile_definitions(nexus_vk PUBLIC VK_NO_PROTOTYPES VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(nexus_vk PUBLIC nexus_minhook_once)

# The OpenGL game side, ReShade-free and D3D12-free, in both halves: the native functions (resolved at run time from the system opengl32.dll; nothing
# links opengl32.lib, and gl.h only supplies GL 1.1's types), the formats by family, the imports and semaphores, the capped GLsync wait and the default
# framebuffer's state guard. It logs nothing.
add_library(nexus_gl STATIC
  src/gl/functions.cpp
  src/gl/format.cpp
  src/gl/state_guard.cpp
  src/gl/interop.cpp)
target_include_directories(nexus_gl PUBLIC "${CMAKE_SOURCE_DIR}/src")

if(NEXUS_ARCH STREQUAL "x64")

set(NEXUS_NGX_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/dlss/include" CACHE PATH "NGX SDK include directory")
if(NOT EXISTS "${NEXUS_NGX_INCLUDE}/nvsdk_ngx.h")
  message(FATAL_ERROR "NGX SDK headers not found in ${NEXUS_NGX_INCLUDE}; run tools\\fetch_deps.cmd")
endif()

add_library(nexus_nr STATIC
  src/nr/log.cpp
  src/nr/pe_imports.cpp
  src/nr/process_modules.cpp
  src/nr/driver_store.cpp
  src/nr/snippet.cpp
  src/nr/feature.cpp
  src/nr/timeline.cpp
  src/nr/budget.cpp
  src/nr/real_host.cpp
  src/nr/vk_feature.cpp
  src/nr/vk_host.cpp
  src/nr/session.cpp
  src/nvfp4/NrFfnV2.cpp
  src/nvfp4/NrSwin4.cpp
  src/nvfp4/NrNet4.cpp
  src/nvfp4/NrFp8.cpp
  src/nvfp4/NrNvfp4.cpp)
target_include_directories(nexus_nr PUBLIC "${CMAKE_SOURCE_DIR}/src")
# The NVFP4 sources use their own short includes and NVIDIA's nvapi.h for the CUDA-on-D3D12 entry points.
target_include_directories(nexus_nr PRIVATE "${CMAKE_SOURCE_DIR}/src/nvfp4")
target_include_directories(nexus_nr SYSTEM PRIVATE "${NEXUS_NVAPI_INCLUDE}")
target_include_directories(nexus_nr SYSTEM PUBLIC "${NEXUS_NGX_INCLUDE}")
# nr::Snippet's Vulkan binding and VkHost/VkFeature name Vulkan's types. Headers only: nothing links a Vulkan library.
target_include_directories(nexus_nr SYSTEM PUBLIC "${NEXUS_VULKAN_INCLUDE}")
target_compile_definitions(nexus_nr PUBLIC VK_NO_PROTOTYPES)
target_link_libraries(nexus_nr PUBLIC d3d12 dxgi version)

# The XMX mode (MFGAdaUnlock-RenoDx 1.8): XeFG's own context generates frames inside
# nvngx_dlssg.dll's EvaluateFeature, and NGX keeps owning presentation. The ported model needs
# Intel's XeSS headers, 54 ported DXIL programs, seven replacement shaders and the CUDA fatbin
# (extracted from the latest stable MFGUnlocker release by tools/prepare_xemfg_inputs.py). Intel's runtime
# DLLs come from the game/user; they are not embedded in the addon.
set(NEXUS_XESS_INCLUDE "${CMAKE_SOURCE_DIR}/third_party/_deps/xess/inc" CACHE PATH "Intel XeSS SDK include directory")
if(NOT EXISTS "${NEXUS_XESS_INCLUDE}/xess_fg/xefg_swapchain_d3d12.h")
  message(FATAL_ERROR "XeSS SDK headers not found in ${NEXUS_XESS_INCLUDE}; run tools\\fetch_deps.cmd")
endif()
set(NEXUS_XMX_INPUTS "${CMAKE_BINARY_DIR}/xmx-inputs")
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(NEXUS_XMX_ASI "${CMAKE_SOURCE_DIR}/third_party/_deps/mfgunlocker/MFGUnlocker.dll")
if(NOT EXISTS "${NEXUS_XMX_ASI}")
  message(FATAL_ERROR "MFGUnlocker inputs are missing at ${NEXUS_XMX_ASI}; run tools\\fetch_deps.cmd")
endif()
set(NEXUS_XMX_RESOURCES
  "${NEXUS_XMX_INPUTS}/embedded_xess_programs.rc"
  "${NEXUS_XMX_INPUTS}/embedded_xess_shaders.rc"
  "${NEXUS_XMX_INPUTS}/embedded_xefg_cuda.rc")
add_custom_command(OUTPUT ${NEXUS_XMX_RESOURCES}
  BYPRODUCTS "${NEXUS_XMX_INPUTS}/embedded_xess_programs.generated.h"
             "${NEXUS_XMX_INPUTS}/embedded_xess_shaders.generated.h"
             "${NEXUS_XMX_INPUTS}/embedded_xefg_cuda.generated.h"
             "${NEXUS_XMX_INPUTS}/xefg_cuda_layers.fatbin"
             "${NEXUS_XMX_INPUTS}/input-provenance.json"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/prepare_xemfg_inputs.py"
          --asi "${NEXUS_XMX_ASI}" --output "${NEXUS_XMX_INPUTS}"
  DEPENDS "${CMAKE_SOURCE_DIR}/tools/prepare_xemfg_inputs.py"
          "${CMAKE_SOURCE_DIR}/tools/fetch_xemfg_release.py" "${NEXUS_XMX_ASI}"
          "${CMAKE_SOURCE_DIR}/third_party/_deps/mfgunlocker/release-info.json"
          "${CMAKE_SOURCE_DIR}/src/xmx/vendor/cuda/cuda_layers.h"
          "${CMAKE_SOURCE_DIR}/src/xmx/vendor/cuda/xefg_cuda_params.h"
  COMMENT "xmx inputs: verified release programs, shaders and CUDA kernels"
  VERBATIM)

add_library(nexus_ngx_hooks STATIC
  src/ngx_hooks/hook_installer.cpp
  src/ngx_hooks/ngx_parameters.cpp
  src/ngx_hooks/feature_registry.cpp
  src/ngx_hooks/dlss_capture.cpp
  src/ngx_hooks/frame_generation.cpp)
target_link_libraries(nexus_ngx_hooks PUBLIC nexus_nr PRIVATE nexus_minhook nexus_minhook_once)

if(NEXUS_WITH_TESTS)
add_library(nexus_testing STATIC
  src/testing/gpu_environment.cpp
  src/testing/d3d12_util.cpp
  src/testing/d3d9_util.cpp
  src/testing/d3d10_util.cpp
  src/testing/d3d11_util.cpp
  src/testing/d3d11_bindings.cpp
  src/testing/png.cpp
  src/testing/scenario_rig.cpp
  src/testing/color_images.cpp
  src/testing/identity_host.cpp
  src/testing/vk_identity_host.cpp
  src/testing/dlss_host.cpp
  src/testing/dlss_host11.cpp)  # the Direct3D 11 DLSS backends' keys and the fake core's (NVIDIA's is ngx_real_backend11.cpp, test executables only)
target_link_libraries(nexus_testing PUBLIC nexus_nr nexus_color windowscodecs ole32 d3dcompiler advapi32 d3d9 d3d10_1 d3d11 dxgi)
target_compile_definitions(nexus_testing PUBLIC NEXUS_SOURCE_DIR=L"${CMAKE_SOURCE_DIR}")
endif()

file(TO_CMAKE_PATH "$ENV{WindowsSdkVerBinPath}" NEXUS_SDK_BIN)
find_program(NEXUS_DXC NAMES dxc
  HINTS "${NEXUS_SDK_BIN}x64" "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64")
if(NOT NEXUS_DXC)
  message(FATAL_ERROR
    "dxc.exe not found. Nexus compiles its shaders with the Windows SDK's dxc.exe, normally at "
    "Windows Kits\\10\\bin\\<version>\\x64\\dxc.exe. Run this configure from a Visual Studio "
    "Developer/x64 Native Tools prompt (which sets WindowsSdkVerBinPath), install the Windows SDK "
    "if it is missing, or pass -DNEXUS_DXC=<full path to dxc.exe>.")
endif()
set(NEXUS_SHADER_OUTPUT "${CMAKE_BINARY_DIR}/generated/shaders")
file(MAKE_DIRECTORY "${NEXUS_SHADER_OUTPUT}")
set(NEXUS_SHADER_HEADERS)
foreach(shader IN ITEMS "encode_cs|cs_6_0" "decode_vs|vs_6_0" "decode_ps|ps_6_0" "decode_cs|cs_6_0" "motion_cs|cs_6_0" "depth_cs|cs_6_0" "native_input_cs|cs_6_0"
                        "look_pyramid_cs|cs_6_0" "look_stabilize_cs|cs_6_0" "look_shape_cs|cs_6_0"
                        "meter_cs|cs_6_0" "faces_cs|cs_6_0" "resolve_cs|cs_6_0"
                        "hud_compose_ps|ps_6_0" "decode_hud_ps|ps_6_0")
  string(REPLACE "|" ";" shader_parts "${shader}")
  list(GET shader_parts 0 shader_name)
  list(GET shader_parts 1 shader_profile)
  set(shader_header "${NEXUS_SHADER_OUTPUT}/${shader_name}.h")
  add_custom_command(
    OUTPUT "${shader_header}"
    COMMAND "${NEXUS_DXC}" -nologo -HV 2021 -T ${shader_profile} -E main -O3 -WX
            -Fh "${shader_header}" -Vn g_${shader_name} "${CMAKE_SOURCE_DIR}/shaders/${shader_name}.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/${shader_name}.hlsl" "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/decode_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/foveation.hlsli" "${CMAKE_SOURCE_DIR}/shaders/hud_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/foreground.hlsli" "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc ${shader_name}.hlsl (${shader_profile})"
    VERBATIM)
  list(APPEND NEXUS_SHADER_HEADERS "${shader_header}")
endforeach()

# Vulkan's SPIR-V shaders use the same HLSL and the Vulkan SDK's DXC; the Windows SDK's DXC supplies DXIL.
# vk_common.hlsli's Vulkan macros are empty for DXIL when __spirv__ is absent.
find_program(NEXUS_DXC_SPIRV NAMES dxc HINTS "$ENV{VULKAN_SDK}/Bin" NO_DEFAULT_PATH)
if(NOT NEXUS_DXC_SPIRV)
  message(FATAL_ERROR "the Vulkan SDK's dxc.exe (VULKAN_SDK/Bin) was not found: it compiles Nexus's SPIR-V shaders")
endif()
set(NEXUS_SPIRV_FLAGS -nologo -spirv -HV 2021 -T cs_6_0 -E main -O3 -WX -fspv-target-env=vulkan1.1
    -fvk-t-shift 0 0 -fvk-u-shift 16 0 -fvk-b-shift 32 0)
# One SPIR-V header: g_<name> from shaders/<source>.hlsl with the given -D options (a storage image's format is NEXUS_VK_TARGET_FORMAT, a string).
function(nexus_add_spirv name source)
  set(header "${NEXUS_SHADER_OUTPUT}/${name}.h")
  add_custom_command(
    OUTPUT "${header}"
    COMMAND "${NEXUS_DXC_SPIRV}" ${NEXUS_SPIRV_FLAGS} ${ARGN} -Fh "${header}" -Vn g_${name} "${CMAKE_SOURCE_DIR}/shaders/${source}.hlsl"
    DEPENDS "${CMAKE_SOURCE_DIR}/shaders/${source}.hlsl" "${CMAKE_SOURCE_DIR}/shaders/vk_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/color_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/change_common.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/decode_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/foveation.hlsli" "${CMAKE_SOURCE_DIR}/shaders/hud_common.hlsli" "${CMAKE_SOURCE_DIR}/shaders/foreground.hlsli"
            "${CMAKE_SOURCE_DIR}/shaders/look_common.hlsli" "${CMAKE_SOURCE_DIR}/src/color/shader_values.h"
    COMMENT "dxc (SPIR-V) ${name}"
    VERBATIM)
  set(NEXUS_SHADER_HEADERS ${NEXUS_SHADER_HEADERS} "${header}" PARENT_SCOPE)
endfunction()
nexus_add_spirv(encode_vk_sampled encode_cs)
nexus_add_spirv(decode_vk_presr decode_cs "-DNEXUS_VK_TARGET_FORMAT=\"rgba16f\"")
nexus_add_spirv(motion_vk motion_cs)
# The look stage's three passes, for the Vulkan DLSS placements.
nexus_add_spirv(look_pyramid_vk look_pyramid_cs)
nexus_add_spirv(look_stabilize_vk look_stabilize_cs)
nexus_add_spirv(look_shape_vk look_shape_cs)
nexus_add_spirv(resolve_vk resolve_cs)
# The exposure meter (sampled for Before upscaling, one per output format for After DLSS).
nexus_add_spirv(meter_vk_sampled meter_cs)
# Keep faces: the twin's recombination and the later passes' protection.
nexus_add_spirv(faces_vk faces_cs)
# HUD-less: the Vulkan composer's pass, one per storage format it writes (BGRA8 back buffers go through rgba8 with the channels swapped).
foreach(format IN ITEMS rgba8 rgb10a2 rgba16f)
  nexus_add_spirv(hud_compose_vk_${format} hud_compose_cs "-DNEXUS_VK_TARGET_FORMAT=\"${format}\"")
endforeach()
foreach(format IN ITEMS rgba16f r11g11b10f rgba8 rgb10a2 rgba32f)
  nexus_add_spirv(encode_vk_${format} encode_cs -DNEXUS_VK_SOURCE_STORAGE=1 "-DNEXUS_VK_TARGET_FORMAT=\"${format}\"")
  nexus_add_spirv(decode_vk_${format} decode_cs -DNEXUS_VK_SOURCE_STORAGE=1 "-DNEXUS_VK_TARGET_FORMAT=\"${format}\"")
  nexus_add_spirv(meter_vk_${format} meter_cs -DNEXUS_VK_SOURCE_STORAGE=1 "-DNEXUS_VK_TARGET_FORMAT=\"${format}\"")
endforeach()

add_library(nexus_color STATIC
  src/color/encoding.cpp
  src/color/color_pipeline.cpp
  src/color/vk_color_pipeline.cpp
  src/color/hud_composer_d3d12.cpp
  src/color/hud_gpu_timing_d3d12.cpp
  src/look/look_math.cpp
  ${NEXUS_SHADER_HEADERS})
target_include_directories(nexus_color PRIVATE "${NEXUS_SHADER_OUTPUT}")
target_link_libraries(nexus_color PUBLIC nexus_nr)

add_library(nexus_sources STATIC
  src/sources/work_size.cpp
  src/sources/nr_pipeline.cpp
  src/sources/present_source.cpp
  src/sources/after_dlss_source.cpp
  src/sources/pre_sr_source.cpp
  src/sources/vk_nr_pipeline.cpp
  src/sources/look_plan.cpp
  src/sources/auto_exposure.cpp)
target_link_libraries(nexus_sources PUBLIC nexus_color nexus_ngx_hooks nexus_state)

add_library(nexus_state STATIC
  src/state/compute_shadow.cpp)
target_include_directories(nexus_state PUBLIC "${CMAKE_SOURCE_DIR}/src")

add_library(nexus_ui STATIC
  src/ui/localization.cpp
  src/ui/settings.cpp
  src/ui/settings_schema.cpp
  src/ui/controls_coalescer.cpp
  src/ui/status_text.cpp)
target_link_libraries(nexus_ui PUBLIC nexus_color)

add_library(nexus_smooth_motion STATIC src/smooth_motion/runtime.cpp)
target_include_directories(nexus_smooth_motion PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_include_directories(nexus_smooth_motion SYSTEM PRIVATE "${NEXUS_VULKAN_INCLUDE}")
target_link_libraries(nexus_smooth_motion PRIVATE bcrypt nexus_minhook nexus_minhook_once)
add_executable(nexus_smooth_motion_vk EXCLUDE_FROM_ALL tools/smooth_motion_vulkan.cpp)
set(NEXUS_SM_FIXTURE_SPIRV "${NEXUS_SHADER_OUTPUT}/smooth_motion_fixture.h")
add_custom_command(OUTPUT "${NEXUS_SM_FIXTURE_SPIRV}"
  COMMAND "${NEXUS_DXC_SPIRV}" -nologo -spirv -T cs_6_0 -E main -O3 -fspv-target-env=vulkan1.1
    -Fh "${NEXUS_SM_FIXTURE_SPIRV}" -Vn g_smooth_motion_fixture "${CMAKE_SOURCE_DIR}/shaders/smooth_motion_fixture.hlsl"
  DEPENDS shaders/smooth_motion_fixture.hlsl VERBATIM)
target_sources(nexus_smooth_motion_vk PRIVATE "${NEXUS_SM_FIXTURE_SPIRV}")
target_include_directories(nexus_smooth_motion_vk PRIVATE "${NEXUS_SHADER_OUTPUT}")
target_link_libraries(nexus_smooth_motion_vk PRIVATE nexus_smooth_motion nexus_minhook user32)
target_include_directories(nexus_smooth_motion_vk SYSTEM PRIVATE "${NEXUS_VULKAN_INCLUDE}")
target_compile_definitions(nexus_smooth_motion_vk PRIVATE VK_NO_PROTOTYPES VK_USE_PLATFORM_WIN32_KHR)
add_executable(nexus_smooth_motion_dx11 EXCLUDE_FROM_ALL tools/smooth_motion_dx11.cpp)
target_link_libraries(nexus_smooth_motion_dx11 PRIVATE nexus_smooth_motion nexus_minhook d3d11 dxgi d3dcompiler user32)
add_executable(nexus_smooth_motion_dx12 EXCLUDE_FROM_ALL tools/smooth_motion_dx12.cpp)
target_link_libraries(nexus_smooth_motion_dx12 PRIVATE nexus_smooth_motion nexus_minhook d3d12 dxgi d3dcompiler user32)

add_executable(nexus_smooth_motion_runtime_regression EXCLUDE_FROM_ALL tools/smooth_motion_runtime_regression.cpp)
target_link_libraries(nexus_smooth_motion_runtime_regression PRIVATE nexus_smooth_motion nexus_minhook)
target_include_directories(nexus_smooth_motion_runtime_regression SYSTEM PRIVATE "${NEXUS_VULKAN_INCLUDE}")

add_library(nexus_addon_core STATIC
  src/addon/frame_trigger.cpp
  src/addon/device_context.cpp
  src/addon/frame_config.cpp
  src/addon/before_fg_decision.cpp
  src/addon/fg_input.cpp
  src/addon/hud_tags.cpp
  src/addon/hud_frame.cpp
  src/addon/before_fg_report.cpp
  src/addon/hud_present_d3d12.cpp
  src/addon/placement.cpp
  src/addon/vk_route.cpp
  src/addon/chain_plan.cpp
  src/addon/nr_claim.cpp
  src/addon/environment.cpp
  src/addon/swapchain_selector.cpp
  src/addon/dlss_settings.cpp
  src/addon/dlss_swap.cpp
  src/addon/dlss_ratio.cpp
  src/addon/nvapi_ids.cpp
  src/addon/fg_preset.cpp
  src/addon/frame_rate.cpp
  src/addon/sl_fg_hooks.cpp
  src/addon/streamline_present.cpp
  src/addon/streamline_early.cpp
  src/fg_host/streamline_sr.cpp
  src/addon/sl_nr_hooks.cpp
  src/addon/reflex_override.cpp
  src/addon/native_color_allocation.cpp
  src/addon/nvfp4_hook.cpp
  src/addon/reshade_version.cpp
  src/addon/ngx_bridge.cpp
  src/addon/d3d11_identity.cpp
  src/addon/dlss_summary.cpp
  src/addon/removal_latch.cpp
  src/addon/launchpad_link.cpp
  src/addon/nr_heartbeat.cpp
  src/addon/dred.cpp)
# The official sl::/NV_ structures, for the two files that speak those ABIs (SlFgHooks and
# ReflexOverride); /external:W0 keeps the SDK headers' own warnings out of the build.
target_include_directories(nexus_addon_core SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}" "${NEXUS_NVAPI_INCLUDE}")
target_link_libraries(nexus_addon_core PUBLIC nexus_sources nexus_ui nexus_ngx_hooks nexus_state nexus_smooth_motion bcrypt)
# The FG preset override hooks NvAPI's DRS reads with the shared MinHook (fg_preset.cpp); the FG
# multiplier hooks (sl_fg_hooks.cpp) and the Reflex override (reflex_override.cpp) hook Streamline's
# slGetFeatureFunction and NvAPI_D3D_SetSleepMode/Sleep the same way. sl_fg_hooks.cpp reads module file
# versions (Dynamic MFG's release-stack allowlist), which needs version.lib.
target_link_libraries(nexus_addon_core PRIVATE nexus_minhook nexus_minhook_once version)
# The Vulkan side's log and pending marker (nr::Log, addon::WriteLatchMarker) come from here in the 64-bit half.
target_link_libraries(nexus_vk PUBLIC nexus_addon_core)
# Native Vulkan NR's device functions and completion (on nr::Timeline), the 64-bit half only. The native context of the DLSS
# placements (addon::VkDlssContext, ReShade-free), which sits on both and on the add-on core.
# Native NR at Present's own command buffers on the effect queue (vk::CommandRing).
target_sources(nexus_vk PRIVATE src/vk/nr_functions.cpp src/vk/nr_timeline.cpp src/vk/command_ring.cpp src/vk/present_relay_host.cpp src/addon/vk_dlss_context.cpp
                                 src/color/hud_composer_vk.cpp)
target_include_directories(nexus_vk PRIVATE "${NEXUS_SHADER_OUTPUT}")  # the HUD-less composer's SPIR-V headers (made with nexus_color)

# The D3D11 bridge. ReShade-free.
# The D3D10 bridge uses it and the same link libraries.
# D3D12Side (its D3D12 half, which the 32-bit helper's transports sit on too) and RecordNr (the recorder both
# bridges and the helper run).
# KeyedRelay (the D3D10 bridge's relay and keyed-mutex hand-offs, which the 32-bit D3D10 client shares).
# VkBridge (a Vulkan game device's NR, in-process), on src/vk/.
# GlBridge (an OpenGL context's NR, in-process), on src/gl/.
# The Direct3D 11 bridge's mid-frame DLSS hand-off and the Present ring (d3d11_dlss.cpp).
# The XMX mode's own library: the ported model (shader/model catalog ports and the XeLL/XeFG
# frame-count unlock), the generator that drives XeFG's context, and the hook on nvngx_dlssg.dll.
# It links ReShade-free, like the other game-side halves.
add_library(nexus_xmx STATIC
  src/xmx/host.cpp
  src/xmx/model.cpp
  src/xmx/hook.cpp
  src/xmx/vendor/runtime_payload.cpp
  src/xmx/vendor/host_unlock.cpp
  src/xmx/vendor/cuda/cuda_route.cpp)
target_include_directories(nexus_xmx PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_include_directories(nexus_xmx SYSTEM PUBLIC "${NEXUS_XESS_INCLUDE}/xess_fg" "${NEXUS_XESS_INCLUDE}/xell"
  "${NEXUS_XMX_INPUTS}")
# The generated payload headers include "runtime_payload.h" by bare name.
target_include_directories(nexus_xmx PUBLIC "${CMAKE_SOURCE_DIR}/src/xmx/vendor")
target_link_libraries(nexus_xmx PUBLIC nexus_nr PRIVATE nexus_minhook_once bcrypt d3d12 dxgi)
# The header consumers must wait for resource generation. The .rc files are linked on the add-on.
set_source_files_properties(src/xmx/vendor/runtime_payload.cpp src/xmx/vendor/cuda/cuda_route.cpp
  src/xmx/hook.cpp tools/native_nr_regression.cpp tools/xmx_pipeline_benchmark.cpp
  PROPERTIES OBJECT_DEPENDS "${NEXUS_XMX_RESOURCES}")


add_library(nexus_bridge STATIC
  src/bridge/bridge_sequence.cpp
  src/bridge/d3d12_side.cpp
  src/bridge/record_nr.cpp
  src/bridge/keyed_relay.cpp
  src/bridge/d3d11_bridge.cpp
  src/bridge/d3d11_dlss.cpp
  src/bridge/d3d10_bridge.cpp
  src/bridge/vk_bridge.cpp
  src/bridge/gl_bridge.cpp)
target_link_libraries(nexus_bridge PUBLIC nexus_addon_core nexus_vk nexus_gl d3d11 d3d12 dxgi)

# Clients compile in both halves. The x64 add-on uses the helper for Direct3D 9 and for Vulkan's helper route.
# Direct3D 10, Direct3D 11, OpenGL and Direct3D 12 clients are compiled here but selected only by the x86 front.
add_library(nexus_client STATIC
  src/client/remote_nr.cpp
  src/client/d3d9_client.cpp
  src/client/d3d10_client.cpp
  src/client/d3d11_client.cpp
  src/client/d3d12_client.cpp
  src/client/vk_client.cpp
  src/client/gl_client.cpp)
target_link_libraries(nexus_client PUBLIC nexus_ipc nexus_bridge nexus_vk nexus_gl d3d9 d3d11 dxgi)

# Localized MSVC /showIncludes can miss header dependencies. Keep both sides
# of the by-value TakeResult boundary in sync even on incremental builds.
set_property(SOURCE src/addon.cpp src/addon/before_fg_dx12.cpp src/addon/before_fg_vk.cpp
  src/addon/hud_tags.cpp src/addon/hud_frame.cpp src/addon/hud_present_d3d12.cpp
  src/addon/before_fg_report.cpp src/addon/fg_input.cpp src/addon/ngx_bridge.cpp
  src/addon/streamline_present.cpp tools/hud_present_regression.cpp APPEND PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/addon/hud_tags.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/addon/hud_copy_scope.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/addon/fg_input.hpp")
add_library(nexus_addon SHARED
  src/addon.cpp
  src/addon/host_common.cpp
  src/addon/before_fg_device.cpp
  src/addon/e2e_harness.cpp
  src/addon/before_fg_dx12.cpp
  src/addon/before_fg_vk.cpp
  src/addon/helper_front.cpp
  src/addon/live_facts.cpp
  src/addon/log_bridge.cpp
  src/addon/reshade_config_store.cpp
  src/addon/panel_renderer.cpp
  src/addon/command_list_tracker.cpp
  src/addon/swapchain_usage.cpp
  src/addon/reshade_vk_host.cpp
  src/addon/reshade_gl_host.cpp
  src/addon/reshade_d3d12_host.cpp
  # The XMX payload's RCDATA. A static library's resource members carry no symbol, so the linker
  # would drop them; they live on the add-on itself, which is also where they are read from.
  ${NEXUS_XMX_RESOURCES})
set_target_properties(nexus_addon PROPERTIES OUTPUT_NAME "XY-Nexus" SUFFIX ".addon64")
target_include_directories(nexus_addon SYSTEM PRIVATE "${NEXUS_RESHADE_INCLUDE}" "${NEXUS_IMGUI_INCLUDE}" "${NEXUS_SL_INCLUDE}")
target_include_directories(nexus_addon PRIVATE "${NEXUS_GENERATED}")
target_compile_definitions(nexus_addon PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS NEXUS_VERSION_TEXT="${PROJECT_VERSION}")
# The XMX mode rides in the 64-bit add-on: its hook and generator are D3D12-only, like the NGX hooks.
target_link_libraries(nexus_addon PRIVATE nexus_addon_core nexus_bridge nexus_client nexus_vk nexus_gl nexus_xmx nexus_panel d3d9)
add_dependencies(nexus_addon nexus_build_id)

else()

# The 32-bit add-on's own code. No NGX include path, no shaders, no D3D12 pipeline.
add_library(nexus_ui32 STATIC
  src/sources/work_size.cpp
  src/nr/log.cpp src/nr/process_modules.cpp src/color/encoding.cpp src/look/look_math.cpp
  src/ui/localization.cpp src/ui/settings.cpp src/ui/settings_schema.cpp src/ui/controls_coalescer.cpp src/ui/status_text.cpp
  src/addon/frame_trigger.cpp src/addon/swapchain_selector.cpp src/addon/launchpad_link.cpp
  src/addon/nr_claim.cpp src/addon/reshade_version.cpp src/addon/environment.cpp src/addon/removal_latch.cpp)
target_include_directories(nexus_ui32 PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(nexus_ui32 PUBLIC dxgi bcrypt version)
# The Vulkan side's log and pending marker come from here in the 32-bit half.
target_link_libraries(nexus_vk PUBLIC nexus_ui32)
add_library(nexus_bridge_sequence STATIC src/bridge/bridge_sequence.cpp)
target_include_directories(nexus_bridge_sequence PUBLIC "${CMAKE_SOURCE_DIR}/src")

endif()

# The control block, the settings text and the launcher, in both halves. The 32-bit add-on and the
# 32-bit tests start the helper with the launcher; the helper maps the block and reads the text.
add_library(nexus_ipc STATIC
  src/ipc/control_block.cpp
  src/ipc/settings_text.cpp
  src/ipc/helper_launcher.cpp)
target_include_directories(nexus_ipc PUBLIC "${CMAKE_SOURCE_DIR}/src")
if(NEXUS_ARCH STREQUAL "x64")
  target_link_libraries(nexus_ipc PUBLIC nexus_ui)
else()
  target_link_libraries(nexus_ipc PUBLIC nexus_ui32)
endif()

if(NEXUS_ARCH STREQUAL "x86")

# The 32-bit add-on's link to the helper and its D3D9 and D3D11 clients. ReShade-free (native
# pointers only), so the x86 GPU tests drive them exactly as XY-Nexus.addon32 does. The x64 half builds them too (above).
# The Direct3D 10 client, on the relay (KeyedRelay, ReShade-free too).
# gl_client.cpp (on src/gl/) and d3d12_client.cpp. Nothing here links d3d12.lib or opengl32.lib: the Direct3D 12 client makes only COM calls on the game's
# own device, and every GL function is resolved at run time.
add_library(nexus_client STATIC
  src/client/remote_nr.cpp
  src/client/d3d9_client.cpp
  src/client/d3d10_client.cpp
  src/client/d3d11_client.cpp
  src/client/d3d12_client.cpp
  src/client/vk_client.cpp
  src/client/gl_client.cpp
  src/bridge/keyed_relay.cpp)
target_link_libraries(nexus_client PUBLIC nexus_ipc nexus_bridge_sequence nexus_ui32 nexus_vk nexus_gl d3d9 d3d10_1 d3d11 dxgi)

# XY-Nexus.addon32 hosts ReShade events, settings, the panel and HelperFront clients.
# The x64 add-on also uses HelperFront for Direct3D 9 and Vulkan helper devices.
# The x86 add-on contains no NGX code; NR runs in the neighbouring XY-Nexus-helper64.exe.
add_library(nexus_addon32 SHARED
  src/addon32.cpp
  src/addon/host_common.cpp
  src/addon/helper_front.cpp
  src/addon/live_facts.cpp
  src/addon/log_bridge.cpp
  src/addon/reshade_config_store.cpp
  src/addon/panel_renderer.cpp
  src/addon/swapchain_usage.cpp
  src/addon/reshade_vk_host.cpp
  src/addon/reshade_gl_host.cpp
  src/addon/reshade_d3d12_host.cpp)
set_target_properties(nexus_addon32 PROPERTIES OUTPUT_NAME "XY-Nexus" SUFFIX ".addon32")
target_include_directories(nexus_addon32 SYSTEM PRIVATE "${NEXUS_RESHADE_INCLUDE}" "${NEXUS_IMGUI_INCLUDE}")
target_include_directories(nexus_addon32 PRIVATE "${NEXUS_GENERATED}")
target_compile_definitions(nexus_addon32 PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS NEXUS_VERSION_TEXT="${PROJECT_VERSION}")
target_link_libraries(nexus_addon32 PRIVATE nexus_client nexus_vk nexus_gl nexus_panel delayimp)
# D3D11CreateDevice, the only d3d11.dll import, runs for a Direct3D 10 game's relay alone. Delay-loaded, so a
# Direct3D 9 game never maps d3d11.dll for Nexus's sake.
target_link_options(nexus_addon32 PRIVATE /DELAYLOAD:d3d11.dll)
add_dependencies(nexus_addon32 nexus_build_id)

# The 32-bit GPU smokes (tests/x86), against the x64 half's helper test build.
if(NEXUS_WITH_TESTS AND EXISTS "${CMAKE_SOURCE_DIR}/tests/x86/CMakeLists.txt")
  enable_testing()
  add_subdirectory(tests/x86)
endif()

endif()

if(NEXUS_ARCH STREQUAL "x64")

# The 64-bit NR helper, DeviceContext on D3D12Side; no UI, no window (a WIN32 executable). The
# test build swaps NVIDIA's runtime for testing::IdentityHost (NEXUS_HELPER_IDENTITY_NR); it never ships.
set(NEXUS_HELPER_SOURCES src/helper/main.cpp src/helper/helper.cpp src/helper/transports.cpp)
add_executable(nexus_deploy_features_regression EXCLUDE_FROM_ALL tools/deploy_features_regression.cpp)
add_executable(nexus_streamline_sr_regression EXCLUDE_FROM_ALL tools/streamline_sr_regression.cpp)
target_include_directories(nexus_streamline_sr_regression SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}")
target_link_libraries(nexus_streamline_sr_regression PRIVATE nexus_addon_core)
add_executable(nexus_streamline_sr_capture_regression EXCLUDE_FROM_ALL tools/streamline_sr_capture_regression.cpp)
# This test includes the implementation directly. Localized /showIncludes can miss it.
set_property(SOURCE tools/streamline_sr_capture_regression.cpp APPEND PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/fg_host/streamline_sr.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/fg_host/streamline_sr.hpp")
target_include_directories(nexus_streamline_sr_capture_regression SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}")
target_link_libraries(nexus_streamline_sr_capture_regression PRIVATE nexus_addon_core)
add_executable(nexus_streamline_sr_smoke EXCLUDE_FROM_ALL tools/streamline_sr_smoke.cpp ${NEXUS_XMX_RESOURCES})
target_include_directories(nexus_streamline_sr_smoke SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}")
target_link_libraries(nexus_streamline_sr_smoke PRIVATE nexus_addon_core nexus_xmx nexus_minhook nexus_minhook_once d3d12 dxgi user32)
target_link_libraries(nexus_deploy_features_regression PRIVATE nexus_bridge)
add_executable(nexus_profiles_regression EXCLUDE_FROM_ALL tools/profiles_regression.cpp)
target_link_libraries(nexus_profiles_regression PRIVATE nexus_panel nexus_ui)
add_executable(nexus_panel_smoke EXCLUDE_FROM_ALL tools/panel_smoke.cpp)
target_include_directories(nexus_panel_smoke SYSTEM PRIVATE "${NEXUS_IMGUI_INCLUDE}")
target_compile_definitions(nexus_panel_smoke PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(nexus_panel_smoke PRIVATE nexus_panel nexus_addon_core)
add_executable(nexus_nr_regression EXCLUDE_FROM_ALL tools/nr_regression.cpp src/color/reference.cpp)
target_link_libraries(nexus_nr_regression PRIVATE nexus_sources)
add_executable(nexus_vk_nr_regression EXCLUDE_FROM_ALL tools/vk_nr_regression.cpp src/color/reference.cpp)
target_link_libraries(nexus_vk_nr_regression PRIVATE nexus_sources nexus_vk)
add_executable(nexus_native_nr_regression EXCLUDE_FROM_ALL tools/native_nr_regression.cpp)
target_include_directories(nexus_native_nr_regression SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}")
target_compile_definitions(nexus_native_nr_regression PRIVATE VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(nexus_native_nr_regression PRIVATE nexus_addon_core nexus_xmx nexus_minhook nexus_minhook_once version)
add_executable(nexus_xmx_cuda_regression EXCLUDE_FROM_ALL tools/xmx_cuda_regression.cpp)
target_include_directories(nexus_xmx_cuda_regression PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_include_directories(nexus_xmx_cuda_regression SYSTEM PRIVATE "${NEXUS_NGX_INCLUDE}")
target_link_libraries(nexus_xmx_cuda_regression PRIVATE d3d12 dxgi bcrypt)
add_executable(nexus_xmx_pipeline_benchmark EXCLUDE_FROM_ALL tools/xmx_pipeline_benchmark.cpp ${NEXUS_XMX_RESOURCES})
target_link_libraries(nexus_xmx_pipeline_benchmark PRIVATE nexus_xmx)
# Optional local pre-change snapshot for controlled comparisons; never needed by a release build.
set(NEXUS_XMX_BASELINE_HEADER "" CACHE FILEPATH "Optional pre-change generator header for XeFG benchmarking")
if(NEXUS_XMX_BASELINE_HEADER)
  add_executable(nexus_xmx_pipeline_baseline EXCLUDE_FROM_ALL tools/xmx_pipeline_benchmark.cpp ${NEXUS_XMX_RESOURCES})
  target_compile_definitions(nexus_xmx_pipeline_baseline PRIVATE NEXUS_XMX_BASELINE_HEADER="${NEXUS_XMX_BASELINE_HEADER}")
  target_link_libraries(nexus_xmx_pipeline_baseline PRIVATE nexus_xmx)
endif()
add_executable(nexus_hud_present_regression EXCLUDE_FROM_ALL tools/hud_present_regression.cpp src/addon/before_fg_device.cpp)
target_include_directories(nexus_hud_present_regression SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}" "${NEXUS_RESHADE_INCLUDE}" "${NEXUS_IMGUI_INCLUDE}")
target_compile_definitions(nexus_hud_present_regression PRIVATE ImTextureID=ImU64 IMGUI_DISABLE_OBSOLETE_FUNCTIONS VK_USE_PLATFORM_WIN32_KHR)
target_link_libraries(nexus_hud_present_regression PRIVATE nexus_addon_core)
add_executable(nexus_fg_hud_inputs_regression EXCLUDE_FROM_ALL tools/fg_hud_inputs_regression.cpp)
set_property(SOURCE tools/fg_hud_inputs_regression.cpp APPEND PROPERTY OBJECT_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/src/addon/sl_fg_hooks.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/addon/sl_fg_hooks.hpp")
target_include_directories(nexus_fg_hud_inputs_regression SYSTEM PRIVATE "${NEXUS_SL_INCLUDE}" "${NEXUS_NVAPI_INCLUDE}")
target_link_libraries(nexus_fg_hud_inputs_regression PRIVATE nexus_addon_core nexus_ipc nexus_minhook nexus_minhook_once version)
add_executable(nexus_reflex_limiter_regression EXCLUDE_FROM_ALL tools/reflex_limiter_regression.cpp)
target_include_directories(nexus_reflex_limiter_regression SYSTEM PRIVATE "${NEXUS_NVAPI_INCLUDE}")
target_link_libraries(nexus_reflex_limiter_regression PRIVATE nexus_addon_core nexus_minhook nexus_minhook_once d3d11 d3d12)
add_executable(nexus_dlss_ratio_regression EXCLUDE_FROM_ALL tools/dlss_ratio_regression.cpp)
target_link_libraries(nexus_dlss_ratio_regression PRIVATE nexus_addon_core)
add_executable(nexus_dlss_swap_regression EXCLUDE_FROM_ALL tools/dlss_swap_regression.cpp)
target_link_libraries(nexus_dlss_swap_regression PRIVATE nexus_addon_core)
add_executable(nexus_nvfp4_scratch_regression EXCLUDE_FROM_ALL tools/nvfp4_scratch_regression.cpp)
target_include_directories(nexus_nvfp4_scratch_regression SYSTEM PRIVATE "${NEXUS_NVAPI_INCLUDE}")
target_link_libraries(nexus_nvfp4_scratch_regression PRIVATE nexus_nr)
add_executable(nexus_nvfp4_failure_regression EXCLUDE_FROM_ALL tools/nvfp4_failure_regression.cpp)
target_include_directories(nexus_nvfp4_failure_regression SYSTEM PRIVATE "${NEXUS_NVAPI_INCLUDE}")
target_link_libraries(nexus_nvfp4_failure_regression PRIVATE nexus_bridge)
add_executable(nexus_helper64 WIN32 ${NEXUS_HELPER_SOURCES})
set_target_properties(nexus_helper64 PROPERTIES OUTPUT_NAME "XY-Nexus-helper64")
target_include_directories(nexus_helper64 PRIVATE "${NEXUS_GENERATED}")
target_link_libraries(nexus_helper64 PRIVATE nexus_bridge nexus_ipc)
add_dependencies(nexus_helper64 nexus_build_id)

if(NEXUS_WITH_TESTS)
add_executable(nexus_helper64_test WIN32 ${NEXUS_HELPER_SOURCES})
set_target_properties(nexus_helper64_test PROPERTIES OUTPUT_NAME "nexus-helper64-test")
target_include_directories(nexus_helper64_test PRIVATE "${NEXUS_GENERATED}")
target_compile_definitions(nexus_helper64_test PRIVATE NEXUS_HELPER_IDENTITY_NR)
target_link_libraries(nexus_helper64_test PRIVATE nexus_bridge nexus_ipc nexus_testing)
add_dependencies(nexus_helper64_test nexus_build_id)

enable_testing()
add_subdirectory(tests)
if(EXISTS "${CMAKE_SOURCE_DIR}/tools/CMakeLists.txt")
  add_subdirectory(tools)
endif()
endif()

endif()
