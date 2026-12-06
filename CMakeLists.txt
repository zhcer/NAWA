# CMakeLists.txt — 构建脚本：核心静态库、示例程序、单元测试与编译开关
# 创建：2026-12-06
# 约束：NAWA_WITH_ORT / NAWA_WITH_PREVIEW / NAWA_WITH_AUDIO 三个开关

cmake_minimum_required(VERSION 3.20)
project(nawa VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/utf-8 /W3 /EHsc)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

option(NAWA_WITH_ORT "Enable the ONNX Runtime inference backend" ON)
option(NAWA_WITH_AUDIO "Enable the audio data flow (TODO: not implemented)" OFF)
option(NAWA_WITH_PREVIEW "Enable the preview/streaming layer (MJPEG over HTTP)" ON)

set(NAWA_CORE_SOURCES
  src/common/types.cpp
  src/common/log.cpp
  src/config/config.cpp
  src/control/runtime_stats.cpp
  src/control/runtime_tunables.cpp
  src/control/command_queue.cpp
  src/control/control_api.cpp
  src/control/console_html.cpp
  src/io/frame_pool.cpp
  src/io/mf_source.cpp
  src/io/video_devices.cpp
  src/preprocess/preprocess.cpp
  src/model/onnx_backend.cpp
  src/postprocess/yolo_decode.cpp
  src/postprocess/tracker.cpp
  src/sched/thread_pool.cpp
  src/pipeline/runtime.cpp
  src/pipeline/stages.cpp
  src/result/envelope.cpp
  src/report/winhttp_client.cpp
  src/report/http_reporter.cpp
  src/report/stdout_reporter.cpp
  src/preview/preview_hub.cpp
  src/preview/jpeg_encoder.cpp
  src/preview/text_draw.cpp
  src/preview/mjpeg_sink.cpp
  src/preview/h264_encoder.cpp
  src/preview/rtp_sink.cpp
)

add_library(nawa_core STATIC ${NAWA_CORE_SOURCES})
target_include_directories(nawa_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/httplib)

if(WIN32)
  target_link_libraries(nawa_core PUBLIC
    mf mfplat mfreadwrite mfuuid ole32 shlwapi winhttp windowscodecs ws2_32)
endif()

if(NAWA_WITH_PREVIEW)
  target_compile_definitions(nawa_core PUBLIC NAWA_WITH_PREVIEW)
endif()

if(NAWA_WITH_AUDIO)
  target_compile_definitions(nawa_core PUBLIC NAWA_WITH_AUDIO)
endif()

# --- ONNX Runtime (C++ package from NuGet: Microsoft.ML.OnnxRuntime.Gpu.Windows) ---
if(NAWA_WITH_ORT)
  set(NAWA_ORT_ROOT "$ENV{NAWA_ORT_ROOT}" CACHE PATH "ONNX Runtime root with include/ lib/ bin/")
  if(NOT NAWA_ORT_ROOT)
    set(NAWA_ORT_ROOT "C:/deps/onnxruntime")
  endif()

  find_path(NAWA_ORT_INCLUDE onnxruntime_cxx_api.h HINTS "${NAWA_ORT_ROOT}/include")
  find_library(NAWA_ORT_LIB onnxruntime HINTS "${NAWA_ORT_ROOT}/lib")

  if(NAWA_ORT_INCLUDE AND NAWA_ORT_LIB)
    message(STATUS "ONNX Runtime: ${NAWA_ORT_ROOT}")
    target_include_directories(nawa_core PUBLIC ${NAWA_ORT_INCLUDE})
    target_link_libraries(nawa_core PUBLIC ${NAWA_ORT_LIB})
    target_compile_definitions(nawa_core PUBLIC NAWA_WITH_ORT)
    file(GLOB NAWA_ORT_DLLS "${NAWA_ORT_ROOT}/bin/*.dll")
  else()
    message(WARNING "ONNX Runtime not found under ${NAWA_ORT_ROOT}; building without inference")
  endif()
endif()

add_executable(nawa_demo apps/nawa_demo/main.cpp)
target_link_libraries(nawa_demo PRIVATE nawa_core)

if(WIN32 AND NAWA_ORT_DLLS)
  add_custom_command(TARGET nawa_demo POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NAWA_ORT_DLLS} $<TARGET_FILE_DIR:nawa_demo>
    COMMENT "Staging ONNX Runtime DLLs")
endif()

# --- lightweight unit tests (no framework, no network) ---
enable_testing()
add_executable(nawa_tests
  tests/test_core.cpp
  src/common/types.cpp
  src/common/log.cpp
  src/preprocess/preprocess.cpp
  src/postprocess/yolo_decode.cpp
  src/postprocess/tracker.cpp
  src/io/frame_pool.cpp)
target_include_directories(nawa_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_tests COMMAND nawa_tests)

add_executable(nawa_pool_tests
  tests/test_thread_pool.cpp
  src/sched/thread_pool.cpp
  src/common/log.cpp)
target_include_directories(nawa_pool_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_pool_tests COMMAND nawa_pool_tests)

add_executable(nawa_control_tests
  tests/test_control.cpp
  src/control/runtime_stats.cpp
  src/control/runtime_tunables.cpp
  src/control/command_queue.cpp
  src/config/config.cpp
  src/common/log.cpp)
target_include_directories(nawa_control_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_control_tests COMMAND nawa_control_tests)
