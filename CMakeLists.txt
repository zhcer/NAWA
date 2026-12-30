# CMakeLists.txt — 构建脚本：核心静态库、示例程序、单元测试与编译开关
# 创建：2026-12-06
# 约束：NAWA_WITH_ORT / NAWA_WITH_PREVIEW / NAWA_WITH_AUDIO 三个开关

cmake_minimum_required(VERSION 3.20)
project(nawa VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  if(CMAKE_GENERATOR MATCHES "^Ninja")
    # Read the compiler's UTF-8 include prefix without the system ANSI conversion
    # used by some CMake/MSVC combinations on localized Windows.
    set(_nawa_probe_dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles")
    file(WRITE "${_nawa_probe_dir}/nawa_include_probe.h" "")
    file(WRITE "${_nawa_probe_dir}/nawa_include_probe.cpp" "#include \"nawa_include_probe.h\"\n")
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs /TP
                            "${_nawa_probe_dir}/nawa_include_probe.cpp"
                    OUTPUT_VARIABLE _nawa_include_output ENCODING UTF-8)
    if(_nawa_include_output MATCHES "(^|\n)([^\r\n]*:)[ \t]+[A-Za-z]:[^\r\n]*nawa_include_probe[.]h")
      set(CMAKE_CL_SHOWINCLUDES_PREFIX "${CMAKE_MATCH_2}")
    endif()
  endif()
  add_compile_options(/utf-8 /W3 /EHsc)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

option(NAWA_WITH_ORT "Enable the ONNX Runtime inference backend" ON)
option(NAWA_WITH_AUDIO "Enable the audio pipeline (WASAPI + silero VAD + sherpa-onnx ASR)" ON)
option(NAWA_WITH_PREVIEW "Enable the preview/streaming layer (MJPEG over HTTP)" ON)
option(NAWA_WITH_WEBRTC_APM "Enable the WebRTC Audio Processing (AEC3) backend" OFF)
set(NAWA_WEBRTC_APM_ROOT "$ENV{NAWA_WEBRTC_APM_ROOT}" CACHE PATH "WebRTC APM install root (include/webrtc-audio-processing-1, lib, bin)")
if(NAWA_WITH_WEBRTC_APM)
  find_path(NAWA_WEBRTC_APM_INCLUDE_DIR "modules/audio_processing/include/audio_processing.h"
            HINTS "${NAWA_WEBRTC_APM_ROOT}/include/webrtc-audio-processing-1"
                  "${NAWA_WEBRTC_APM_ROOT}/include")
  find_library(NAWA_WEBRTC_APM_LIBRARY NAMES webrtc-audio-processing-1 webrtc_audio_processing
            HINTS "${NAWA_WEBRTC_APM_ROOT}/lib")
  find_path(NAWA_WEBRTC_APM_ABSL_INCLUDE_DIR "absl/types/optional.h"
            HINTS "${NAWA_WEBRTC_APM_ROOT}/include" "${NAWA_WEBRTC_APM_INCLUDE_DIR}/..")
  if(NOT NAWA_WEBRTC_APM_INCLUDE_DIR OR NOT NAWA_WEBRTC_APM_LIBRARY)
    message(FATAL_ERROR "NAWA_WITH_WEBRTC_APM=ON requires WebRTC APM headers and library; set NAWA_WEBRTC_APM_ROOT")
  endif()
  add_compile_definitions(NAWA_WITH_WEBRTC_APM=1 WEBRTC_WIN)
  include_directories(${NAWA_WEBRTC_APM_INCLUDE_DIR} ${NAWA_WEBRTC_APM_ABSL_INCLUDE_DIR})
  file(GLOB NAWA_WEBRTC_APM_DLLS "${NAWA_WEBRTC_APM_ROOT}/bin/*.dll")
endif()

set(NAWA_CORE_SOURCES
  src/common/types.cpp
  src/common/log.cpp
  src/common/thread_name.cpp
  src/config/config.cpp
  src/learning.cpp
  src/identity.cpp
  src/neural/network_registry.cpp
  src/neural/addressing.cpp
  src/control/runtime_stats.cpp
  src/control/runtime_tunables.cpp
  src/control/command_queue.cpp
  src/control/control_api.cpp
  src/control/console_html.cpp
  src/control/console_graph_html.cpp
  src/control/topology.cpp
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
  src/pipeline/orchestrator.cpp
  src/pipeline/face_stage.cpp
  src/vision/face_analyzer.cpp
  src/state/state_store.cpp
  src/dialog/context_builder.cpp
  src/dialog/intent.cpp
  src/dialog/intent_validator.cpp
  src/dialog/prompt_builder.cpp
  src/dialog/llm_client.cpp
  src/dialog/sentence_split.cpp
  src/dialog/tts_sapi.cpp
  src/dialog/tts_sherpa.cpp
  src/dialog/voice_profile.cpp
  src/dialog/voice_clone.cpp
  src/dialog/attention_gate.cpp
  src/dialog/speech_echo.cpp
  src/dialog/dialog_engine.cpp
  src/memory/memory_store.cpp
  src/audio/wasapi_capture.cpp
  src/audio/asr_sherpa.cpp
  src/audio/wakenet.cpp
  src/audio/audio_track.cpp
  src/audio/processing/audio_processing.cpp
  src/audio/processing/loopback_capture.cpp
  src/audio/processing/webrtc_aec.cpp
  src/audio/processing/barge_in.cpp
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
if(NAWA_WITH_WEBRTC_APM)
  target_link_libraries(nawa_core PUBLIC ${NAWA_WEBRTC_APM_LIBRARY})
endif()
target_include_directories(nawa_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/httplib)

if(WIN32)
  target_link_libraries(nawa_core PUBLIC
    mf mfplat mfreadwrite mfuuid ole32 shlwapi winhttp windowscodecs ws2_32 sapi winsqlite3 shell32)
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

# --- sherpa-onnx (静态库包，含 c-api 头；用于断句、关键词检测、声纹与本地 ASR) ---
if(NAWA_WITH_AUDIO)
  set(NAWA_SHERPA_ROOT "$ENV{NAWA_SHERPA_ROOT}" CACHE PATH "sherpa-onnx root with include/ lib/")
  if(NOT NAWA_SHERPA_ROOT)
    set(NAWA_SHERPA_ROOT "C:/deps/sherpa-onnx")
  endif()

  find_path(NAWA_SHERPA_INCLUDE sherpa-onnx/c-api/c-api.h HINTS "${NAWA_SHERPA_ROOT}/include")

  # MSVC Debug 与 Release 的 CRT 不兼容，需要同变体的静态库
  set(NAWA_SHERPA_LIB_DIR "${NAWA_SHERPA_ROOT}/lib")
  set(NAWA_SHERPA_DEBUG_ROOT "$ENV{NAWA_SHERPA_DEBUG_ROOT}")
  if(NOT NAWA_SHERPA_DEBUG_ROOT)
      set(NAWA_SHERPA_DEBUG_ROOT "${NAWA_SHERPA_ROOT}-debug")
  endif()
  if(MSVC AND (CMAKE_BUILD_TYPE STREQUAL "Debug") AND
     (EXISTS "${NAWA_SHERPA_DEBUG_ROOT}/lib/sherpa-onnx-c-api.lib"))
      set(NAWA_SHERPA_LIB_DIR "${NAWA_SHERPA_DEBUG_ROOT}/lib")
      message(STATUS "sherpa-onnx: using debug static libs (${NAWA_SHERPA_LIB_DIR})")
  endif()

  if(NAWA_SHERPA_INCLUDE)
    message(STATUS "sherpa-onnx: ${NAWA_SHERPA_ROOT}")
    target_include_directories(nawa_core PUBLIC ${NAWA_SHERPA_INCLUDE})
    target_link_libraries(nawa_core PUBLIC
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-c-api.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-cxx-api.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-kaldifst-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-fst.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-fstfar.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-fstlookahead.lib"
      "${NAWA_SHERPA_LIB_DIR}/sherpa-onnx-fstngram.lib"
      "${NAWA_SHERPA_LIB_DIR}/kaldi-decoder-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/kaldi-hmm-gmm-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/kaldi-native-fbank-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/kaldi-native-io-core.lib"
      "${NAWA_SHERPA_LIB_DIR}/kissfft-float.lib"
      "${NAWA_SHERPA_LIB_DIR}/ssentencepiece_core.lib"
      "${NAWA_SHERPA_LIB_DIR}/utf8proc.lib"
      "${NAWA_SHERPA_LIB_DIR}/onnxruntime.lib")
  else()
    message(WARNING "sherpa-onnx not found under ${NAWA_SHERPA_ROOT}; building without ASR")
  endif()
endif()

add_executable(nawa main.cpp)
target_link_libraries(nawa PRIVATE nawa_core)
if(WIN32 AND NAWA_ORT_DLLS)
  add_custom_command(TARGET nawa POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NAWA_ORT_DLLS} $<TARGET_FILE_DIR:nawa>
    COMMENT "Staging ONNX Runtime DLLs")
endif()
if(NAWA_WITH_WEBRTC_APM AND NAWA_WEBRTC_APM_DLLS)
  add_custom_command(TARGET nawa POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NAWA_WEBRTC_APM_DLLS} $<TARGET_FILE_DIR:nawa>
    COMMENT "Staging WebRTC APM DLLs")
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
  src/dialog/sentence_split.cpp
  src/io/frame_pool.cpp)
