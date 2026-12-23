# Host-side unit tests (docs/design/camera-manager.md §23).
#
# Compiles the pure-logic firmware sources (no ESP-IDF headers) against Unity
# and runs them on the development host via CTest — completely independent of
# the ESP32 build. Unity is fetched and pinned by CMake, so the only host
# requirements are CMake, a C compiler, and network access at configure time.
#
#   cmake -S tests/host -B tests/host/build
#   cmake --build tests/host/build
#   ctest --test-dir tests/host/build --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(esp32_gopro_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.1
)
FetchContent_MakeAvailable(unity)

# cJSON, for the gpControl status parser only.  Upstream of the
# `espressif/cjson` managed component the firmware build uses, pinned to the
# same release, so the host test parses captured camera payloads with the same
# library the device runs.
#
# SOURCE_SUBDIR names a directory that does not exist, which is the documented
# way to fetch a dependency WITHOUT adding its own CMake project.  Deliberate:
# cJSON is a single .c/.h pair, and its CMakeLists declares a pre-4.0
# cmake_minimum_required and compiles itself with -Werror under a flag set that
# newer GCCs reject.  Neither is our problem to carry, so the source file is
# simply compiled into the one test that needs it, under this project's flags.
FetchContent_Declare(
    cjson
    GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git
    GIT_TAG        v1.7.18
    SOURCE_SUBDIR  do-not-add-cjson-subproject
)
FetchContent_MakeAvailable(cjson)

set(REPO_ROOT     "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(CAM_CORE_DIR  "${REPO_ROOT}/components/cam_core")
set(CAM_CORE_INC  "${CAM_CORE_DIR}/include")
set(CAM_MGR_DIR   "${REPO_ROOT}/apps/wireless/components/camera_manager_wireless")
set(CAM_MGR_INC   "${CAM_MGR_DIR}/include")
set(CAN_MGR_DIR   "${REPO_ROOT}/components/can_manager")
set(CAN_MGR_INC   "${CAN_MGR_DIR}/include")
set(GOPRO_DIR     "${REPO_ROOT}/components/gopro_model")
set(GOPRO_INC     "${GOPRO_DIR}/include")
set(OTA_IO_INC    "${REPO_ROOT}/components/ota_io/include")
set(BLE_CORE_DIR  "${REPO_ROOT}/apps/wireless/components/ble_core")
set(BLE_CORE_INC  "${BLE_CORE_DIR}/include")
set(RC_DIR        "${REPO_ROOT}/apps/wireless/components/gopro/gopro_wifi_rc")
set(RC_INC        "${RC_DIR}/include")

enable_testing()

# Each entry: <test-name> <test-source> <production-source...>
function(add_host_test name test_src)
    add_executable(${name} ${test_src} ${ARGN})
    target_include_directories(${name} PRIVATE
        "${CAM_CORE_INC}" "${CAM_MGR_INC}" "${CAN_MGR_INC}" "${GOPRO_INC}"
        "${OTA_IO_INC}" "${BLE_CORE_INC}" "${RC_INC}")
    target_link_libraries(${name} PRIVATE unity)
    target_compile_options(${name} PRIVATE -Wall -Wextra)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_host_test(test_gopro_model
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gopro_model.c"
    "${GOPRO_DIR}/gopro_model.c")

add_host_test(test_mismatch
    "${CMAKE_CURRENT_SOURCE_DIR}/test_mismatch.c"
    "${CAM_CORE_DIR}/mismatch.c")

add_host_test(test_reorder_validate
    "${CMAKE_CURRENT_SOURCE_DIR}/test_reorder_validate.c"
    "${CAM_CORE_DIR}/reorder_validate.c")

add_host_test(test_driver_ctx_pick
    "${CMAKE_CURRENT_SOURCE_DIR}/test_driver_ctx_pick.c"
    "${CAM_MGR_DIR}/driver_ctx_pick.c")

add_host_test(test_telemetry_pack
    "${CMAKE_CURRENT_SOURCE_DIR}/test_telemetry_pack.c"
    "${CAM_CORE_DIR}/telemetry_pack.c")

add_host_test(test_shutdown_tx_burst
    "${CMAKE_CURRENT_SOURCE_DIR}/test_shutdown_tx_burst.c"
    "${CAN_MGR_DIR}/shutdown_tx_burst.c")

add_host_test(test_tx_schedule
    "${CMAKE_CURRENT_SOURCE_DIR}/test_tx_schedule.c"
    "${CAN_MGR_DIR}/tx_schedule.c"
    "${CAN_MGR_DIR}/shutdown_tx_burst.c")

add_host_test(test_gatt_write_queue
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gatt_write_queue.c"
    "${BLE_CORE_DIR}/gatt_write_queue.c")

add_host_test(test_edone_policy
    "${CMAKE_CURRENT_SOURCE_DIR}/test_edone_policy.c"
    "${BLE_CORE_DIR}/edone_policy.c")

# The only host test that needs cJSON; its source is listed here rather than in
# add_host_test so every other test keeps its zero-dependency build.
add_host_test(test_gpcontrol_status_parse
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gpcontrol_status_parse.c"
    "${RC_DIR}/gpcontrol_status_parse.c"
    "${CAM_CORE_DIR}/telemetry_pack.c"
    "${cjson_SOURCE_DIR}/cJSON.c")
target_include_directories(test_gpcontrol_status_parse PRIVATE
    "${cjson_SOURCE_DIR}")
# -Wextra against third-party source we do not maintain is noise, and the
# function-level flags cJSON expects are not worth reproducing here.
set_source_files_properties("${cjson_SOURCE_DIR}/cJSON.c"
    PROPERTIES COMPILE_OPTIONS "-w")

add_host_test(test_http_framing
    "${CMAKE_CURRENT_SOURCE_DIR}/test_http_framing.c"
    "${RC_DIR}/http_framing.c")

add_host_test(test_app_date_compare
    "${CMAKE_CURRENT_SOURCE_DIR}/test_app_date_compare.c"
    "${REPO_ROOT}/components/ota_io/app_date_compare.c")
