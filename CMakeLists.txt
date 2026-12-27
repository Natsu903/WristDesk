cmake_minimum_required(VERSION 3.28)
project(WristDesk VERSION 1.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WRISTDESK_BUILD_TESTS "Build unit and contract test suites" ON)
option(WRISTDESK_DEV_BUILD "Use separate dev app key/mutex/data dir so user autolaunch is never overwritten" OFF)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

if(WRISTDESK_DEV_BUILD)
  set(WRISTDESK_APP_KEY "org.wristdesk.dev")
  set(WRISTDESK_OVERLAY_PREFIX "org.wristdesk.dev")
  set(WRISTDESK_DATA_SUBFOLDER "WristDeskDev")
  set(WRISTDESK_MUTEX_NAME "Local\\\\WristDeskDev_SingleInstance_Mutex")
  set(WRISTDESK_ACTIVATE_MSG "WristDeskDev_Activate_Existing_Instance")
  set(WRISTDESK_DISPLAY_NAME_EN "WristDesk (Dev)")
  set(WRISTDESK_DISPLAY_NAME_ZH "WristDesk (Dev)")
else()
  set(WRISTDESK_APP_KEY "org.wristdesk.overlay")
  set(WRISTDESK_OVERLAY_PREFIX "org.wristdesk")
  set(WRISTDESK_DATA_SUBFOLDER "WristDesk")
  set(WRISTDESK_MUTEX_NAME "Local\\\\WristDesk_SingleInstance_Mutex")
  set(WRISTDESK_ACTIVATE_MSG "WristDesk_Activate_Existing_Instance")
  set(WRISTDESK_DISPLAY_NAME_EN "WristDesk")
  set(WRISTDESK_DISPLAY_NAME_ZH "WristDesk")
endif()

