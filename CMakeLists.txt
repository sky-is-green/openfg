cmake_minimum_required(VERSION 3.20)

project(openfg
  DESCRIPTION "Open frame generation for Linux"
  LANGUAGES C CXX)

set(OPENFG_VERSION "0.2.0")

option(OPENFG_INSTALL_GUI
  "Install the optional Python GUI files, launchers and desktop entries" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-O3 -DNDEBUG -Wall -Wextra)

include_directories(SYSTEM "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty")

find_program(GLSLC_EXECUTABLE NAMES glslc REQUIRED)
find_program(GLSLANG_EXECUTABLE NAMES glslangValidator glslang REQUIRED)

set(SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
set(SHADER_BIN "${CMAKE_CURRENT_BINARY_DIR}/openfg-shaders")
file(GLOB SHADER_FILES CONFIGURE_DEPENDS
  "${SHADER_SRC}/*.comp"
  "${SHADER_SRC}/*.vert"
  "${SHADER_SRC}/*.frag")
file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS "${SHADER_SRC}/*.glsl")
file(GLOB_RECURSE SHADER_HEADERS CONFIGURE_DEPENDS "${SHADER_SRC}/*.h")

set(SHADER_SPV)
foreach(shader ${SHADER_FILES})
  get_filename_component(name "${shader}" NAME_WE)
  set(spv "${SHADER_BIN}/${name}.spv")
  add_custom_command(OUTPUT "${spv}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_BIN}"
    COMMAND "${GLSLC_EXECUTABLE}" -O -I"${SHADER_SRC}" -o "${spv}" "${shader}"
    DEPENDS "${shader}" ${SHADER_INCLUDES} ${SHADER_HEADERS}
    COMMENT "glslc ${name}.comp")
  list(APPEND SHADER_SPV "${spv}")
endforeach()

# FidelityFX Optical Flow passes. The SDK ships these as GLSL with include
# directives and subgroup intrinsics, so they are compiled with glslang.
set(FFX_SRC "${SHADER_SRC}/ffx")
file(GLOB_RECURSE FFX_HEADERS CONFIGURE_DEPENDS "${FFX_SRC}/*.h")
set(FFX_PASSES
  "ffx_prepare_luma:${FFX_SRC}/passes/ffx_opticalflow_prepare_luma_pass.glsl"
  "ffx_luminance_pyramid:${FFX_SRC}/passes/ffx_opticalflow_compute_luminance_pyramid_pass.glsl"
  "ffx_search:${FFX_SRC}/passes/ffx_opticalflow_compute_optical_flow_advanced_pass_v5.glsl"
  "ffx_search_int16:${FFX_SRC}/passes/ffx_opticalflow_compute_optical_flow_advanced_pass_v5.glsl:-DAFMF_SAD_INT16=1"
  "ffx_filter:${FFX_SRC}/passes/ffx_opticalflow_filter_optical_flow_pass_v5.glsl"
  "ffx_scale:${FFX_SRC}/passes/ffx_opticalflow_scale_optical_flow_advanced_pass_v5.glsl"
  "ffx_scd_histogram:${FFX_SRC}/passes/ffx_opticalflow_generate_scd_histogram_pass.glsl"
  "ffx_scd_divergence:${FFX_SRC}/passes/ffx_opticalflow_compute_scd_divergence_pass.glsl")
foreach(pass ${FFX_PASSES})
  string(REPLACE ":" ";" fields "${pass}")
  list(GET fields 0 name)
  list(GET fields 1 source)
  list(LENGTH fields field_count)
  set(extra_define "")
  if(field_count GREATER 2)
    list(GET fields 2 extra_define)
  endif()
  set(spv "${SHADER_BIN}/${name}.spv")
  add_custom_command(OUTPUT "${spv}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${SHADER_BIN}"
    COMMAND "${GLSLANG_EXECUTABLE}" -V --target-env vulkan1.1 -S comp
            -DFFX_GPU=1 -DFFX_GLSL=1 -DFFX_OPTICALFLOW_OPTION_HDR_COLOR_INPUT=0
            ${extra_define}
            "-I${FFX_SRC}" -o "${spv}" "${source}"
    DEPENDS "${source}" ${FFX_HEADERS}
    COMMENT "glslang ${name}")
  list(APPEND SHADER_SPV "${spv}")