target_include_directories(nawa_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_tests COMMAND nawa_tests)

add_executable(nawa_addressing_tests
  tests/test_addressing.cpp
  src/neural/addressing.cpp)
target_include_directories(nawa_addressing_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include)
add_test(NAME nawa_addressing_tests COMMAND nawa_addressing_tests)

add_executable(nawa_pool_tests
  tests/test_thread_pool.cpp
  src/sched/thread_pool.cpp
  src/common/thread_name.cpp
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
  src/dialog/voice_profile.cpp
  src/config/config.cpp
  src/common/log.cpp)
target_include_directories(nawa_control_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_control_tests COMMAND nawa_control_tests)

add_executable(nawa_state_tests
  tests/test_state.cpp
  src/state/state_store.cpp
  src/pipeline/orchestrator.cpp
  src/common/thread_name.cpp
  src/dialog/context_builder.cpp
  src/dialog/intent.cpp
  src/dialog/intent_validator.cpp
  src/dialog/attention_gate.cpp
  src/dialog/speech_echo.cpp
  src/config/config.cpp)
target_include_directories(nawa_state_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
add_test(NAME nawa_state_tests COMMAND nawa_state_tests)

add_executable(nawa_dialog_tests tests/test_dialog.cpp)
target_link_libraries(nawa_dialog_tests PRIVATE nawa_core)
add_test(NAME nawa_dialog_tests COMMAND nawa_dialog_tests)

add_executable(nawa_learning_tests tests/test_learning.cpp)
target_link_libraries(nawa_learning_tests PRIVATE nawa_core)
add_test(NAME nawa_learning_tests COMMAND nawa_learning_tests)

add_executable(nawa_identity_tests tests/test_identity.cpp)
target_link_libraries(nawa_identity_tests PRIVATE nawa_core)
add_test(NAME nawa_identity_tests COMMAND nawa_identity_tests)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/identity-test-tmp")
set_tests_properties(nawa_identity_tests PROPERTIES TIMEOUT 30
  ENVIRONMENT "TEMP=${CMAKE_CURRENT_BINARY_DIR}/identity-test-tmp;TMP=${CMAKE_CURRENT_BINARY_DIR}/identity-test-tmp")
# Isolate temporary learning files from the system temp directory.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/learning-test-tmp")
set_tests_properties(nawa_learning_tests PROPERTIES TIMEOUT 30
  ENVIRONMENT "TEMP=${CMAKE_CURRENT_BINARY_DIR}/learning-test-tmp;TMP=${CMAKE_CURRENT_BINARY_DIR}/learning-test-tmp")
# Isolate temporary SQLite databases and backups from the system temp directory.
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dialog-test-tmp")
set_tests_properties(nawa_dialog_tests PROPERTIES TIMEOUT 30
  ENVIRONMENT "TEMP=${CMAKE_CURRENT_BINARY_DIR}/dialog-test-tmp;TMP=${CMAKE_CURRENT_BINARY_DIR}/dialog-test-tmp")

add_executable(nawa_audio_tests
  tests/test_audio_processing.cpp
  src/audio/processing/audio_processing.cpp
  src/audio/processing/loopback_capture.cpp
  src/audio/processing/webrtc_aec.cpp
  src/audio/processing/barge_in.cpp)
target_include_directories(nawa_audio_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
if(NAWA_WITH_WEBRTC_APM)
  target_link_libraries(nawa_audio_tests PRIVATE ${NAWA_WEBRTC_APM_LIBRARY} winmm)
  if(NAWA_WEBRTC_APM_DLLS)
    add_custom_command(TARGET nawa_audio_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NAWA_WEBRTC_APM_DLLS} $<TARGET_FILE_DIR:nawa_audio_tests>)
  endif()
endif()
add_test(NAME nawa_audio_tests COMMAND nawa_audio_tests)

add_executable(nawa_audio_offline_compare
  tests/audio_offline_compare.cpp
  src/audio/processing/audio_processing.cpp
  src/audio/processing/loopback_capture.cpp
  src/audio/processing/webrtc_aec.cpp
  src/audio/processing/barge_in.cpp)
target_include_directories(nawa_audio_offline_compare PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
if(NAWA_WITH_WEBRTC_APM)
  target_link_libraries(nawa_audio_offline_compare PRIVATE ${NAWA_WEBRTC_APM_LIBRARY} winmm)
  if(NAWA_WEBRTC_APM_DLLS)
    add_custom_command(TARGET nawa_audio_offline_compare POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NAWA_WEBRTC_APM_DLLS} $<TARGET_FILE_DIR:nawa_audio_offline_compare>)
  endif()
endif()
add_test(NAME nawa_audio_offline_compare COMMAND nawa_audio_offline_compare)