function(wd_apply_warnings target_name)
  if(MSVC)
    target_compile_options(${target_name} PRIVATE /utf-8 /W4 /permissive- /EHsc /bigobj)
    target_compile_definitions(${target_name} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  endif()
endfunction()

# ----------------------------------------------------------------------------
# 0. Single canonical staged asset output per build config (fixes H12)
# ----------------------------------------------------------------------------
set(WD_STAGED_ASSETS_DIR "${CMAKE_BINARY_DIR}/staged_assets")
file(GLOB_RECURSE WD_VR_ASSET_INPUTS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/vr/*")
file(GLOB_RECURSE WD_IME_ASSET_INPUTS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/ime/*")
file(GLOB_RECURSE WD_ASR_ASSET_INPUTS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/asr/*")
file(GLOB WD_ICON_ASSET_INPUTS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/assets/icons/*.png" "${CMAKE_SOURCE_DIR}/assets/icons/*.ico")
set(WD_ASSET_STAMP "${WD_STAGED_ASSETS_DIR}/wristdesk.vrmanifest")

add_custom_command(
  OUTPUT
    "${WD_STAGED_ASSETS_DIR}/wristdesk.vrmanifest"
    "${WD_STAGED_ASSETS_DIR}/assets/vr/actions.json"
    "${WD_STAGED_ASSETS_DIR}/assets/vr/bindings/oculus_touch.json"
    "${WD_STAGED_ASSETS_DIR}/assets/vr/bindings/knuckles.json"
    "${WD_STAGED_ASSETS_DIR}/assets/vr/bindings/pico_controller.json"
    "${WD_STAGED_ASSETS_DIR}/assets/ime/default.yaml"
    "${WD_STAGED_ASSETS_DIR}/assets/ime/wristdesk_pinyin.schema.yaml"
    "${WD_STAGED_ASSETS_DIR}/assets/ime/pinyin_simp.dict.yaml"
    "${WD_STAGED_ASSETS_DIR}/assets/asr/silero_vad.onnx"
    "${WD_STAGED_ASSETS_DIR}/assets/icons/app_icon.png"
    "${WD_STAGED_ASSETS_DIR}/assets/icons/dashboard_thumb.png"
    "${WD_STAGED_ASSETS_DIR}/assets/icons/wristdesk.ico"
    "${WD_STAGED_ASSETS_DIR}/assets/icons/tray_icon.ico"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/cmake/stage_vr_assets.py"
    --src-vr "${CMAKE_SOURCE_DIR}/assets/vr"
    --src-ime "${CMAKE_SOURCE_DIR}/assets/ime"
    --src-asr "${CMAKE_SOURCE_DIR}/assets/asr"
    --src-icons "${CMAKE_SOURCE_DIR}/assets/icons"
    --out-dir "${WD_STAGED_ASSETS_DIR}"
    --app-key "${WRISTDESK_APP_KEY}"
    --name-en "${WRISTDESK_DISPLAY_NAME_EN}"
    --name-zh "${WRISTDESK_DISPLAY_NAME_ZH}"
  DEPENDS
    "${CMAKE_SOURCE_DIR}/cmake/stage_vr_assets.py"
    ${WD_VR_ASSET_INPUTS}
    ${WD_IME_ASSET_INPUTS}
    ${WD_ASR_ASSET_INPUTS}
    ${WD_ICON_ASSET_INPUTS}
  COMMENT "Staging and validating WristDesk VR/IME/ASR/icon assets (${WRISTDESK_APP_KEY})"
  VERBATIM
)

add_custom_target(wd_stage_assets ALL DEPENDS
  "${WD_STAGED_ASSETS_DIR}/wristdesk.vrmanifest"
  "${WD_STAGED_ASSETS_DIR}/assets/vr/actions.json"
  "${WD_STAGED_ASSETS_DIR}/assets/vr/bindings/pico_controller.json"
  "${WD_STAGED_ASSETS_DIR}/assets/asr/silero_vad.onnx"
  "${WD_STAGED_ASSETS_DIR}/assets/icons/app_icon.png"
  "${WD_STAGED_ASSETS_DIR}/assets/icons/dashboard_thumb.png"
  "${WD_STAGED_ASSETS_DIR}/assets/icons/wristdesk.ico"
  "${WD_STAGED_ASSETS_DIR}/assets/icons/tray_icon.ico"
)

# ----------------------------------------------------------------------------
# 1. Domain layer (pure C++20, zero platform/vendor dependencies)
# ----------------------------------------------------------------------------
add_library(wd_domain STATIC
  src/domain/pose_math.cpp
  src/domain/anchor.cpp
  src/domain/desktop_mapping.cpp
  src/domain/input_state.cpp
  src/domain/keyboard_state.cpp
  src/domain/osc_codec.cpp
)
target_include_directories(wd_domain PUBLIC src)
wd_apply_warnings(wd_domain)

# ----------------------------------------------------------------------------
# 2. Application layer (ports, settings model, metrics)
# ----------------------------------------------------------------------------
add_library(wd_application STATIC
  src/application/settings_model.cpp
  src/application/metrics.cpp
)
target_include_directories(wd_application PUBLIC src)
target_link_libraries(wd_application PUBLIC wd_domain)
wd_apply_warnings(wd_application)

# ----------------------------------------------------------------------------
# 3. UI layer (theme, layout, single-source hit-tester)
# ----------------------------------------------------------------------------
add_library(wd_ui STATIC
  src/ui/animator.cpp
  src/ui/i18n.cpp
  src/ui/layout.cpp
)
target_include_directories(wd_ui PUBLIC src)
target_link_libraries(wd_ui PUBLIC wd_application wd_domain)
wd_apply_warnings(wd_ui)

# ----------------------------------------------------------------------------
# 4. Platform layer (OpenVR, D3D11/D2D/DWrite, WGC, Win32, librime, JSON store)
# ----------------------------------------------------------------------------
set(OPENVR_ROOT "${CMAKE_SOURCE_DIR}/third_party/openvr")
set(NLOHMANN_ROOT "${CMAKE_SOURCE_DIR}/third_party/nlohmann_json")
set(LIBRIME_ROOT "${CMAKE_SOURCE_DIR}/third_party/librime/dist")
set(SHERPA_ONNX_ROOT "${CMAKE_SOURCE_DIR}/third_party/sherpa_onnx")

add_library(wd_platform STATIC
  src/platform/storage/json_store.cpp
  src/platform/win32/win32_utils.cpp
  src/platform/ime/rime_engine.cpp
  src/platform/voice/wasapi_capture.cpp
  src/platform/voice/voice_model_manager.cpp
  src/platform/voice/sherpa_voice_engine.cpp
  src/platform/openvr/openvr_backend.cpp
  src/platform/graphics/d3d11_renderer.cpp
  src/platform/capture/wgc_capture.cpp
  src/platform/osc/vrc_osc_client.cpp
)
target_include_directories(wd_platform PUBLIC src)
target_include_directories(wd_platform SYSTEM PRIVATE
  "${OPENVR_ROOT}/headers"
  "${NLOHMANN_ROOT}"
  "${LIBRIME_ROOT}/include"
  "${SHERPA_ONNX_ROOT}/include"
)
target_link_libraries(wd_platform PUBLIC
  wd_ui
  wd_application
  wd_domain
  "${OPENVR_ROOT}/lib/win64/openvr_api.lib"
  d3d11
  d3dcompiler
  dxgi
  d2d1
  dwrite
  windowsapp
  user32
  shell32
  ole32
  winhttp
  wtsapi32
  shcore
  ws2_32
  dnsapi
)
wd_apply_warnings(wd_platform)

# Sync runtime DLLs and canonical staged assets as POST_BUILD on target itself (single writer per config, fixes Q05!).
function(wd_sync_runtime_dir target_name)
  add_dependencies(${target_name} wd_stage_assets)
  add_custom_command(TARGET ${target_name} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${OPENVR_ROOT}/bin/win64/openvr_api.dll" "$<TARGET_FILE_DIR:${target_name}>/openvr_api.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${LIBRIME_ROOT}/lib/rime.dll" "$<TARGET_FILE_DIR:${target_name}>/rime.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${SHERPA_ONNX_ROOT}/lib/sherpa-onnx-c-api.dll" "$<TARGET_FILE_DIR:${target_name}>/sherpa-onnx-c-api.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${SHERPA_ONNX_ROOT}/lib/onnxruntime.dll" "$<TARGET_FILE_DIR:${target_name}>/onnxruntime.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${SHERPA_ONNX_ROOT}/lib/onnxruntime_providers_shared.dll" "$<TARGET_FILE_DIR:${target_name}>/onnxruntime_providers_shared.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${WD_STAGED_ASSETS_DIR}/wristdesk.vrmanifest" "$<TARGET_FILE_DIR:${target_name}>/wristdesk.vrmanifest"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
      "${WD_STAGED_ASSETS_DIR}/assets" "$<TARGET_FILE_DIR:${target_name}>/assets"
    COMMENT "Syncing runtime DLLs and staged assets for ${target_name}"
  )
endfunction()

# ----------------------------------------------------------------------------
# 5. Main application: WristDesk.exe
# ----------------------------------------------------------------------------
add_executable(WristDesk WIN32
  app/main.cpp
  assets/app/wristdesk.manifest
  assets/app/wristdesk.rc
)
target_link_libraries(WristDesk PRIVATE wd_platform wd_ui wd_application wd_domain)
target_compile_definitions(WristDesk PRIVATE
  WRISTDESK_APP_KEY="${WRISTDESK_APP_KEY}"
  WRISTDESK_OVERLAY_PREFIX="${WRISTDESK_OVERLAY_PREFIX}"
  WRISTDESK_DATA_SUBFOLDER=L"${WRISTDESK_DATA_SUBFOLDER}"
  WRISTDESK_MUTEX_NAME=L"${WRISTDESK_MUTEX_NAME}"
  WRISTDESK_ACTIVATE_MSG=L"${WRISTDESK_ACTIVATE_MSG}"
  WRISTDESK_VERSION="${PROJECT_VERSION}"
)
wd_apply_warnings(WristDesk)
wd_sync_runtime_dir(WristDesk)

# ----------------------------------------------------------------------------
# 6. Diagnostic & P0 Spike Tools
# ----------------------------------------------------------------------------
add_executable(WristDeskDiag WIN32
  tools/diag/main.cpp
  assets/app/wristdesk.manifest
  assets/app/wristdesk.rc
)
target_link_libraries(WristDeskDiag PRIVATE user32 gdi32)
wd_apply_warnings(WristDeskDiag)

add_executable(WristDeskSpikes
  tools/spikes/main.cpp
  assets/app/wristdesk.manifest
)
target_link_libraries(WristDeskSpikes PRIVATE wd_platform wd_ui wd_application wd_domain)
wd_apply_warnings(WristDeskSpikes)
wd_sync_runtime_dir(WristDeskSpikes)

# ----------------------------------------------------------------------------
# 7. Automated Tests (CTest) - NO hardware or OS injection required
# ----------------------------------------------------------------------------
if(WRISTDESK_BUILD_TESTS)
  enable_testing()

  add_executable(wd_unit_tests
    tests/unit/test_main.cpp
  )
  target_link_libraries(wd_unit_tests PRIVATE wd_platform wd_ui wd_application wd_domain)
  wd_apply_warnings(wd_unit_tests)
  add_test(NAME unit_suite COMMAND wd_unit_tests)
  set_tests_properties(unit_suite PROPERTIES LABELS "unit")

  add_executable(wd_contract_tests
    tests/contract/test_contract.cpp
  )
  target_link_libraries(wd_contract_tests PRIVATE wd_platform wd_ui wd_application wd_domain)
  wd_apply_warnings(wd_contract_tests)
  add_test(NAME contract_suite COMMAND wd_contract_tests)
  set_tests_properties(contract_suite PROPERTIES LABELS "contract")
endif()

# ----------------------------------------------------------------------------
# 8. Install / Stage rules (reuse canonical validated staged_assets!)
# ----------------------------------------------------------------------------
install(TARGETS WristDesk WristDeskDiag WristDeskSpikes RUNTIME DESTINATION ".")
install(FILES
  "${OPENVR_ROOT}/bin/win64/openvr_api.dll"
  "${LIBRIME_ROOT}/lib/rime.dll"
  "${SHERPA_ONNX_ROOT}/lib/sherpa-onnx-c-api.dll"
  "${SHERPA_ONNX_ROOT}/lib/onnxruntime.dll"
  "${SHERPA_ONNX_ROOT}/lib/onnxruntime_providers_shared.dll"
  "${WD_STAGED_ASSETS_DIR}/wristdesk.vrmanifest"
  "${CMAKE_SOURCE_DIR}/packaging/README.zh-CN.md"
  DESTINATION "."
)
install(DIRECTORY "${WD_STAGED_ASSETS_DIR}/assets/" DESTINATION "assets")
install(DIRECTORY "${CMAKE_SOURCE_DIR}/packaging/licenses/" DESTINATION "licenses")