endforeach()

set(EMBED_CPP "${CMAKE_CURRENT_BINARY_DIR}/openfg_shaders_embedded.cpp")
add_custom_command(OUTPUT "${EMBED_CPP}"
  COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_openfg_shaders.py"
          "${EMBED_CPP}" ${SHADER_SPV}
  DEPENDS ${SHADER_SPV} "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_openfg_shaders.py"
  COMMENT "Embedding openfg shaders")

add_library(openfg-config STATIC
  "src/config/config.cpp"
  "src/config/theme.cpp"
  "src/plugin/plugin_registry.cpp")
target_include_directories(openfg-config PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(openfg-config PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(openfg-control STATIC
  "src/control/control.cpp")
target_include_directories(openfg-control PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(openfg-control PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(openfg-benchmark STATIC
  "src/layer/benchmark.cpp")
target_include_directories(openfg-benchmark PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(openfg-benchmark PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(openfg-pacing STATIC
  "src/layer/pacing.cpp")
target_include_directories(openfg-pacing PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(openfg-pacing PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(vkutil STATIC
  "src/vkutil/vkutil.cpp")
target_include_directories(vkutil PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_library(openfg STATIC
  "src/openfg/openfg.cpp"
  "src/openfg/openfg_backend.cpp"
  "${EMBED_CPP}")
target_include_directories(openfg PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(openfg PRIVATE vkutil)
set_target_properties(vkutil openfg PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(fg-lab
  "tools/fg-lab/main.cpp")
target_include_directories(fg-lab PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(fg-lab PRIVATE openfg vkutil)

add_executable(fg-cross-lab
  "tools/fg-cross-lab/main.cpp")
target_include_directories(fg-cross-lab PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(fg-cross-lab PRIVATE openfg vkutil)

add_executable(scaler-gpu
  "tools/scaler-gpu/main.cpp"
  "src/scaler/upscale/fsr1_constants.cpp")
target_include_directories(scaler-gpu PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
target_link_libraries(scaler-gpu PRIVATE openfg vkutil)
set_source_files_properties("src/scaler/upscale/fsr1_constants.cpp"
  PROPERTIES COMPILE_OPTIONS
  "-Wno-unused-function;-Wno-ignored-qualifiers")

add_executable(openfg-cli
  "tools/openfg-cli/main.cpp")
target_compile_definitions(openfg-cli PRIVATE
  OPENFG_VERSION="${OPENFG_VERSION}")
target_link_libraries(openfg-cli PRIVATE openfg-config openfg-control)

add_executable(openfg-gate-test
  "tools/gate-test/main.cpp"
  "src/scaler/gate/gate_features.cpp"
  "src/scaler/gate/gate_model.cpp"
  "src/scaler/vulkan.cpp")
target_include_directories(openfg-gate-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
target_link_libraries(openfg-gate-test PRIVATE openfg vkutil openfg-config)

enable_testing()
add_executable(openfg-config-test "tests/config_test.cpp")
target_link_libraries(openfg-config-test PRIVATE openfg-config)
add_test(NAME config COMMAND openfg-config-test)

add_library(example-upscaler-plugin SHARED
  "examples/example.upscaler/upscaler.c")
target_include_directories(example-upscaler-plugin PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(example-upscaler-plugin PROPERTIES
  OUTPUT_NAME "openfg_example_upscaler")

add_library(example-generator-plugin SHARED
  "examples/example.generator/plugin.cpp")
target_include_directories(example-generator-plugin PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg")
target_link_libraries(example-generator-plugin PRIVATE openfg vkutil)
set_target_properties(example-generator-plugin PROPERTIES
  OUTPUT_NAME "openfg_example_generator")

add_executable(openfg-plugin-test "tests/plugin_test.cpp")
target_link_libraries(openfg-plugin-test PRIVATE openfg-config)
add_test(NAME plugin COMMAND openfg-plugin-test)

add_executable(openfg-status-test
  "tests/status_test.cpp"
  "src/layer/status.cpp")
target_include_directories(openfg-status-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(openfg-status-test PRIVATE openfg-config)
add_test(NAME status COMMAND openfg-status-test)

add_executable(openfg-control-test "tests/control_test.cpp")
target_link_libraries(openfg-control-test PRIVATE openfg-control)
add_test(NAME control COMMAND openfg-control-test)

add_executable(openfg-gate-unit-test
  "tests/gate_unit_test.cpp"
  "src/scaler/gate/gate_model.cpp"
  "src/scaler/gate/gate_selector.cpp")
target_include_directories(openfg-gate-unit-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg")
add_test(NAME gate_unit COMMAND openfg-gate-unit-test)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME gate_vector_local
    COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_gate_vector.py"
      --root "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(gate_vector_local PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME hybrid_runtime_local
    COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_hybrid_runtime.py"
      --root "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(hybrid_runtime_local PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME hybrid_v6_local
    COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_hybrid_v6.py"
      --root "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(hybrid_v6_local PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME hybrid_v7_local
    COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_hybrid_v7.py"
      --root "${CMAKE_CURRENT_SOURCE_DIR}")
  set_tests_properties(hybrid_v7_local PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(openfg-benchmark-test "tests/benchmark_test.cpp")
target_link_libraries(openfg-benchmark-test PRIVATE openfg-benchmark)
add_test(NAME benchmark COMMAND openfg-benchmark-test)

add_executable(openfg-pacing-test "tests/pacing_test.cpp")
target_link_libraries(openfg-pacing-test PRIVATE openfg-pacing)
add_test(NAME pacing COMMAND openfg-pacing-test)

add_executable(openfg-present-mode-test "tests/present_mode_test.cpp")
target_include_directories(openfg-present-mode-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME present_mode COMMAND openfg-present-mode-test)

add_executable(openfg-overlay-test
  "tests/overlay_test.cpp"
  "src/layer/overlay.cpp")
target_include_directories(openfg-overlay-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty")
target_link_libraries(openfg-overlay-test PRIVATE openfg openfg-config vkutil)
add_test(NAME overlay COMMAND openfg-overlay-test)

add_executable(openfg-gpu-probe
  "tools/gpu-probe/main.cpp")
target_include_directories(openfg-gpu-probe PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg")
target_link_libraries(openfg-gpu-probe PRIVATE openfg vkutil)

# Headless integration/validation smoke test. It renders a short sequence on a
# VK_EXT_headless_surface swapchain with the Khronos validation layer below the
# build-tree OpenFG layer. A unique manifest name keeps an installed implicit
# OpenFG layer out of the stack; the test disables that manifest itself.
set(OPENFG_TEST_LAYER_NAME "VK_LAYER_OPENFG_frame_generation_test")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/tests/VkLayer_OPENFG_frame_generation_test.json.in"
  "${CMAKE_CURRENT_BINARY_DIR}/VkLayer_OPENFG_frame_generation_test.json"
  @ONLY)
find_library(OPENFG_VULKAN_LOADER NAMES vulkan)
if(OPENFG_VULKAN_LOADER)
  add_executable(openfg-layer-headless-test
    "tests/layer_headless_test.cpp")
  target_include_directories(openfg-layer-headless-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty")
  target_compile_definitions(openfg-layer-headless-test PRIVATE
    OPENFG_TEST_LAYER_NAME="${OPENFG_TEST_LAYER_NAME}"
    OPENFG_TEST_LAYER_DIR="${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(openfg-layer-headless-test PRIVATE
    "${OPENFG_VULKAN_LOADER}")
  add_dependencies(openfg-layer-headless-test openfg-layer)
  add_test(NAME layer_headless_srgb
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --frames 24)
  add_test(NAME layer_headless_unorm
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 0 --generator ffx --performance 1 --frames 24)
  add_test(NAME layer_headless_mailbox
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --present-mode mailbox --generator blend
            --performance 1 --frames 12)
  add_test(NAME layer_headless_governor
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --min-source-fps 1 --latency-governor 1
            --generator blend --performance 1 --frames 24)
  add_test(NAME layer_headless_ffx_fast
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --frames 16)
  add_test(NAME layer_headless_inpaint
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --frames 16)
  add_test(NAME layer_headless_paced
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --frames 20)
  add_test(NAME layer_headless_paced_3x
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --multiplier 3
            --frames 20)
  add_test(NAME layer_headless_paced_4x
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --multiplier 4
            --frames 20)
  add_test(NAME layer_headless_multihyp_ffx
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1 --frames 16)
  add_test(NAME layer_headless_multihyp_flow
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator flow --performance 0 --frames 16)
  add_test(NAME layer_headless_flow_wide
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator flow --performance 0 --frames 16)
  add_test(NAME layer_headless_flow_wide_perf
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator flow --performance 1 --frames 16)
  add_test(NAME layer_headless_flow_occlusion
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator flow --performance 0 --frames 16)
  add_test(NAME layer_headless_present_timing
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1
            --present-timing 1 --frames 16)
  add_test(NAME layer_headless_present_timing_wait2
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_layer_headless_test.sh"
            "${CMAKE_CURRENT_BINARY_DIR}"
            "$<TARGET_FILE:openfg-layer-headless-test>"
            --srgb 1 --generator ffx --performance 1
            --present-timing 1 --frames 16)
  set_tests_properties(layer_headless_srgb layer_headless_unorm
    layer_headless_mailbox layer_headless_governor layer_headless_ffx_fast
    layer_headless_inpaint layer_headless_paced layer_headless_paced_3x
    layer_headless_paced_4x layer_headless_multihyp_ffx
    layer_headless_multihyp_flow layer_headless_flow_wide
    layer_headless_flow_wide_perf layer_headless_flow_occlusion
    layer_headless_present_timing layer_headless_present_timing_wait2
    PROPERTIES SKIP_RETURN_CODE 77)
  set_tests_properties(layer_headless_ffx_fast PROPERTIES
    ENVIRONMENT "OPENFG_SAD_INT16=1;OPENFG_STATIC_BLOCK_SAD=16")
  set_tests_properties(layer_headless_inpaint PROPERTIES
    ENVIRONMENT "OPENFG_INPAINT=1")
  set_tests_properties(layer_headless_paced PROPERTIES
    ENVIRONMENT "OPENFG_PACED_PRESENT=1;OPENFG_PACED_HOLD_MS=2")
  set_tests_properties(layer_headless_paced_3x layer_headless_paced_4x
    PROPERTIES ENVIRONMENT "OPENFG_PACED_PRESENT=1;OPENFG_PACED_HOLD_MS=1")
  set_tests_properties(layer_headless_multihyp_ffx
    layer_headless_multihyp_flow PROPERTIES
    ENVIRONMENT "OPENFG_FLOW_MULTIHYP=1")
  set_tests_properties(layer_headless_flow_wide
    layer_headless_flow_wide_perf PROPERTIES
    ENVIRONMENT "OPENFG_FLOW_WIDE=1")
  set_tests_properties(layer_headless_flow_occlusion PROPERTIES
    ENVIRONMENT "OPENFG_OCCLUSION=1")
  set_tests_properties(layer_headless_present_timing_wait2 PROPERTIES
    ENVIRONMENT "OPENFG_PRESENT_API=wait2")
endif()

add_test(NAME cross_lab_pull
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_fg_cross_test.sh"
          "${CMAKE_CURRENT_BINARY_DIR}" "$<TARGET_FILE:fg-cross-lab>")
set_tests_properties(cross_lab_pull PROPERTIES SKIP_RETURN_CODE 77)

install(TARGETS fg-lab fg-cross-lab scaler-gpu openfg-cli openfg-gpu-probe
  openfg-gate-test RUNTIME DESTINATION bin)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(SDL3 QUIET IMPORTED_TARGET sdl3)
  pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)
  pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)
  pkg_check_modules(WAYLAND QUIET IMPORTED_TARGET wayland-client)
  pkg_check_modules(X11 QUIET IMPORTED_TARGET x11 xext)
  pkg_check_modules(LIBDRM QUIET IMPORTED_TARGET libdrm)
  pkg_check_modules(NCNN QUIET IMPORTED_TARGET ncnn)
endif()

add_library(openfg-scaler-core STATIC
  "src/scaler/vulkan.cpp"
  "src/scaler/gate/gate_features.cpp"
  "src/scaler/gate/gate_model.cpp"
  "src/scaler/gate/gate_selector.cpp"
  "src/scaler/upscale/easu.cpp"
  "src/scaler/upscale/hybrid.cpp"
  "src/scaler/upscale/neural.cpp"
  "src/scaler/upscale/neural_tiled.cpp"
  "src/scaler/upscale/neural_vulkan.cpp"
  "src/scaler/upscale/fsr1_constants.cpp")
target_include_directories(openfg-scaler-core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
target_link_libraries(openfg-scaler-core PUBLIC openfg vkutil)
set_target_properties(openfg-scaler-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
set_source_files_properties("src/scaler/upscale/fsr1_constants.cpp"
  PROPERTIES COMPILE_OPTIONS
  "-Wno-unused-function;-Wno-ignored-qualifiers")

option(OPENFG_BUILD_GAMESCOPE_PROTOTYPE
  "Build the parked patched-Gamescope prototype library (developer-only)" OFF)
if(OPENFG_BUILD_GAMESCOPE_PROTOTYPE)
  add_library(openfg-gamescope-upscaler SHARED
    "src/scaler/gamescope/gamescope_upscaler.cpp"
    "src/scaler/upscale/plugin_upscaler.cpp")
  target_include_directories(openfg-gamescope-upscaler PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
  target_link_libraries(openfg-gamescope-upscaler PRIVATE
    openfg-scaler-core openfg-config openfg vkutil ${CMAKE_DL_LIBS})
  set_target_properties(openfg-gamescope-upscaler PROPERTIES
    OUTPUT_NAME "openfg_gamescope_upscaler")
endif()

add_executable(openfg-scaler
  "src/scaler/main.cpp"
  "src/scaler/capture/test_pattern.cpp"
  "src/scaler/capture/raw_file.cpp"
  "src/scaler/upscale/plugin_upscaler.cpp"
  "src/scaler/present/pipeline.cpp"
  "src/scaler/present/presenter.cpp"
  "src/scaler/present/headless_presenter.cpp")
target_include_directories(openfg-scaler PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders")
target_link_libraries(openfg-scaler PRIVATE openfg-scaler-core openfg-config ${CMAKE_DL_LIBS})
if(SDL3_FOUND)
  target_sources(openfg-scaler PRIVATE
    "src/scaler/present/sdl_presenter.cpp")
  target_link_libraries(openfg-scaler PRIVATE PkgConfig::SDL3)
  target_compile_definitions(openfg-scaler PRIVATE
    OPENFG_SCALER_HAVE_SDL3=1)
  if(X11_FOUND)
    target_link_libraries(openfg-scaler PRIVATE PkgConfig::X11)
    target_compile_definitions(openfg-scaler PRIVATE
      OPENFG_SCALER_HAVE_X11=1)
  endif()
endif()
if(WAYLAND_FOUND)
  target_link_libraries(openfg-scaler PRIVATE PkgConfig::WAYLAND)
  target_compile_definitions(openfg-scaler PRIVATE
    OPENFG_SCALER_HAVE_WAYLAND=1)
endif()
if(NCNN_FOUND)
  target_sources(openfg-scaler PRIVATE
    "src/scaler/upscale/neural_ncnn.cpp"
    "src/scaler/upscale/neural_ncnn_backend.cpp")
  target_link_libraries(openfg-scaler PRIVATE PkgConfig::NCNN)
  target_compile_definitions(openfg-scaler PRIVATE
    OPENFG_SCALER_HAVE_NCNN=1)
endif()
if(PIPEWIRE_FOUND AND DBUS_FOUND)
  target_sources(openfg-scaler PRIVATE
    "src/scaler/capture/pipewire.cpp")
  target_link_libraries(openfg-scaler PRIVATE
    PkgConfig::PIPEWIRE PkgConfig::DBUS)
  target_compile_definitions(openfg-scaler PRIVATE
    OPENFG_SCALER_HAVE_PIPEWIRE=1)
  if(LIBDRM_FOUND)
    target_link_libraries(openfg-scaler PRIVATE PkgConfig::LIBDRM)
    target_compile_definitions(openfg-scaler PRIVATE
      OPENFG_SCALER_HAVE_DRM_SYNCOBJ=1)
  endif()
endif()
install(TARGETS openfg-scaler RUNTIME DESTINATION bin)

add_library(openfg-layer SHARED
  "src/layer/layer.cpp"
  "src/layer/fg.cpp"
  "src/layer/display.cpp"
  "src/layer/overlay.cpp"
  "src/layer/plugin_generator.cpp"
  "src/layer/status.cpp")
target_include_directories(openfg-layer PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg")
target_link_libraries(openfg-layer PRIVATE openfg vkutil openfg-config openfg-control openfg-benchmark openfg-pacing ${CMAKE_DL_LIBS})
set_target_properties(openfg-layer PROPERTIES
  PREFIX "lib"
  OUTPUT_NAME "openfg-layer"
  CXX_VISIBILITY_PRESET hidden)

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/src/layer/VkLayer_OPENFG_frame_generation.json.in"
  "${CMAKE_CURRENT_BINARY_DIR}/VkLayer_OPENFG_frame_generation.json"
  @ONLY)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/install")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/src/layer/VkLayer_OPENFG_frame_generation.install.json.in"
  "${CMAKE_CURRENT_BINARY_DIR}/install/VkLayer_OPENFG_frame_generation.json"
  @ONLY)

install(TARGETS openfg-layer
  LIBRARY DESTINATION lib)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/install/VkLayer_OPENFG_frame_generation.json"
  DESTINATION share/vulkan/implicit_layer.d)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/conf.toml"
  DESTINATION share/doc/openfg)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs"
  DESTINATION share/doc/openfg)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
  "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY.md"
  DESTINATION share/licenses/openfg)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/include/openfg/upscaler_plugin.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/openfg/generator_plugin.h"
  DESTINATION share/openfg/include/openfg)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders/ffx/LICENSE.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders/ffx/NOTICE.md"
  DESTINATION share/licenses/openfg/ffx)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/src/openfg/shaders/fsr1/LICENSE.txt"
  DESTINATION share/licenses/openfg/fsr1)

if(OPENFG_INSTALL_GUI)
  set(OPENFG_GUI_DESTINATION "share/openfg/gui")
  set(OPENFG_LAUNCHER_DIR "${CMAKE_CURRENT_BINARY_DIR}/gui-launchers")
  file(MAKE_DIRECTORY "${OPENFG_LAUNCHER_DIR}")
  set(OPENFG_LAUNCHER_TEMPLATE [=[#!/usr/bin/env bash
set -euo pipefail
prefix="$(cd "$(dirname "$0")/.." && pwd)"
exec python3 "$prefix/share/openfg/gui/@SCRIPT@" "$@"
]=])
  foreach(launcher IN ITEMS openfg-gui openfg-tray openfg-osd openfg-cli-ui)
    string(REPLACE "@SCRIPT@" "${launcher}.py" launcher_content
      "${OPENFG_LAUNCHER_TEMPLATE}")
    file(WRITE "${OPENFG_LAUNCHER_DIR}/${launcher}" "${launcher_content}")
  endforeach()
  install(PROGRAMS
    "${OPENFG_LAUNCHER_DIR}/openfg-gui"
    "${OPENFG_LAUNCHER_DIR}/openfg-tray"
    "${OPENFG_LAUNCHER_DIR}/openfg-osd"
    "${OPENFG_LAUNCHER_DIR}/openfg-cli-ui"
    DESTINATION bin)
  install(PROGRAMS
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg-gui.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg-tray.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg-osd.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg-cli-ui.py"
    DESTINATION "${OPENFG_GUI_DESTINATION}")
  install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_cli_common.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_cli_plain.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_config.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_diagnostics.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_games.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_profiles.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_scaler.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_shared.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_steam.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg_tui.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg.svg"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/chevron-down.svg"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/chevron-up.svg"
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/check.svg"
    DESTINATION "${OPENFG_GUI_DESTINATION}")
  install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/packaging/openfg-gui.desktop"
    "${CMAKE_CURRENT_SOURCE_DIR}/packaging/openfg-tray.desktop"
    DESTINATION share/applications)
  install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/gui/openfg.svg"
    DESTINATION share/icons/hicolor/scalable/apps)
endif()
